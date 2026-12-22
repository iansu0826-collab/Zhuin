// Unit tests of the update rules (update_core.cpp): no network, nothing outside the temp folder.
#include "../src/update_core.h"
#include <bcrypt.h>
#include <comdef.h>
#include <cstdio>
#include <taskschd.h>

static int g_fail = 0, g_pass = 0;
#define CHECK(x)                                               \
  do {                                                         \
    if (x) ++g_pass;                                           \
    else ++g_fail, printf("FAIL line %d: %s\n", __LINE__, #x); \
  } while (0)

struct Key {
  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_KEY_HANDLE key = nullptr;
  std::string xy;
  Key() {
    BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0);
    BCryptGenerateKeyPair(alg, &key, 256, 0);
    BCryptFinalizeKeyPair(key, 0);
    BYTE blob[8 + 64];
    ULONG n = 0;
    BCryptExportKey(key, nullptr, BCRYPT_ECCPUBLIC_BLOB, blob, sizeof(blob), &n, 0);
    for (int i = 8; i < 72; ++i) {
      char h[3];
      sprintf_s(h, "%02x", blob[i]);
      xy += h;
    }
  }
  std::string Sign(const std::string& data) {
    BYTE digest[32], sig[64];
    BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())), static_cast<ULONG>(data.size()), digest, 32);
    ULONG n = 0;
    BCryptSignHash(key, nullptr, digest, 32, sig, 64, &n, 0);
    return std::string(reinterpret_cast<char*>(sig), n);
  }
};

static std::string Manifest(const std::string& version, const std::string& file, const std::string& extra = "") {
  return "zhuin-update 1\nversion=" + version + "\nfile=" + file + "\nsize=212541440\nsha256=" + std::string(64, 'A') + "\nkey=1\n" + extra;
}

int main() {
  // versions
  Version4 a, b;
  CHECK(ParseVersion("0.22.2.1", &a) && a.Text() == L"0.22.2.1" && a.ProductText() == L"0.22.2" && a.Shown() == L"0.22.2.1");
  CHECK(ParseVersion("0.23.0.0", &b) && b.Shown() == L"0.23.0" && a < b && !(b < a) && !(a < a) && a == a);
  CHECK(ParseVersion("0.22.2.0", &b) && b < a);   // a rebuild of the same release is newer
  CHECK(ParseVersion("0.9.9.9", &b) && b < a);    // numbers, not text
  for (const char* bad : {"", "1", "0.23.0", "0.23.0.0.1", "0.23..0", ".0.23.0", "0.23.0.", "v0.23.0.0", "0.23.0.70000", "0.23.0.-1", "0.23.0.0 "})
    CHECK(!ParseVersion(std::string(bad), &b));

  // the update information
  UpdateManifest m;
  CHECK(ParseManifest(Manifest("0.23.1.2", "Zhuin-0.23.1.msi", "note=一\nnote=二\nfuture=x\n"), &m));
  CHECK(m.version.Text() == L"0.23.1.2" && m.size == 212541440 && m.sha256 == std::string(64, 'a') && m.notes == L"一\n二" && m.key == 1);
  CHECK(!ParseManifest("", &m));
  CHECK(!ParseManifest("zhuin-update 2\nversion=0.23.1.2\n", &m));
  CHECK(!ParseManifest(Manifest("0.23.1", "Zhuin-0.23.1.msi"), &m));
  CHECK(!ParseManifest(Manifest("0.23.1.0", "Zhuin-0.23.2.msi"), &m));
  CHECK(!ParseManifest(Manifest("0.23.1.0", "..\\evil.msi"), &m));
  CHECK(!ParseManifest(Manifest("0.23.1.0", "Zhuin-0.23.1.msi", "size=5\n"), &m));  // repeated key
  CHECK(!ParseManifest(Manifest("0.23.1.0", "Zhuin-0.23.1.msi", "garbage\n"), &m));
  std::string s = Manifest("0.23.1.0", "Zhuin-0.23.1.msi");
  CHECK(!ParseManifest(s.substr(0, s.find("size=")) + "size=-4\nsha256=" + std::string(64, 'a') + "\nkey=1\n", &m));
  CHECK(!ParseManifest(s.substr(0, s.find("size=")) + "size=99999999999\nsha256=" + std::string(64, 'a') + "\nkey=1\n", &m));
  CHECK(!ParseManifest(s.substr(0, s.find("sha256=")) + "sha256=zz\nkey=1\n", &m));
  CHECK(!ParseManifest(Manifest("0.23.1.0", "Zhuin-0.23.1.msi", "note=" + std::string(kMaxManifestBytes, 'x') + "\n"), &m));

  // signatures
  Key k, other;
  const std::string sig = k.Sign(s);
  CHECK(sig.size() == 64 && VerifySignature(s, sig, k.xy));
  CHECK(!VerifySignature(s, sig, other.xy));          // unknown key
  CHECK(!VerifySignature(s + "note=x\n", sig, k.xy));  // text added
  std::string t = s;
  t[t.find("0.23.1.0")] = '9';
  CHECK(!VerifySignature(t, sig, k.xy));
  std::string broken = sig;
  broken[10] ^= 1;
  CHECK(!VerifySignature(s, broken, k.xy));
  CHECK(!VerifySignature(s, "", k.xy) && !VerifySignature(s, sig + "x", k.xy) && !VerifySignature(s, std::string(64, '\0'), k.xy));
  CHECK(!VerifySignature(s, sig, "") && !VerifySignature(s, sig, std::string(128, '0')));

  // when a check is due
  const long long day = 86400, now = 2'000'000'000;
  UpdatePrefs p;
  UpdateState st;
  CHECK(p.mode == kUpdateOff && !UpdateDue(p, st, now));  // off by default, and never due
  st.pending = true;
  CHECK(!UpdateDue(p, st, now));
  st = {};
  for (int mode : {kUpdateCheck, kUpdateDownload, kUpdateSilent}) {
    for (int days : {1, 7, 14, 30, 90}) {
      p.mode = mode;
      p.days = days;
      st = {};
      CHECK(UpdateDue(p, st, now));  // never checked
      st.lastCheck = st.lastAttempt = now;
      CHECK(!UpdateDue(p, st, now + 60));
      CHECK(!UpdateDue(p, st, now + days * day - 2 * 3600));
      CHECK(UpdateDue(p, st, now + days * day));
      CHECK(UpdateDue(p, st, now - 5 * day));  // the clock was set back
      st.lastAttempt = now + days * day;       // that check failed: tomorrow again
      CHECK(!UpdateDue(p, st, now + days * day + 6 * 3600));
      CHECK(UpdateDue(p, st, now + (days + 1) * day));
      st.lastCheck = st.lastAttempt = now;  // found, but could not be downloaded or installed yet
      st.pending = true;
      CHECK(!UpdateDue(p, st, now + 3600));
      CHECK(UpdateDue(p, st, now + 6 * 3600) == (mode >= kUpdateDownload || days * day - 3600 <= 6 * 3600));
    }
  }

  // restart needed
  UpdateState silent;
  CHECK(!RestartPending(silent, now, 1000));
  silent.installedAt = now - 100;
  CHECK(RestartPending(silent, now, 200'000) && !RestartPending(silent, now, 50'000));

  // settings and state files
  wchar_t tmp[MAX_PATH];
  GetTempPathW(MAX_PATH, tmp);
  const std::wstring dir = std::wstring(tmp) + L"zhuin-update-tests-" + std::to_wstring(GetCurrentProcessId());
  CreateDirectoryW(dir.c_str(), nullptr);
  SetEnvironmentVariableW(L"ZHUIN_TEST_DIR", dir.c_str());
  CHECK(LoadUpdatePrefs().mode == kUpdateOff && !LoadUpdatePrefs().asked && LoadUpdatePrefs().days == 7);
  p = {kUpdateSilent, 45, true, true};
  CHECK(SaveUpdatePrefs(p));
  p = LoadUpdatePrefs();
  CHECK(p.mode == kUpdateSilent && p.days == 45 && p.custom && p.asked);
  for (const char* text : {"Mode=9\nDays=7\n", "Mode=-1\n", "Mode=abc\n", "junk", "Mode=1\nMode=3\n"}) {
    CHECK(WriteFileAtomic(dir + L"\\update.ini", text));
    CHECK(LoadUpdatePrefs().mode == kUpdateOff);  // anything odd: stay offline
  }
  CHECK(WriteFileAtomic(dir + L"\\update.ini", "Mode=1\nDays=5000\n") && LoadUpdatePrefs().days == 90);
  UpdateState w;
  w.lastCheck = 5, w.lastAttempt = 6, w.latest = L"0.23.1.0", w.notes = L"甲\n乙", w.phase = L"downloading", w.error = L"net", w.percent = 42;
  w.notified = L"x", w.pending = true, w.installedAt = 7, w.installed = L"0.23.0.0", w.failures = 2;
  CHECK(SaveUpdateState(UserStatePath(), w));
  const UpdateState r = LoadUpdateState(UserStatePath());
  CHECK(r.lastCheck == 5 && r.lastAttempt == 6 && r.latest == w.latest && r.notes == w.notes && r.phase == w.phase && r.error == w.error &&
        r.percent == 42 && r.notified == L"x" && r.pending && r.installedAt == 7 && r.installed == w.installed && r.failures == 2);
  CHECK(LoadUpdateState(dir + L"\\none").lastCheck == 0);

  // a file's checksum
  CHECK(WriteFileAtomic(dir + L"\\abc", "abc"));
  HANDLE h = CreateFileW((dir + L"\\abc").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  CHECK(Sha256OfFile(h) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  CloseHandle(h);

  // the tasks: who runs them, and that nothing is passed on to the SYSTEM one
  const std::wstring check = CheckTaskXml(L"C:\\A & B\\zhuin_update.exe"), install = InstallTaskXml(L"C:\\x\\zhuin_update.exe");
  CHECK(check.find(L"<GroupId>S-1-5-32-545</GroupId><RunLevel>LeastPrivilege") != std::wstring::npos && check.find(L"A &amp; B") != std::wstring::npos);
  CHECK(install.find(L"S-1-5-18") != std::wstring::npos && install.find(L"$(Arg") == std::wstring::npos && install.find(L"<Triggers></Triggers>") != std::wstring::npos);

  // ... and Task Scheduler accepts them (validated only, nothing is registered)
  if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
    ITaskService* service = nullptr;
    ITaskFolder* root = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&service))) &&
        SUCCEEDED(service->Connect(_variant_t(), _variant_t(), _variant_t(), _variant_t())) && SUCCEEDED(service->GetFolder(_bstr_t(L"\\"), &root))) {
      for (const std::wstring& xml : {check, install}) {
        IRegisteredTask* task = nullptr;
        const HRESULT hr = root->RegisterTask(_bstr_t(L"ZhuinValidate"), _bstr_t(xml.c_str()), TASK_VALIDATE_ONLY, _variant_t(), _variant_t(),
                                              TASK_LOGON_NONE, _variant_t(), &task);
        if (FAILED(hr)) printf("validate: %08lx\n", static_cast<unsigned long>(hr));
        CHECK(SUCCEEDED(hr));
        if (task) task->Release();
      }
      const HRESULT bad = root->RegisterTask(_bstr_t(L"ZhuinValidate"), _bstr_t(L"<Task/>"), TASK_VALIDATE_ONLY, _variant_t(), _variant_t(),
                                             TASK_LOGON_NONE, _variant_t(), nullptr);
      CHECK(FAILED(bad));
    }
    if (root) root->Release();
    if (service) service->Release();
    CoUninitialize();
  }

  for (const wchar_t* f : {L"\\abc", L"\\update.ini", L"\\update_state.ini"}) DeleteFileW((dir + f).c_str());
  RemoveDirectoryW(dir.c_str());
  printf("%d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
