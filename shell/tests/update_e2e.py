"""End-to-end test of zhuin_update_test.exe against a server on this computer.

    python shell/tests/update_e2e.py build/x64/Release/zhuin_update_test.exe

Nothing is installed: the "installer" is a small script that notes how it was called. Every request
that reaches the server is recorded, so "never goes online when off" is checked, not assumed.
"""
import hashlib, http.server, os, shutil, subprocess, sys, tempfile, threading

from update_server import Key

EXE = os.path.abspath(sys.argv[1])
sys.stdout.reconfigure(encoding="utf-8")

# ---- the server
files, log, cut = {}, [], {}


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a): pass

    def do_GET(self):
        log.append((self.path, dict(self.headers)))
        data = files.get(self.path)
        if isinstance(data, str):  # a redirect, as GitHub does
            self.send_response(302)
            self.send_header("Location", data)
            self.send_header("Content-Length", "0")
            return self.end_headers()
        if data is None:
            self.send_response(404)
            self.send_header("Content-Length", "0")
            return self.end_headers()
        start = 0
        rng = self.headers.get("Range")
        if rng:
            start = int(rng.split("=")[1].split("-")[0])
            self.send_response(206)
            self.send_header("Content-Range", f"bytes {start}-{len(data) - 1}/{len(data)}")
        else:
            self.send_response(200)
        body = data[start:]
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if cut.get(self.path, 0) > 0:  # the connection breaks half way
            cut[self.path] -= 1
            self.wfile.write(body[:len(body) // 2])
            self.wfile.flush()
            self.close_connection = True
            return self.connection.close()
        self.wfile.write(body)


class Server(http.server.ThreadingHTTPServer):
    def handle_error(self, request, client_address): pass  # the client closed the connection


server = Server(("127.0.0.1", 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
URL = f"http://127.0.0.1:{server.server_port}"
work = tempfile.mkdtemp(prefix="zhuin-e2e-")
key, fails, count = Key(), 0, 0
MSI = os.urandom(3_000_000)
DAY = 86400


def check(name, ok, info=""):
    global fails, count
    count += 1
    if not ok:
        fails += 1
        print(f"FAIL  {name}  {info}")


def publish(version="0.23.1.0", msi=MSI, signer=key, tamper=None, **over):
    files.clear(), cut.clear()
    product = version.rsplit(".", 1)[0]
    f = {"version": version, "file": f"Zhuin-{product}.msi", "size": len(msi), "sha256": hashlib.sha256(msi).hexdigest(), "key": 1, "note": "測試"}
    f.update(over)
    text = ("zhuin-update 1\n" + "".join(f"{k}={v}\n" for k, v in f.items())).encode()
    sig = signer.sign(text)
    files["/latest/download/zhuin-update.txt"] = "/real/info"
    files["/real/info"] = tamper(text) if tamper else text
    files["/latest/download/zhuin-update.sig"] = sig
    files[f"/download/v{product}/Zhuin-{product}.msi"] = f"/real/{product}.msi"
    files[f"/real/{product}.msi"] = msi
    return f"/real/{product}.msi"


class Pc:
    """A computer: its own folders, settings and installed version."""

    def __init__(self, name, mode=None, days=7, version="0.23.0.0", allow=False, code=0, space=0):
        self.dir = os.path.join(work, name)
        os.makedirs(self.dir)
        if mode is not None: self.write("update.ini", f"Mode={mode}\nDays={days}\n")
        self.env = dict(os.environ, ZHUIN_TEST_URL=URL, ZHUIN_TEST_KEY=key.xy, ZHUIN_TEST_DIR=self.dir, ZHUIN_TEST_VERSION=version,
                        ZHUIN_TEST_ALLOW="1" if allow else "0", ZHUIN_TEST_SPACE=str(space), ZHUIN_TEST_INSTALLER=INSTALLER,
                        FAKE_LOG=os.path.join(self.dir, "installer.log"), FAKE_CODE=str(code))

    def write(self, name, text):
        with open(os.path.join(self.dir, name), "w", encoding="utf-8", newline="\n") as f: f.write(text)

    def read(self, name):
        try:
            with open(os.path.join(self.dir, name), encoding="utf-8") as f: return f.read()
        except FileNotFoundError:
            return ""

    def run(self, *args, **env):
        log.clear()
        return subprocess.run([EXE, *args], env={**self.env, **env}, timeout=60).returncode

    def state(self, name="update_state.ini"):
        return dict(l.split("=", 1) for l in self.read(name).splitlines() if "=" in l)

    def age(self, seconds, name="update_state.ini"):
        """As if `seconds` had passed since the last run."""
        s = self.state(name)
        for k in ("LastCheck", "LastAttempt"):
            if int(s.get(k, 0)): s[k] = str(int(s[k]) - seconds)
        self.write(name, "".join(f"{k}={v}\n" for k, v in s.items()))

    def msis(self, sub="updates"):
        d = os.path.join(self.dir, sub)
        return sorted(f for f in os.listdir(d) if f.endswith((".msi", ".part"))) if os.path.isdir(d) else []


# A stand-in for msiexec, compiled with the C# compiler every Windows has.
INSTALLER = os.path.join(work, "fake_msiexec.exe")
src = os.path.join(work, "fake.cs")
with open(src, "w", encoding="utf-8") as f:
    f.write(r'''using System; using System.IO;
class P { static int Main(string[] a) {
  string msi = a[1], locked = "no";
  try { using (var s = new FileStream(msi, FileMode.Open, FileAccess.Write, FileShare.ReadWrite)) {} } catch (IOException) { locked = "yes"; }
  string gone = "no"; try { File.Move(msi, msi + ".x"); File.Move(msi + ".x", msi); } catch (IOException) { gone = "yes"; }
  File.AppendAllText(Environment.GetEnvironmentVariable("FAKE_LOG"), string.Join(" ", a) + "|exists=" + File.Exists(msi) + "|write-locked=" + locked + "|move-locked=" + gone + "\n");
  return int.Parse(Environment.GetEnvironmentVariable("FAKE_CODE")); } }''')
csc = os.path.join(os.environ["SystemRoot"], r"Microsoft.NET\Framework64\v4.0.30319\csc.exe")
subprocess.run([csc, "/nologo", "/out:" + INSTALLER, src], check=True, stdout=subprocess.DEVNULL)

# ---- never online without consent
publish()
for name, pc in [("no settings", Pc("none")), ("off", Pc("off", 0)), ("damaged settings", Pc("bad"))]:
    if name == "damaged settings": pc.write("update.ini", "Mode=1\nMode=3\n")
    pc.run("/scheduled")
    check(f"{name}: no request", not log, log)
    check(f"{name}: no notification, no state", not pc.read("notified.txt") and not pc.read("update_state.ini"))
for args in ([], ["/nonsense"]):
    pc.run(*args)
    check(f"{args}: no request", not log)

# ---- check only
pc = Pc("check", 1)
pc.run("/scheduled")
st = pc.state()
check("check: found", st.get("Latest") == "0.23.1.0" and st.get("Error") == "" and st.get("note") == "測試", st)
check("check: only the update information is read", [p for p, _ in log] == ["/latest/download/zhuin-update.txt", "/real/info", "/latest/download/zhuin-update.sig"], log)
sent = {k.lower() for _, h in log for k in h}
check("check: nothing identifying is sent", sent <= {"connection", "user-agent", "host", "accept", "accept-encoding"} and
      all(h["User-Agent"] == "Zhuin-Updater" for _, h in log), sent)
check("check: one notification", pc.read("notified.txt").count("\n") == 1 and "0.23.1" in pc.read("notified.txt"), pc.read("notified.txt"))
check("check: nothing downloaded", pc.msis() == [])
pc.run("/scheduled")
check("check: not due again", not log)
pc.age(6 * DAY)
pc.run("/scheduled")
check("check: not after 6 days", not log)
pc.age(DAY)
pc.run("/scheduled")
check("check: after 7 days", len(log) == 3)
check("check: the same version is announced once", pc.read("notified.txt").count("\n") == 1)
publish("0.23.1.1")
pc.age(7 * DAY)
pc.run("/scheduled")
check("check: a rebuilt release is new", pc.state()["Latest"] == "0.23.1.1" and pc.read("notified.txt").count("\n") == 2)

# ---- nothing newer
for name, v in [("same version", "0.23.0.0"), ("older version", "0.22.2.1")]:
    publish(v)
    pc = Pc(name.replace(" ", "-"), 2)
    pc.run("/scheduled")
    check(f"{name}: not offered", pc.state()["Latest"] == "" and pc.state()["Error"] == "" and not pc.msis() and not pc.read("notified.txt"), pc.state())
publish()
del files["/latest/download/zhuin-update.sig"]
pc = Pc("unsigned", 1)
pc.run("/scheduled")
check("not signed yet: no update, no error", pc.state()["Latest"] == "" and pc.state()["Error"] == "" and int(pc.state()["LastCheck"]) > 0)
files.clear()
pc = Pc("no-info", 1)
pc.run("/scheduled")
check("no update information: no error", pc.state()["Error"] == "" and int(pc.state()["LastCheck"]) > 0)

# ---- refused
for name, error, kw in [("tampered", "sig", {"tamper": lambda t: t.replace(b"0.23.1", b"0.23.2")}), ("another key", "sig", {"signer": Key()}),
                        ("foreign file name", "format", {"file": "Zhuin-9.9.9.msi"}), ("other key id", "format", {"key": 2})]:
    publish(**kw)
    for mode in (1, 2, 3):
        pc = Pc(f"{name}-{mode}".replace(" ", "-"), mode, allow=True)
        pc.run("/scheduled")
        check(f"{name}, mode {mode}: refused", pc.state()["Error"] == error and pc.state()["Latest"] == "" and not pc.msis() and
              not pc.read("installer.log") and not pc.read("notified.txt"), pc.state())
        check(f"{name}, mode {mode}: installer not requested", not any("msi" in p for p, _ in log))

# ---- download
path = publish()
pc = Pc("download", 2)
pc.run("/scheduled")
check("download: ready", pc.state()["Phase"] == "ready" and pc.msis() == ["Zhuin-0.23.1.msi"], pc.state())
check("download: announced", "已下載" in pc.read("notified.txt"))
check("download: not installed by itself", not pc.read("installer.log"))
files.clear()
log.clear()
rc = pc.run("/install")
out = pc.read("installer.log")
check("install: the downloaded file, without going online", rc == 0 and not log and "Zhuin-0.23.1.msi" in out and "/q" not in out, (rc, log, out))
check("install: file locked while installing", "exists=True|write-locked=yes|move-locked=yes" in out, out)
check("install: cleaned up", pc.msis() == [] and pc.state()["Latest"] == "")

path = publish()
cut[path] = 2
pc = Pc("resume", 2)
pc.run("/scheduled")
ranges = [h.get("Range") for p, h in log if p == path]
check("broken connection: continued", pc.state()["Phase"] == "ready" and ranges[0] is None and all(ranges[1:]) and len(ranges) == 3, ranges)
cut[path] = 99
pc = Pc("resume2", 2)
pc.run("/scheduled")
check("connection keeps breaking: error, part kept", pc.state()["Error"] == "net" and pc.msis()[0].endswith(".part"), (pc.state(), pc.msis()))
cut.clear()
pc.run("/scheduled")
check("... not retried at once", not log)
pc.age(6 * 3600)
pc.run("/scheduled")
check("... continued at a later run", pc.state()["Phase"] == "ready" and any(h.get("Range") for p, h in log if p == path), pc.state())

path = publish()
files[path] = MSI[:-1] + bytes([MSI[-1] ^ 1])
pc = Pc("hash", 2)
pc.run("/scheduled")
check("wrong checksum: deleted", pc.state()["Error"] == "hash" and pc.msis() == [], (pc.state(), pc.msis()))
files[path] = MSI + b"more"
pc = Pc("longer", 2)
pc.run("/scheduled")
check("longer than signed: not more than signed is kept", pc.state()["Phase"] == "ready" and
      os.path.getsize(os.path.join(pc.dir, "updates", "Zhuin-0.23.1.msi")) == len(MSI))
files[path] = MSI[:1000]
pc = Pc("shorter", 2)
pc.run("/scheduled")
check("shorter than signed: refused", pc.state()["Error"] == "net" and not any(f.endswith(".msi") for f in pc.msis()), pc.state())
publish()
pc = Pc("space", 2, space=10**17)
pc.run("/scheduled")
check("no space: nothing downloaded", pc.state()["Error"] == "space" and not any("msi" in p for p, _ in log), pc.state())
pc = Pc("offline", 1)
pc.run("/scheduled", ZHUIN_TEST_URL="http://127.0.0.1:1")
check("offline: error, not counted as checked", pc.state()["Error"] == "net" and pc.state()["LastCheck"] == "0", pc.state())
pc.run("/scheduled")
check("offline: not retried at once", not log)
pc.age(DAY)
pc.run("/scheduled")
check("offline: retried the next day", pc.state()["Latest"] == "0.23.1.0")

# ---- a file swapped after the download
pc = Pc("swap", 2)
pc.run("/scheduled")
with open(os.path.join(pc.dir, "updates", "Zhuin-0.23.1.msi"), "wb") as f: f.write(b"evil")
pc.run("/install")
check("swapped file: downloaded again, never run", "exists=True" in pc.read("installer.log") and any("msi" in p for p, _ in log))
pc = Pc("cancel", 2, code=1602)
pc.run("/install")
check("cancelled: still ready", pc.state()["Error"] == "cancel" and pc.state()["Phase"] == "ready" and pc.msis() == ["Zhuin-0.23.1.msi"], pc.state())

# ---- silent
pc = Pc("silent", 3, allow=True)
pc.run("/scheduled")
out, status = pc.read("installer.log"), pc.state("protected/status.ini")
check("silent: quiet installation from the protected folder", "/qn /norestart ZHUIN_SILENT_UPDATE=1" in out and "protected" in out.split("|")[0], out)
check("silent: file locked while installing", "exists=True|write-locked=yes|move-locked=yes" in out, out)
check("silent: recorded", status["Installed"] == "0.23.1.0" and status["Phase"] == "installed" and int(status["InstalledAt"]) > 0, status)
check("silent: installer removed, nothing in the user's folder", pc.msis("protected") == [] and pc.msis() == [])
check("silent: nothing left to do", pc.state()["Pending"] == "0" and pc.state()["Latest"] == "", pc.state())
pc.age(7 * DAY)
pc.run("/scheduled")
check("silent: a release that still looks older is not installed twice", pc.read("installer.log").count("\n") == 1)
pc = Pc("silent-note", 3, allow=True)
pc.run("/scheduled")
pc.run("/scheduled", ZHUIN_TEST_VERSION="0.23.1.0")
check("silent: restart announced once, by the new version", not log and pc.read("notified.txt").count("重新開機") == 1, pc.read("notified.txt"))
pc.run("/scheduled", ZHUIN_TEST_VERSION="0.23.1.0")
check("silent: ... once", pc.read("notified.txt").count("\n") == 1)

pc = Pc("silent-denied", 3)
pc.run("/scheduled")
check("silent without agreement: only downloaded", not pc.read("installer.log") and pc.state()["Phase"] == "ready" and not pc.msis("protected"))
rc = pc.run("/service-install")
check("SYSTEM task without agreement: refuses, no request", rc == 2 and not log and not pc.read("installer.log"), rc)
pc = Pc("silent-fail", 3, allow=True, code=1603)
for i in range(5):
    pc.run("/scheduled")
    pc.age(6 * 3600)
check("silent: stops after three failures", pc.read("installer.log").count("\n") == 3 and pc.state("protected/status.ini")["Failures"] == "3", pc.read("installer.log"))
check("silent: then offered to the user", pc.state()["Phase"] == "ready" and "已下載" in pc.read("notified.txt"), pc.state())
pc = Pc("silent-busy", 3, allow=True, code=1618)
pc.run("/scheduled")
check("silent: Windows Installer busy is no failure", pc.state("protected/status.ini")["Failures"] == "0" and pc.state()["Pending"] == "1")

# ---- the button in the settings works in every mode
pc = Pc("button", 0)
pc.run("/check-now")
check("button: checks even when off", pc.state()["Latest"] == "0.23.1.0" and not pc.read("notified.txt") and pc.msis() == [])
rc = pc.run("/install")
check("button: download and install", rc == 0 and "Zhuin-0.23.1.msi" in pc.read("installer.log"))

server.shutdown()
shutil.rmtree(work, ignore_errors=True)
print(f"{count - fails} passed, {fails} failed")
sys.exit(1 if fails else 0)
