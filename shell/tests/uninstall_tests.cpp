// Unit tests for uninstaller cleanup safety and completeness (uninstall_clean.cpp):
// isolated inside %TEMP% and a temporary HKCU subkey; never touches the installed IME.
#include "../src/uninstall_clean.h"
#include <cstdio>
#include <string>

static int g_pass = 0, g_fail = 0;
#define CHECK(x)                                               \
  do {                                                         \
    if (x) ++g_pass;                                           \
    else ++g_fail, printf("FAIL line %d: %s\n", __LINE__, #x); \
  } while (0)

static bool WriteDummyFile(const std::wstring& path, DWORD attrs = FILE_ATTRIBUTE_NORMAL) {
  HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  DWORD w = 0;
  WriteFile(h, "test", 4, &w, nullptr);
  CloseHandle(h);
  if (attrs != FILE_ATTRIBUTE_NORMAL) SetFileAttributesW(path.c_str(), attrs);
  return true;
}

static bool Exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

static bool SetRegStr(HKEY root, const std::wstring& subKey, const wchar_t* name, const wchar_t* val) {
  HKEY k = nullptr;
  if (RegCreateKeyExW(root, subKey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
  LONG r = RegSetValueExW(k, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(val),
                          static_cast<DWORD>((wcslen(val) + 1) * sizeof(wchar_t)));
  RegCloseKey(k);
  return r == ERROR_SUCCESS;
}

static bool SetRegDword(HKEY root, const std::wstring& subKey, const wchar_t* name, DWORD val) {
  HKEY k = nullptr;
  if (RegCreateKeyExW(root, subKey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
  LONG r = RegSetValueExW(k, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
  RegCloseKey(k);
  return r == ERROR_SUCCESS;
}

static bool RegKeyExists(HKEY root, const std::wstring& subKey) {
  HKEY k = nullptr;
  if (RegOpenKeyExW(root, subKey.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
  RegCloseKey(k);
  return true;
}

static bool RegValExists(HKEY root, const std::wstring& subKey, const wchar_t* name) {
  HKEY k = nullptr;
  if (RegOpenKeyExW(root, subKey.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
  LONG r = RegQueryValueExW(k, name, nullptr, nullptr, nullptr, nullptr);
  RegCloseKey(k);
  return r == ERROR_SUCCESS;
}

static bool CreateJunction(const std::wstring& linkPath, const std::wstring& targetPath) {
  const std::wstring cmd = L"cmd.exe /c mklink /J \"" + linkPath + L"\" \"" + targetPath + L"\" >nul 2>&1";
  std::wstring mutableCmd = cmd;
  STARTUPINFOW si = {sizeof(si)};
  PROCESS_INFORMATION pi = {};
  if (!CreateProcessW(nullptr, mutableCmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
    return false;
  WaitForSingleObject(pi.hProcess, 10000);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return code == 0;
}

int main() {
  wchar_t tmp[MAX_PATH] = {};
  GetTempPathW(MAX_PATH, tmp);
  const std::wstring base = std::wstring(tmp) + L"zhuin-uninstall-tests-" + std::to_wstring(GetCurrentProcessId());
  DeleteTreeNow(base);
  CreateDirectoryW(base.c_str(), nullptr);

  // 1. NoTrailingSlash & IsValidZhuinDir guard against arbitrary/system paths.
  CHECK(NoTrailingSlash(L"C:\\Program Files\\Zhuin\\.") == L"C:\\Program Files\\Zhuin");
  CHECK(NoTrailingSlash(L"C:\\Program Files\\Zhuin\\\\") == L"C:\\Program Files\\Zhuin");
  const std::wstring zhuinDir = base + L"\\Zhuin";
  const std::wstring otherDir = base + L"\\NotZhuin";
  const std::wstring victimDir = base + L"\\Victim";
  CreateDirectoryW(zhuinDir.c_str(), nullptr);
  CreateDirectoryW(otherDir.c_str(), nullptr);
  CreateDirectoryW(victimDir.c_str(), nullptr);
  CHECK(WriteDummyFile(victimDir + L"\\important.txt"));
  CHECK(IsValidZhuinDir(zhuinDir + L"\\."));
  CHECK(!IsValidZhuinDir(otherDir));
  CHECK(!IsValidZhuinDir(L"C:\\Windows\\System32"));

  // A junction named "Zhuin" must be rejected by IsValidZhuinDir.
  const std::wstring linkZhuinParent = base + L"\\LinkHolder";
  CreateDirectoryW(linkZhuinParent.c_str(), nullptr);
  const std::wstring linkZhuin = linkZhuinParent + L"\\Zhuin";
  if (CreateJunction(linkZhuin, victimDir)) {
    CHECK(!IsValidZhuinDir(linkZhuin));
    CHECK(DeleteTreeNow(linkZhuinParent));
    CHECK(Exists(victimDir + L"\\important.txt"));
  }

  // 2. DeleteTreeNow removes read-only/hidden files, nested folders, and junctions without following junctions.
  const std::wstring sub = zhuinDir + L"\\before-import";
  CreateDirectoryW(sub.c_str(), nullptr);
  CHECK(WriteDummyFile(zhuinDir + L"\\settings.ini", FILE_ATTRIBUTE_READONLY));
  CHECK(WriteDummyFile(zhuinDir + L"\\user_words.tsv", FILE_ATTRIBUTE_HIDDEN));
  CHECK(WriteDummyFile(sub + L"\\user.tsv", FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_SYSTEM));
  const std::wstring innerJunction = zhuinDir + L"\\junction_to_victim";
  const bool madeJunc = CreateJunction(innerJunction, victimDir);
  CHECK(madeJunc);
  CHECK(DeleteTreeNow(zhuinDir));
  CHECK(!Exists(zhuinDir));
  CHECK(Exists(victimDir + L"\\important.txt"));  // target of junction untouched!

  // 3. ClearUserImeRegistry wipes all Zhuin keys/values while preserving sibling IMEs (Microsoft Bopomofo).
  const std::wstring regBase = L"Software\\ZhuinUninstallTest_" + std::to_wstring(GetCurrentProcessId());
  HKEY testRoot = nullptr;
  CHECK(RegCreateKeyExW(HKEY_CURRENT_USER, regBase.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &testRoot, nullptr) ==
        ERROR_SUCCESS);
  if (testRoot) {
    const wchar_t* msBopomofo = L"{B115690A-EA02-48D5-A231-E3578D2FDF80}";
    const wchar_t* msTip = L"0404:{B115690A-EA02-48D5-A231-E3578D2FDF80}{B2F9C502-1742-11D4-9790-0080C882687E}";
    CHECK(SetRegStr(testRoot, L"Control Panel\\International\\User Profile", L"InputMethodOverride", kZhuinTipSpec));
    CHECK(SetRegDword(testRoot, L"Control Panel\\International\\User Profile\\zh-Hant-TW", kZhuinTipSpec, 1));
    CHECK(SetRegDword(testRoot, L"Control Panel\\International\\User Profile\\zh-Hant-TW", msTip, 1));
    CHECK(SetRegDword(testRoot, L"Control Panel\\International\\User Profile System Backup\\zh-Hant-TW", kZhuinTipSpec, 1));
    CHECK(SetRegDword(testRoot, L"Software\\Zhuin", L"Dummy", 1));
    CHECK(SetRegDword(testRoot, std::wstring(L"Software\\Microsoft\\CTF\\TIP\\") + kZhuinClsidStr, L"Enable", 1));
    CHECK(SetRegDword(testRoot, std::wstring(L"Software\\Microsoft\\CTF\\TIP\\") + msBopomofo, L"Enable", 1));
    CHECK(SetRegDword(testRoot, std::wstring(L"Software\\Microsoft\\CTF\\InputSession\\00000404\\") + kZhuinClsidStr, L"Active", 1));
    CHECK(SetRegDword(testRoot, std::wstring(L"Software\\Microsoft\\CTF\\InputSession\\00000404\\") + msBopomofo, L"Active", 1));

    const std::wstring asmKey = L"Software\\Microsoft\\CTF\\Assemblies\\0x00000404\\{34745C63-B2F0-4784-8B67-5E12C8701A31}";
    CHECK(SetRegStr(testRoot, asmKey, L"Default", kZhuinClsidStr));
    CHECK(SetRegStr(testRoot, asmKey, L"Profile", kZhuinProfileGuidStr));
    CHECK(SetRegDword(testRoot, asmKey, L"KeyboardLayout", 0x04040404));

    const std::wstring sortBase = L"Software\\Microsoft\\CTF\\SortOrder\\AssemblyItem\\0x00000404\\{34745C63-B2F0-4784-8B67-5E12C8701A31}";
    CHECK(SetRegStr(testRoot, sortBase + L"\\00000000", L"CLSID", kZhuinClsidStr));
    CHECK(SetRegStr(testRoot, sortBase + L"\\00000000", L"Profile", kZhuinProfileGuidStr));
    CHECK(SetRegStr(testRoot, sortBase + L"\\00000001", L"CLSID", msBopomofo));

    // Step A: keep mode (purgeCtfCache = false) clears InputMethodOverride only.
    ClearUserImeRegistry(false, testRoot, false);
    CHECK(!RegValExists(testRoot, L"Control Panel\\International\\User Profile", L"InputMethodOverride"));
    CHECK(RegKeyExists(testRoot, std::wstring(L"Software\\Microsoft\\CTF\\InputSession\\00000404\\") + kZhuinClsidStr));

    // Step B: full purge mode (purgeCtfCache = true) removes every Zhuin entry and keeps Microsoft Bopomofo intact.
    CHECK(SetRegStr(testRoot, L"Control Panel\\International\\User Profile", L"InputMethodOverride", kZhuinTipSpec));
    ClearUserImeRegistry(true, testRoot, false);

    CHECK(!RegValExists(testRoot, L"Control Panel\\International\\User Profile", L"InputMethodOverride"));
    CHECK(!RegValExists(testRoot, L"Control Panel\\International\\User Profile\\zh-Hant-TW", kZhuinTipSpec));
    CHECK(RegValExists(testRoot, L"Control Panel\\International\\User Profile\\zh-Hant-TW", msTip));
    CHECK(!RegValExists(testRoot, L"Control Panel\\International\\User Profile System Backup\\zh-Hant-TW", kZhuinTipSpec));
    CHECK(!RegKeyExists(testRoot, L"Software\\Zhuin"));
    CHECK(!RegKeyExists(testRoot, std::wstring(L"Software\\Microsoft\\CTF\\TIP\\") + kZhuinClsidStr));
    CHECK(RegKeyExists(testRoot, std::wstring(L"Software\\Microsoft\\CTF\\TIP\\") + msBopomofo));
    CHECK(!RegKeyExists(testRoot, std::wstring(L"Software\\Microsoft\\CTF\\InputSession\\00000404\\") + kZhuinClsidStr));
    CHECK(RegKeyExists(testRoot, std::wstring(L"Software\\Microsoft\\CTF\\InputSession\\00000404\\") + msBopomofo));
    CHECK(!RegValExists(testRoot, asmKey, L"Default"));
    CHECK(!RegValExists(testRoot, asmKey, L"Profile"));
    CHECK(RegValExists(testRoot, asmKey, L"KeyboardLayout"));
    CHECK(!RegKeyExists(testRoot, sortBase + L"\\00000000"));
    CHECK(RegKeyExists(testRoot, sortBase + L"\\00000001"));

    RegCloseKey(testRoot);
  }
  DeleteRegTreeView(HKEY_CURRENT_USER, L"Software", (L"ZhuinUninstallTest_" + std::to_wstring(GetCurrentProcessId())).c_str());
  DeleteTreeNow(base);

  printf("%d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
