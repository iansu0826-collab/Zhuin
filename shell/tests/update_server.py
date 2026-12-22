"""A stand-in for the project's GitHub releases, for tests of the updater (never for real releases).

    python shell/tests/update_server.py <version a.b.c.d> <file.msi> <port> <key file>

Serves the MSI as the latest release, signed with a new key whose public half is written to <key file>.
"""
import hashlib, http.server, os, secrets, sys

# ---- ECDSA P-256 (test key only; no packages needed)
P = 0xFFFFFFFF00000001000000000000000000000000FFFFFFFFFFFFFFFFFFFFFFFF
N = 0xFFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551
G = (0x6B17D1F2E12C4247F8BCE6E563A440F277037D812DEB33A0F4A13945D898C296,
     0x4FE342E2FE1A7F9B8EE7EB4A7C0F9E162BCE33576B315ECECBB6406837BF51F5)


def add(a, b):
    if a is None: return b
    if b is None: return a
    if a[0] == b[0]:
        if (a[1] + b[1]) % P == 0: return None
        k = (3 * a[0] * a[0] - 3) * pow(2 * a[1], -1, P) % P
    else:
        k = (b[1] - a[1]) * pow(b[0] - a[0], -1, P) % P
    x = (k * k - a[0] - b[0]) % P
    return x, (k * (a[0] - x) - a[1]) % P


def mul(k, pt):
    out = None
    while k:
        if k & 1: out = add(out, pt)
        pt, k = add(pt, pt), k >> 1
    return out


class Key:
    def __init__(self):
        self.d = secrets.randbelow(N - 1) + 1
        self.xy = "%064x%064x" % mul(self.d, G)

    def sign(self, data):
        z = int.from_bytes(hashlib.sha256(data).digest(), "big")
        k = secrets.randbelow(N - 1) + 1
        r = mul(k, G)[0] % N
        s = pow(k, -1, N) * (z + r * self.d) % N
        return r.to_bytes(32, "big") + s.to_bytes(32, "big")


def main():
    version, msi, port, keyfile = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4]
    product = version.rsplit(".", 1)[0]
    with open(msi, "rb") as f: data = f.read()
    key = Key()
    text = (f"zhuin-update 1\nversion={version}\nfile=Zhuin-{product}.msi\nsize={len(data)}\n"
            f"sha256={hashlib.sha256(data).hexdigest()}\nkey=1\nnote=test\n").encode()
    files = {"/latest/download/zhuin-update.txt": text, "/latest/download/zhuin-update.sig": key.sign(text),
             f"/download/v{product}/Zhuin-{product}.msi": data}

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            body = files.get(self.path)
            self.send_response(200 if body is not None else 404)
            self.send_header("Content-Length", str(len(body or b"")))
            self.end_headers()
            self.wfile.write(body or b"")

    server = http.server.ThreadingHTTPServer(("127.0.0.1", port), Handler)
    with open(keyfile + ".tmp", "w") as f: f.write(key.xy)
    os.replace(keyfile + ".tmp", keyfile)
    server.serve_forever()


if __name__ == "__main__":
    main()
