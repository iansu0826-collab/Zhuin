#include "update_core.h"
#include "update_keys.h"
#include <algorithm>
#include <bcrypt.h>
#include <cstdlib>
#include <iterator>
#include <shlobj.h>

const wchar_t* const kUpdateMutex = L"Local\\ZhuinUpdate";
const wchar_t* const kUpdateRepo = L"https://github.com/iansu0826-collab/Zhuin";
const wchar_t* const kTaskFolder = L"\\Zhuin";
const wchar_t* const kCheckTask = L"Update check";
const wchar_t* const kInstallTask = L"Update install";
const wchar_t* const kInstallTaskSddl = L"D:P(A;;FA;;;BA)(A;;FA;;;SY)(A;;GRGX;;;IU)";

namespace {

constexpr long long kDay = 86400, kHour = 3600;
const wchar_t kClsidKey[] = L"Software\\Classes\\CLSID\\{6365A6CA-0250-43D3-9E36-62347A588B14}\\InprocServer32";
const wchar_t kUpdateKey[] = L"Software\\Zhuin\\Update";

std::wstring KnownFolder(REFKNOWNFOLDERID id) {
  PWSTR p = nullptr;
  std::wstring out;
  if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) out = p;
  if (p) CoTaskMemFree(p);
  return out;
}

#ifdef ZHUIN_UPDATE_TEST
std::wstring TestEnv(const wchar_t* name) {
  wchar_t buf[1024];
  const DWORD n = GetEnvironmentVariableW(name, buf, 1024);
  return n > 0 && n < 1024 ? std::wstring(buf, n) : std::wstring();
}
#endif

long long ToInt(const std::string& s, long long def) {
  if (s.empty() || s.size() > 18) return def;
  size_t i = s[0] == '-' ? 1 : 0;
  if (i == s.size()) return def;
  for (size_t k = i; k < s.size(); ++k)
    if (s[k] < '0' || s[k] > '9') return def;
  return _strtoi64(s.c_str(), nullptr, 10);
}

std::string Get(const std::map<std::string, std::string>& m, const char* k) {
  const auto it = m.find(k);
  return it == m.end() ? std::string() : it->second;
}

bool HexBytes(const std::string& hex, size_t count, std::vector<BYTE>* out) {
  if (hex.size() != count * 2) return false;
  auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
  out->clear();
  for (size_t i = 0; i < hex.size(); i += 2) {
    const int a = digit(hex[i]), b = digit(hex[i + 1]);
    if (a < 0 || b < 0) return false;
    out->push_back(static_cast<BYTE>(a * 16 + b));
  }
  return true;
}

// SHA-256 of pieces handed over by `next` (returns false at the end; sets *failed on an error).
template <class Next>
bool Sha256(Next next, BYTE (&digest)[32]) {
  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
  bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0 &&
            BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) >= 0;
  const void* data = nullptr;
  DWORD size = 0;
  bool failed = false;
  while (ok && next(&data, &size, &failed)) ok = BCryptHashData(hash, static_cast<PUCHAR>(const_cast<void*>(data)), size, 0) >= 0;
  ok = ok && !failed && BCryptFinishHash(hash, digest, sizeof(digest), 0) >= 0;
  if (hash) BCryptDestroyHash(hash);
  if (alg) BCryptCloseAlgorithmProvider(alg, 0);
  return ok;
}

std::wstring XmlEscape(const std::wstring& s) {
  std::wstring out;
  for (wchar_t c : s) {
    if (c == L'&') out += L"&amp;";
    else if (c == L'<') out += L"&lt;";
    else if (c == L'>') out += L"&gt;";
    else if (c == L'"') out += L"&quot;";
    else out += c;
  }
  return out;
}

}  // namespace

// ---- text and files

std::string ToUtf8(const std::wstring& s) {
  if (s.empty()) return "";
  const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
  std::string out(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
  return out;
}

std::wstring FromUtf8(const std::string& s) {
  if (s.empty()) return L"";
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring out(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
  return out;
}

bool ParseKeyValues(const std::string& text, std::map<std::string, std::string>* out) {
  out->clear();
  size_t at = 0;
  while (at < text.size()) {
    size_t end = text.find('\n', at);
    if (end == std::string::npos) end = text.size();
    std::string line = text.substr(at, end - at);
    at = end + 1;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    const size_t eq = line.find('=');
    if (eq == std::string::npos || eq == 0) return false;
    const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
    const auto it = out->find(key);
    if (it == out->end()) (*out)[key] = value;
    else if (key == "note") it->second += "\n" + value;
    else return false;
  }
  return true;
}

bool ReadSmallFile(const std::wstring& path, size_t max, std::string* out) {
  out->clear();
  HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  LARGE_INTEGER size = {};
  bool ok = GetFileSizeEx(h, &size) && size.QuadPart >= 0 && static_cast<unsigned long long>(size.QuadPart) <= max;
  if (ok && size.QuadPart > 0) {
    out->resize(static_cast<size_t>(size.QuadPart));
    DWORD got = 0;
    ok = ReadFile(h, out->data(), static_cast<DWORD>(out->size()), &got, nullptr) && got == out->size();
  }
  CloseHandle(h);
  if (!ok) out->clear();
  return ok;
}

bool WriteFileAtomic(const std::wstring& path, const std::string& data) {
  const std::wstring tmp = path + L".tmp" + std::to_wstring(GetCurrentProcessId());
  HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  DWORD done = 0;
  const bool ok = data.empty() || (WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &done, nullptr) && done == data.size());
  CloseHandle(h);
  if (ok) {
    // A reader may have the file open for a moment.
    for (int i = 0; i < 20; ++i) {
      if (MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
      Sleep(10);
    }
  }
  DeleteFileW(tmp.c_str());
  return false;
}

// ---- places

std::wstring ProgramDir() {
  wchar_t path[MAX_PATH * 2];
  const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH * 2);
  const std::wstring p(path, n);
  return p.substr(0, p.find_last_of(L"\\/"));
}

std::wstring ProtectedUpdateDir() {
#ifdef ZHUIN_UPDATE_TEST
  if (const std::wstring d = TestEnv(L"ZHUIN_TEST_DIR"); !d.empty()) return d + L"\\protected";
#endif
  // ...\Program Files\Zhuin\<version>\x64
  const std::wstring root = KnownFolder(FOLDERID_ProgramFiles) + L"\\Zhuin";
  const std::wstring dir = ProgramDir();
  if (root.size() < 10 || dir.size() <= root.size() + 1 || _wcsnicmp(dir.c_str(), root.c_str(), root.size()) != 0 || dir[root.size()] != L'\\') return L"";
  return root + L"\\update";
}

static std::wstring LocalDir() {
#ifdef ZHUIN_UPDATE_TEST
  if (const std::wstring d = TestEnv(L"ZHUIN_TEST_DIR"); !d.empty()) return d;
#endif
  const std::wstring base = KnownFolder(FOLDERID_LocalAppData);
  if (base.empty()) return L"";
  const std::wstring dir = base + L"\\Zhuin";
  CreateDirectoryW(dir.c_str(), nullptr);
  return dir;
}

std::wstring LocalUpdateDir() {
  const std::wstring base = LocalDir();
  if (base.empty()) return L"";
  const std::wstring dir = base + L"\\updates";
  CreateDirectoryW(dir.c_str(), nullptr);
  return dir;
}

static std::wstring PrefsPath() {
#ifdef ZHUIN_UPDATE_TEST
  if (const std::wstring d = TestEnv(L"ZHUIN_TEST_DIR"); !d.empty()) return d + L"\\update.ini";
#endif
  const std::wstring dir = KnownFolder(FOLDERID_RoamingAppData) + L"\\Zhuin";
  CreateDirectoryW(dir.c_str(), nullptr);
  return dir + L"\\update.ini";
}

std::wstring UserStatePath() { return LocalDir() + L"\\update_state.ini"; }

std::wstring SilentStatePath() {
  const std::wstring dir = ProtectedUpdateDir();
  return dir.empty() ? L"" : dir + L"\\status.ini";
}

bool UpdateBusy() {
  HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, kUpdateMutex);
  if (h) CloseHandle(h);
  return h != nullptr;
}

// ---- settings and state

UpdatePrefs LoadUpdatePrefs() {
  UpdatePrefs p;
  std::string text;
  std::map<std::string, std::string> m;
  // Anything unreadable means "off": never go online by accident.
  if (!ReadSmallFile(PrefsPath(), kMaxManifestBytes, &text) || !ParseKeyValues(text, &m)) return p;
  const long long mode = ToInt(Get(m, "Mode"), 0);
  p.mode = mode >= kUpdateOff && mode <= kUpdateSilent ? static_cast<int>(mode) : kUpdateOff;
  p.days = static_cast<int>(std::clamp<long long>(ToInt(Get(m, "Days"), 7), 1, 90));
  p.custom = ToInt(Get(m, "Custom"), 0) != 0;
  p.asked = ToInt(Get(m, "Asked"), 0) != 0;
  return p;
}

bool SaveUpdatePrefs(const UpdatePrefs& p) {
  return WriteFileAtomic(PrefsPath(), "Mode=" + std::to_string(p.mode) + "\r\nDays=" + std::to_string(p.days) + "\r\nCustom=" +
                                          std::to_string(p.custom ? 1 : 0) + "\r\nAsked=" + std::to_string(p.asked ? 1 : 0) + "\r\n");
}

UpdateState LoadUpdateState(const std::wstring& path) {
  UpdateState s;
  std::string text;
  std::map<std::string, std::string> m;
  if (path.empty() || !ReadSmallFile(path, kMaxManifestBytes * 2, &text) || !ParseKeyValues(text, &m)) return s;
  s.lastCheck = ToInt(Get(m, "LastCheck"), 0);
  s.lastAttempt = ToInt(Get(m, "LastAttempt"), 0);
  s.latest = FromUtf8(Get(m, "Latest"));
  s.notes = FromUtf8(Get(m, "note"));
  s.phase = FromUtf8(Get(m, "Phase"));
  s.error = FromUtf8(Get(m, "Error"));
  s.percent = static_cast<int>(std::clamp<long long>(ToInt(Get(m, "Percent"), 0), 0, 100));
  s.notified = FromUtf8(Get(m, "Notified"));
  s.pending = ToInt(Get(m, "Pending"), 0) != 0;
  s.installedAt = ToInt(Get(m, "InstalledAt"), 0);
  s.installed = FromUtf8(Get(m, "Installed"));
  s.failures = static_cast<int>(std::clamp<long long>(ToInt(Get(m, "Failures"), 0), 0, 1000));
  return s;
}

bool SaveUpdateState(const std::wstring& path, const UpdateState& s) {
  if (path.empty()) return false;
  std::string t;
  auto put = [&](const char* k, const std::string& v) { t += std::string(k) + "=" + v + "\r\n"; };
  put("LastCheck", std::to_string(s.lastCheck));
  put("LastAttempt", std::to_string(s.lastAttempt));
  put("Latest", ToUtf8(s.latest));
  put("Phase", ToUtf8(s.phase));
  put("Error", ToUtf8(s.error));
  put("Percent", std::to_string(s.percent));
  put("Notified", ToUtf8(s.notified));
  put("Pending", s.pending ? "1" : "0");
  put("InstalledAt", std::to_string(s.installedAt));
  put("Installed", ToUtf8(s.installed));
  put("Failures", std::to_string(s.failures));
  const std::string notes = ToUtf8(s.notes);
  for (size_t at = 0; at < notes.size();) {
    size_t end = notes.find('\n', at);
    if (end == std::string::npos) end = notes.size();
    if (end > at) put("note", notes.substr(at, end - at));
    at = end + 1;
  }
  return WriteFileAtomic(path, t);
}

std::wstring UpdateErrorText(const std::wstring& code) {
  if (code.empty()) return L"";
  if (code == L"net") return L"無法連線到 GitHub，請檢查網路後再試";
  if (code == L"sig") return L"更新資訊的簽章不正確，已拒絕這次更新";
  if (code == L"format") return L"更新資訊的格式不正確，已拒絕這次更新";
  if (code == L"nokey") return L"這個版本沒有內建更新金鑰，無法使用線上更新";
  if (code == L"hash") return L"下載的檔案不完整或被更動，已刪除";
  if (code == L"space") return L"磁碟空間不足（需要約 1.5 GB）";
  if (code == L"disk") return L"無法寫入檔案";
  if (code == L"metered") return L"目前是計量付費網路，換到其他網路後會自動下載";
  if (code == L"battery") return L"目前使用電池，接上電源後會自動安裝";
  if (code == L"denied") return L"沒有管理員同意，無法靜默安裝";
  if (code == L"cancel") return L"安裝已取消";
  if (code == L"busy") return L"Windows 正在安裝其他程式，稍後會再試";
  if (code == L"task") return L"無法啟動背景安裝，請改用手動安裝";
  if (code.rfind(L"msi", 0) == 0) return L"安裝失敗（代碼 " + code.substr(3) + L"），原本的版本仍可使用";
  return L"更新失敗（" + code + L"）";
}

// ---- versions

bool Version4::operator==(const Version4& o) const { return std::equal(v, v + 4, o.v); }
bool Version4::operator<(const Version4& o) const { return std::lexicographical_compare(v, v + 4, o.v, o.v + 4); }
std::wstring Version4::ProductText() const {
  return std::to_wstring(v[0]) + L"." + std::to_wstring(v[1]) + L"." + std::to_wstring(v[2]);
}
std::wstring Version4::Text() const { return ProductText() + L"." + std::to_wstring(v[3]); }
std::wstring Version4::Shown() const { return v[3] ? Text() : ProductText(); }

bool ParseVersion(const std::string& s, Version4* out) {
  Version4 r;
  int part = 0, digits = 0;
  for (char c : s) {
    if (c == '.') {
      if (digits == 0 || ++part > 3) return false;
      digits = 0;
    } else if (c >= '0' && c <= '9' && ++digits <= 5) {
      r.v[part] = r.v[part] * 10 + (c - '0');
      if (r.v[part] > 65535) return false;
    } else {
      return false;
    }
  }
  if (part != 3 || digits == 0) return false;
  *out = r;
  return true;
}
bool ParseVersion(const std::wstring& s, Version4* out) { return ParseVersion(ToUtf8(s), out); }

bool FileVersion(const std::wstring& path, Version4* out) {
  DWORD zero = 0;
  const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &zero);
  if (!size) return false;
  std::vector<BYTE> buf(size);
  VS_FIXEDFILEINFO* info = nullptr;
  UINT len = 0;
  if (!GetFileVersionInfoW(path.c_str(), 0, size, buf.data()) || !VerQueryValueW(buf.data(), L"\\", reinterpret_cast<void**>(&info), &len) ||
      !info || len < sizeof(*info))
    return false;
  out->v[0] = HIWORD(info->dwFileVersionMS);
  out->v[1] = LOWORD(info->dwFileVersionMS);
  out->v[2] = HIWORD(info->dwFileVersionLS);
  out->v[3] = LOWORD(info->dwFileVersionLS);
  return true;
}

Version4 InstalledVersion4() {
  Version4 v;
#ifdef ZHUIN_UPDATE_TEST
  if (ParseVersion(TestEnv(L"ZHUIN_TEST_VERSION"), &v)) return v;
#endif
  wchar_t path[MAX_PATH * 2] = {};
  DWORD size = sizeof(path);
  if (RegGetValueW(HKEY_LOCAL_MACHINE, kClsidKey, nullptr, RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, path, &size) == ERROR_SUCCESS &&
      FileVersion(path, &v))
    return v;
  wchar_t self[MAX_PATH * 2] = {};
  GetModuleFileNameW(nullptr, self, MAX_PATH * 2);
  FileVersion(self, &v);
  return v;
}

// ---- the signed update information

bool ParseManifest(const std::string& bytes, UpdateManifest* out) {
  const std::string head = "zhuin-update 1\n";
  if (bytes.size() > kMaxManifestBytes || bytes.compare(0, head.size(), head) != 0) return false;
  std::map<std::string, std::string> m;
  if (!ParseKeyValues(bytes.substr(head.size()), &m)) return false;
  UpdateManifest r;
  if (!ParseVersion(Get(m, "version"), &r.version)) return false;
  r.file = Get(m, "file");
  // The name follows from the version; the address is built from it, never taken from the file.
  if (r.file != "Zhuin-" + ToUtf8(r.version.ProductText()) + ".msi") return false;
  const long long size = ToInt(Get(m, "size"), -1);
  if (size < 1 || size > 2'000'000'000LL) return false;
  r.size = static_cast<unsigned long long>(size);
  r.sha256 = Get(m, "sha256");
  std::vector<BYTE> raw;
  if (!HexBytes(r.sha256, 32, &raw)) return false;
  for (char& c : r.sha256) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
  const long long key = ToInt(Get(m, "key"), -1);
  if (key < 1 || key > 1000) return false;
  r.key = static_cast<int>(key);
  r.notes = FromUtf8(Get(m, "note"));
  *out = r;
  return true;
}

bool VerifySignature(const std::string& bytes, const std::string& signature, const std::string& xyHex) {
  std::vector<BYTE> xy;
  if (signature.size() != 64 || !HexBytes(xyHex, 64, &xy)) return false;
  BYTE digest[32];
  bool given = false;
  if (!Sha256(
          [&](const void** d, DWORD* n, bool*) {
            if (given) return false;
            given = true;
            *d = bytes.data();
            *n = static_cast<DWORD>(bytes.size());
            return true;
          },
          digest))
    return false;
  std::vector<BYTE> blob(sizeof(BCRYPT_ECCKEY_BLOB));
  auto* h = reinterpret_cast<BCRYPT_ECCKEY_BLOB*>(blob.data());
  h->dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
  h->cbKey = 32;
  blob.insert(blob.end(), xy.begin(), xy.end());
  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_KEY_HANDLE key = nullptr;
  const bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) >= 0 &&
                  BCryptImportKeyPair(alg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key, blob.data(), static_cast<ULONG>(blob.size()), 0) >= 0 &&
                  BCryptVerifySignature(key, nullptr, digest, sizeof(digest), reinterpret_cast<PUCHAR>(const_cast<char*>(signature.data())),
                                        static_cast<ULONG>(signature.size()), 0) >= 0;
  if (key) BCryptDestroyKey(key);
  if (alg) BCryptCloseAlgorithmProvider(alg, 0);
  return ok;
}

std::wstring CheckManifest(const std::string& bytes, const std::string& signature, UpdateManifest* out) {
  std::vector<UpdateKey> keys;
  for (const UpdateKey& k : kUpdateKeys)
    if (k.id > 0 && k.xy[0]) keys.push_back(k);
#ifdef ZHUIN_UPDATE_TEST
  static std::string testKey;
  testKey = ToUtf8(TestEnv(L"ZHUIN_TEST_KEY"));
  keys = {{1, testKey.c_str()}};
#endif
  if (keys.empty()) return L"nokey";
  // Nothing in the file is looked at before a known key's signature over all of it is right.
  for (const UpdateKey& k : keys) {
    if (!VerifySignature(bytes, signature, k.xy)) continue;
    UpdateManifest m;
    if (!ParseManifest(bytes, &m) || m.key != k.id) return L"format";
    *out = m;
    return L"";
  }
  return L"sig";
}

std::string Sha256OfFile(HANDLE file) {
  LARGE_INTEGER zero = {};
  if (!SetFilePointerEx(file, zero, nullptr, FILE_BEGIN)) return "";
  std::vector<BYTE> buf(1 << 20);
  BYTE digest[32];
  if (!Sha256(
          [&](const void** d, DWORD* n, bool* failed) {
            DWORD got = 0;
            if (!ReadFile(file, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) {
              *failed = true;
              return false;
            }
            *d = buf.data();
            *n = got;
            return got > 0;
          },
          digest))
    return "";
  std::string hex;
  for (BYTE b : digest) {
    hex += "0123456789abcdef"[b >> 4];
    hex += "0123456789abcdef"[b & 15];
  }
  return hex;
}

// ---- when

long long UnixNow() {
  FILETIME ft;
  GetSystemTimeAsFileTime(&ft);
  const unsigned long long t = (static_cast<unsigned long long>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
  return static_cast<long long>(t / 10'000'000ULL) - 11'644'473'600LL;
}

bool UpdateDue(const UpdatePrefs& p, const UpdateState& s, long long now) {
  if (p.mode == kUpdateOff) return false;
  // A time in the future means the clock was set back: do not wait for it.
  const long long sinceAttempt = s.lastAttempt <= 0 || s.lastAttempt > now ? LLONG_MAX : now - s.lastAttempt;
  const long long sinceCheck = s.lastCheck <= 0 || s.lastCheck > now ? LLONG_MAX : now - s.lastCheck;
  if (s.pending && p.mode >= kUpdateDownload && sinceAttempt >= 5 * kHour) return true;
  // The task runs every six hours at best: an hour early is on time.
  if (sinceCheck < p.days * kDay - kHour) return false;
  const bool lastFailed = s.lastAttempt > s.lastCheck;
  return !lastFailed || sinceAttempt >= kDay - kHour;
}

bool RestartPending(const UpdateState& silent, long long now, unsigned long long upMs) {
  return silent.installedAt > 0 && silent.installedAt <= now && silent.installedAt > now - static_cast<long long>(upMs / 1000);
}

// ---- the administrator's agreement

bool SilentAllowed() {
#ifdef ZHUIN_UPDATE_TEST
  if (!TestEnv(L"ZHUIN_TEST_DIR").empty()) return TestEnv(L"ZHUIN_TEST_ALLOW") == L"1";
#endif
  DWORD v = 0, size = sizeof(v);
  return RegGetValueW(HKEY_LOCAL_MACHINE, kUpdateKey, L"AllowSilent", RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY, nullptr, &v, &size) ==
             ERROR_SUCCESS &&
         v == 1;
}

bool SetSilentAllowed(bool on) {
  if (!on) {
    const LSTATUS r = RegDeleteKeyExW(HKEY_LOCAL_MACHINE, kUpdateKey, KEY_WOW64_64KEY, 0);
    return r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND;
  }
  HKEY key = nullptr;
  if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, kUpdateKey, 0, nullptr, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key, nullptr) != ERROR_SUCCESS)
    return false;
  const DWORD one = 1;
  const LSTATUS r = RegSetValueExW(key, L"AllowSilent", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), sizeof(one));
  RegCloseKey(key);
  return r == ERROR_SUCCESS;
}

// ---- scheduled tasks

static std::wstring TaskXml(const std::wstring& about, const std::wstring& triggers, const std::wstring& principal,
                            const std::wstring& settings, const std::wstring& exe, const std::wstring& args) {
  return L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
         L"<Task version=\"1.3\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n"
         L"  <RegistrationInfo><Author>Zhuin</Author><Description>" + XmlEscape(about) + L"</Description></RegistrationInfo>\r\n"
         L"  <Triggers>" + triggers + L"</Triggers>\r\n"
         L"  <Principals><Principal id=\"Author\">" + principal + L"</Principal></Principals>\r\n"
         L"  <Settings>" + settings + L"</Settings>\r\n"
         L"  <Actions Context=\"Author\"><Exec><Command>\"" + XmlEscape(exe) + L"\"</Command><Arguments>" + args +
         L"</Arguments></Exec></Actions>\r\n"
         L"</Task>\r\n";
}

std::wstring CheckTaskXml(const std::wstring& exe) {
  return TaskXml(L"依使用者在「Zhuin 設定 > 軟體更新」的選擇檢查更新。設定為「不要自動更新」時會立即結束，不會連線到網路。",
                 L"<LogonTrigger><Enabled>true</Enabled><Delay>PT5M</Delay></LogonTrigger>"
                 L"<TimeTrigger><Repetition><Interval>PT6H</Interval><StopAtDurationEnd>false</StopAtDurationEnd></Repetition>"
                 L"<StartBoundary>2026-01-01T03:00:00</StartBoundary><Enabled>true</Enabled><RandomDelay>PT30M</RandomDelay></TimeTrigger>",
                 // Users (S-1-5-32-545): in the session of whoever is signed in, without elevation.
                 L"<GroupId>S-1-5-32-545</GroupId><RunLevel>LeastPrivilege</RunLevel>",
                 L"<MultipleInstancesPolicy>Parallel</MultipleInstancesPolicy><DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>"
                 L"<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries><AllowHardTerminate>true</AllowHardTerminate>"
                 L"<StartWhenAvailable>true</StartWhenAvailable><Enabled>true</Enabled><Hidden>false</Hidden>"
                 L"<ExecutionTimeLimit>PT3H</ExecutionTimeLimit><Priority>7</Priority>",
                 exe, L"/scheduled");
}

std::wstring InstallTaskXml(const std::wstring& exe) {
  return TaskXml(L"靜默安裝 Zhuin 的新版本。只有管理員同意後才會執行，而且只接受簽章正確的更新。", L"",
                 L"<UserId>S-1-5-18</UserId><RunLevel>HighestAvailable</RunLevel>",
                 L"<MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy><DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>"
                 L"<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries><AllowHardTerminate>false</AllowHardTerminate>"
                 L"<AllowStartOnDemand>true</AllowStartOnDemand><Enabled>true</Enabled><Hidden>false</Hidden>"
                 L"<ExecutionTimeLimit>PT3H</ExecutionTimeLimit><Priority>7</Priority>",
                 exe, L"/service-install");
}
