#include "uninstall_clean.h"
#include "keyboard_ipc.h"
#include <shlobj.h>
#include <tlhelp32.h>
#include <cwctype>
#include <string>
#include <vector>

namespace {

std::wstring Lower(std::wstring s) {
  for (wchar_t& c : s) c = static_cast<wchar_t>(towlower(c));
  return s;
}

bool ContainsI(const std::wstring& haystack, const wchar_t* needle) {
  return Lower(haystack).find(Lower(needle)) != std::wstring::npos;
}

std::wstring KnownUserFolder(REFKNOWNFOLDERID id) {
  HANDLE tok = nullptr;
  OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &tok);
  PWSTR p = nullptr;
  std::wstring out;
  if (SUCCEEDED(SHGetKnownFolderPath(id, 0, tok, &p)) && p) out = p;
  if (p) CoTaskMemFree(p);
  if (tok) CloseHandle(tok);
  return out;
}

std::wstring RegStringValue(HKEY key, const wchar_t* name) {
  wchar_t buf[512] = {};
  DWORD type = 0, sz = sizeof(buf);
  if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(buf), &sz) != ERROR_SUCCESS) return {};
  if (type != REG_SZ && type != REG_EXPAND_SZ) return {};
  buf[511] = L'\0';
  return buf;
}

void DeleteMatchingValues(HKEY root, const wchar_t* subKeyPath, const wchar_t* matchSubstr) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(root, subKeyPath, 0, KEY_READ | KEY_SET_VALUE, &key) != ERROR_SUCCESS) return;
  std::vector<std::wstring> toDelete;
  for (DWORD idx = 0;; ++idx) {
    wchar_t name[512] = {};
    DWORD nameLen = 512, type = 0;
    BYTE data[1024] = {};
    DWORD dataLen = sizeof(data) - sizeof(wchar_t);
    LONG r = RegEnumValueW(key, idx, name, &nameLen, nullptr, &type, data, &dataLen);
    if (r == ERROR_NO_MORE_ITEMS) break;
    if (r != ERROR_SUCCESS) continue;
    bool hit = ContainsI(name, matchSubstr);
    if (!hit && (type == REG_SZ || type == REG_EXPAND_SZ)) {
      hit = ContainsI(reinterpret_cast<const wchar_t*>(data), matchSubstr);
    }
    if (hit) toDelete.emplace_back(name, nameLen);
  }
  for (const std::wstring& n : toDelete) RegDeleteValueW(key, n.c_str());
  RegCloseKey(key);
}

std::vector<std::wstring> EnumSubKeys(HKEY key) {
  std::vector<std::wstring> out;
  for (DWORD idx = 0;; ++idx) {
    wchar_t name[256] = {};
    DWORD len = 256;
    LONG r = RegEnumKeyExW(key, idx, name, &len, nullptr, nullptr, nullptr, nullptr);
    if (r == ERROR_NO_MORE_ITEMS) break;
    if (r == ERROR_SUCCESS) out.emplace_back(name, len);
  }
  return out;
}

}  // namespace

std::wstring NoTrailingSlash(std::wstring p) {
  if (p.size() >= 2 && p.back() == L'.' && (p[p.size() - 2] == L'\\' || p[p.size() - 2] == L'/')) p.pop_back();
  while (!p.empty() && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
  return p;
}

bool IsValidZhuinDir(const std::wstring& path) {
  const std::wstring clean = NoTrailingSlash(path);
  if (clean.size() < 7) return false;
  const std::wstring low = Lower(clean);
  if (low.size() < 6 || (low.substr(low.size() - 6) != L"\\zhuin" && low.substr(low.size() - 6) != L"/zhuin")) return false;
  const DWORD attrs = GetFileAttributesW(clean.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES) return false;
  if (!(attrs & FILE_ATTRIBUTE_DIRECTORY) || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
  return true;
}

bool DeleteTreeNow(const std::wstring& rawPath) {
  const std::wstring path = NoTrailingSlash(rawPath);
  if (path.empty()) return true;
  const DWORD attrs = GetFileAttributesW(path.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES) {
    const DWORD err = GetLastError();
    return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND;
  }
  // Never traverse symlinks or junctions: remove the reparse point itself and leave its target untouched.
  if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
    SetFileAttributesW(path.c_str(), attrs & ~(FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM));
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) return RemoveDirectoryW(path.c_str()) != FALSE;
    return DeleteFileW(path.c_str()) != FALSE;
  }
  if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((path + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
      do {
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        DeleteTreeNow(path + L"\\" + name);
      } while (FindNextFileW(h, &fd));
      FindClose(h);
    }
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    return RemoveDirectoryW(path.c_str()) != FALSE || GetLastError() == ERROR_FILE_NOT_FOUND;
  }
  SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
  return DeleteFileW(path.c_str()) != FALSE || GetLastError() == ERROR_FILE_NOT_FOUND;
}

void RetirePath(const std::wstring& rawPath, bool dir) {
  const std::wstring path = NoTrailingSlash(rawPath);
  if (path.empty()) return;
  const DWORD topAttrs = GetFileAttributesW(path.c_str());
  if (topAttrs == INVALID_FILE_ATTRIBUTES) return;
  if (topAttrs & FILE_ATTRIBUTE_REPARSE_POINT) {
    if (topAttrs & FILE_ATTRIBUTE_DIRECTORY) RemoveDirectoryW(path.c_str());
    else DeleteFileW(path.c_str());
    return;
  }
  if (dir) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((path + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
      do {
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        const bool link = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        const bool sub = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const std::wstring child = path + L"\\" + name;
        if (link) {
          if (sub) RemoveDirectoryW(child.c_str());
          else DeleteFileW(child.c_str());
          continue;
        }
        RetirePath(child, sub);
      } while (FindNextFileW(h, &fd));
      FindClose(h);
    }
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (!RemoveDirectoryW(path.c_str())) MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    return;
  }
  SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
  // Rename first: an open DLL/model keeps its directory entry until handles close unless renamed.
  const std::wstring old = path + L".old" + std::to_wstring(GetTickCount64());
  if (MoveFileExW(path.c_str(), old.c_str(), 0)) {
    if (!DeleteFileW(old.c_str())) MoveFileExW(old.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
  } else if (!DeleteFileW(path.c_str())) {
    MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
  }
}

int RetireOldVersions(std::wstring installDir, std::wstring keepDir) {
  installDir = NoTrailingSlash(installDir);
  keepDir = NoTrailingSlash(keepDir);
  if (!IsValidZhuinDir(installDir)) return 1;
  const size_t slash = keepDir.find_last_of(L'\\');
  if (slash == std::wstring::npos || Lower(keepDir.substr(0, slash)) != Lower(installDir)) return 1;
  const DWORD keepAttrs = GetFileAttributesW(keepDir.c_str());
  if (keepAttrs == INVALID_FILE_ATTRIBUTES || (keepAttrs & FILE_ATTRIBUTE_REPARSE_POINT)) return 1;
  const std::wstring keepName = Lower(keepDir.substr(slash + 1));
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW((installDir + L"\\*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return 0;
  do {
    const std::wstring name = fd.cFileName;
    if (name == L"." || name == L".." || Lower(name) == keepName) continue;
    // Program Files\Zhuin\update holds silent-update state and possibly the running MSI; kept across upgrades.
    if (Lower(name) == L"update" && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
    const std::wstring p = installDir + L"\\" + name;
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
      if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveDirectoryW(p.c_str());
      else DeleteFileW(p.c_str());
      continue;
    }
    RetirePath(p, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  return 0;
}

bool DeleteRegTreeView(HKEY root, const wchar_t* parentPath, const wchar_t* leafName, REGSAM wow64Flag) {
  if (!parentPath || !leafName || !leafName[0]) return false;
  HKEY parent = nullptr;
  LONG r = RegOpenKeyExW(root, parentPath, 0, KEY_READ | KEY_WRITE | DELETE | wow64Flag, &parent);
  if (r == ERROR_FILE_NOT_FOUND || r == ERROR_PATH_NOT_FOUND) return true;
  if (r != ERROR_SUCCESS) return false;
  LONG dr = RegDeleteTreeW(parent, leafName);
  RegCloseKey(parent);
  return dr == ERROR_SUCCESS || dr == ERROR_FILE_NOT_FOUND || dr == ERROR_PATH_NOT_FOUND;
}

void StopZhuinProcesses() {
  if (HWND host = FindWindowW(kTouchKeyboardHostClass, nullptr)) {
    PostMessageW(host, MsgTouchKeyboardCmd(), kKbCmdQuit, 0);
    for (int i = 0; i < 25 && FindWindowW(kTouchKeyboardHostClass, nullptr); ++i) Sleep(20);
  }
  const DWORD selfPid = GetCurrentProcessId();
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return;
  PROCESSENTRY32W pe = {sizeof(pe)};
  for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
    if (pe.th32ProcessID == selfPid) continue;
    if (_wcsicmp(pe.szExeFile, L"zhuin_keyboard.exe") != 0 && _wcsicmp(pe.szExeFile, L"zhuin_update.exe") != 0) continue;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID);
    if (!proc) continue;
    wchar_t img[MAX_PATH * 2] = {};
    DWORD len = MAX_PATH * 2;
    if (QueryFullProcessImageNameW(proc, 0, img, &len) && ContainsI(std::wstring(img, len), L"\\zhuin\\")) {
      if (WaitForSingleObject(proc, 150) != WAIT_OBJECT_0) {
        TerminateProcess(proc, 0);
        WaitForSingleObject(proc, 1000);
      }
    }
    CloseHandle(proc);
  }
  CloseHandle(snap);
}

void ClearUserImeRegistry(bool purgeCtfCache, HKEY userRoot, bool callInputDll) {
  HKEY openedHkcu = nullptr;
  if (userRoot == HKEY_CURRENT_USER && RegOpenCurrentUser(KEY_ALL_ACCESS, &openedHkcu) == ERROR_SUCCESS && openedHkcu) {
    userRoot = openedHkcu;
  }
  struct HkcuGuard {
    HKEY h;
    ~HkcuGuard() {
      if (h) RegCloseKey(h);
    }
  } guard{openedHkcu};

  // Clear InputMethodOverride BEFORE InstallLayoutOrTip(ILOT_UNINSTALL): Windows input.dll refuses
  // to remove a TIP from the user's keyboard list while it is still the default override.
  DeleteMatchingValues(userRoot, L"Control Panel\\International\\User Profile", kZhuinClsidStr);

  if (callInputDll && (userRoot == HKEY_CURRENT_USER || openedHkcu != nullptr)) {
    if (HMODULE m = LoadLibraryExW(L"input.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
      using Fn = BOOL(WINAPI*)(LPCWSTR, DWORD);
      if (auto fn = reinterpret_cast<Fn>(GetProcAddress(m, "InstallLayoutOrTip"))) {
        fn(kZhuinTipSpec, 0x1 /* ILOT_UNINSTALL */);
      }
      FreeLibrary(m);
    }
  }

  if (!purgeCtfCache) return;

  // Remove any remaining per-language user profile & backup values referencing Zhuin's CLSID.
  for (const wchar_t* profRoot :
       {L"Control Panel\\International\\User Profile", L"Control Panel\\International\\User Profile System Backup"}) {
    HKEY pk = nullptr;
    if (RegOpenKeyExW(userRoot, profRoot, 0, KEY_READ, &pk) == ERROR_SUCCESS) {
      const auto langs = EnumSubKeys(pk);
      RegCloseKey(pk);
      for (const std::wstring& lang : langs) {
        DeleteMatchingValues(userRoot, (std::wstring(profRoot) + L"\\" + lang).c_str(), kZhuinClsidStr);
      }
    }
  }

  // HKCU\Software\Zhuin and HKCU\Software\Microsoft\CTF\TIP\{CLSID}
  DeleteRegTreeView(userRoot, L"Software", L"Zhuin");
  DeleteRegTreeView(userRoot, L"Software\\Microsoft\\CTF\\TIP", kZhuinClsidStr);

  // HKCU\Software\Microsoft\CTF\InputSession\<lang>\{CLSID}
  {
    HKEY sess = nullptr;
    if (RegOpenKeyExW(userRoot, L"Software\\Microsoft\\CTF\\InputSession", 0, KEY_READ, &sess) == ERROR_SUCCESS) {
      const auto langs = EnumSubKeys(sess);
      RegCloseKey(sess);
      for (const std::wstring& lang : langs) {
        DeleteRegTreeView(userRoot, (L"Software\\Microsoft\\CTF\\InputSession\\" + lang).c_str(), kZhuinClsidStr);
      }
    }
  }

  // HKCU\Software\Microsoft\CTF\Assemblies\<lang>\{cat}: clear Default / Profile if pointing to Zhuin.
  {
    HKEY asmRoot = nullptr;
    if (RegOpenKeyExW(userRoot, L"Software\\Microsoft\\CTF\\Assemblies", 0, KEY_READ, &asmRoot) == ERROR_SUCCESS) {
      const auto langs = EnumSubKeys(asmRoot);
      RegCloseKey(asmRoot);
      for (const std::wstring& lang : langs) {
        const std::wstring langPath = L"Software\\Microsoft\\CTF\\Assemblies\\" + lang;
        HKEY lk = nullptr;
        if (RegOpenKeyExW(userRoot, langPath.c_str(), 0, KEY_READ, &lk) != ERROR_SUCCESS) continue;
        const auto cats = EnumSubKeys(lk);
        RegCloseKey(lk);
        for (const std::wstring& cat : cats) {
          const std::wstring catPath = langPath + L"\\" + cat;
          HKEY ck = nullptr;
          if (RegOpenKeyExW(userRoot, catPath.c_str(), 0, KEY_READ | KEY_SET_VALUE, &ck) != ERROR_SUCCESS) continue;
          if (_wcsicmp(RegStringValue(ck, L"Default").c_str(), kZhuinClsidStr) == 0) RegDeleteValueW(ck, L"Default");
          if (_wcsicmp(RegStringValue(ck, L"Profile").c_str(), kZhuinProfileGuidStr) == 0) RegDeleteValueW(ck, L"Profile");
          RegCloseKey(ck);
        }
      }
    }
  }

  // HKCU\Software\Microsoft\CTF\SortOrder\AssemblyItem\<lang>\{cat}\<index> where CLSID == Zhuin.
  {
    HKEY sortRoot = nullptr;
    if (RegOpenKeyExW(userRoot, L"Software\\Microsoft\\CTF\\SortOrder\\AssemblyItem", 0, KEY_READ, &sortRoot) == ERROR_SUCCESS) {
      const auto langs = EnumSubKeys(sortRoot);
      RegCloseKey(sortRoot);
      for (const std::wstring& lang : langs) {
        const std::wstring langPath = L"Software\\Microsoft\\CTF\\SortOrder\\AssemblyItem\\" + lang;
        HKEY lk = nullptr;
        if (RegOpenKeyExW(userRoot, langPath.c_str(), 0, KEY_READ, &lk) != ERROR_SUCCESS) continue;
        const auto cats = EnumSubKeys(lk);
        RegCloseKey(lk);
        for (const std::wstring& cat : cats) {
          const std::wstring catPath = langPath + L"\\" + cat;
          HKEY ck = nullptr;
          if (RegOpenKeyExW(userRoot, catPath.c_str(), 0, KEY_READ, &ck) != ERROR_SUCCESS) continue;
          const auto items = EnumSubKeys(ck);
          RegCloseKey(ck);
          for (const std::wstring& item : items) {
            HKEY ik = nullptr;
            const std::wstring itemPath = catPath + L"\\" + item;
            if (RegOpenKeyExW(userRoot, itemPath.c_str(), 0, KEY_READ, &ik) != ERROR_SUCCESS) continue;
            const bool isZhuin = _wcsicmp(RegStringValue(ik, L"CLSID").c_str(), kZhuinClsidStr) == 0 ||
                                 _wcsicmp(RegStringValue(ik, L"Profile").c_str(), kZhuinProfileGuidStr) == 0;
            RegCloseKey(ik);
            if (isZhuin) DeleteRegTreeView(userRoot, catPath.c_str(), item.c_str());
          }
        }
      }
    }
  }
}

void PurgeCurrentUserData() {
  StopZhuinProcesses();
  ClearUserImeRegistry(true, HKEY_CURRENT_USER, true);

  const std::wstring roaming = KnownUserFolder(FOLDERID_RoamingAppData);
  if (!roaming.empty()) {
    const std::wstring appDataZhuin = roaming + L"\\Zhuin";
    if (IsValidZhuinDir(appDataZhuin) || (GetFileAttributesW(appDataZhuin.c_str()) != INVALID_FILE_ATTRIBUTES)) {
      DeleteTreeNow(appDataZhuin);
    }
  }

  const std::wstring local = KnownUserFolder(FOLDERID_LocalAppData);
  if (!local.empty()) {
    const std::wstring localZhuin = local + L"\\Zhuin";
    if (IsValidZhuinDir(localZhuin) || (GetFileAttributesW(localZhuin.c_str()) != INVALID_FILE_ATTRIBUTES)) {
      DeleteTreeNow(localZhuin);
    }
    const std::wstring localTempTrace = local + L"\\Temp\\zhuin-trace.log";
    const DWORD lta = GetFileAttributesW(localTempTrace.c_str());
    if (lta != INVALID_FILE_ATTRIBUTES && !(lta & FILE_ATTRIBUTE_REPARSE_POINT)) {
      SetFileAttributesW(localTempTrace.c_str(), FILE_ATTRIBUTE_NORMAL);
      DeleteFileW(localTempTrace.c_str());
    }
    // Sandboxed AppContainer diagnostic logs (%LOCALAPPDATA%\Packages\*\AC\Temp\zhuin-trace.log).
    const std::wstring pkgs = local + L"\\Packages";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((pkgs + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
      do {
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        const std::wstring logPath = pkgs + L"\\" + name + L"\\AC\\Temp\\zhuin-trace.log";
        const DWORD la = GetFileAttributesW(logPath.c_str());
        if (la != INVALID_FILE_ATTRIBUTES && !(la & FILE_ATTRIBUTE_REPARSE_POINT)) {
          SetFileAttributesW(logPath.c_str(), FILE_ATTRIBUTE_NORMAL);
          DeleteFileW(logPath.c_str());
        }
      } while (FindNextFileW(h, &fd));
      FindClose(h);
    }
  }

  wchar_t tmp[MAX_PATH] = {};
  const DWORD n = GetTempPathW(MAX_PATH, tmp);
  if (n > 0 && n < MAX_PATH) {
    const std::wstring traceLog = std::wstring(tmp, n) + L"zhuin-trace.log";
    const DWORD ta = GetFileAttributesW(traceLog.c_str());
    if (ta != INVALID_FILE_ATTRIBUTES && !(ta & FILE_ATTRIBUTE_REPARSE_POINT)) {
      SetFileAttributesW(traceLog.c_str(), FILE_ATTRIBUTE_NORMAL);
      DeleteFileW(traceLog.c_str());
    }
  }
}

void CleanMachineResidue(std::wstring installFolder) {
  for (REGSAM view : {static_cast<REGSAM>(KEY_WOW64_64KEY), static_cast<REGSAM>(KEY_WOW64_32KEY)}) {
    DeleteRegTreeView(HKEY_LOCAL_MACHINE, L"Software", L"Zhuin", view);
    DeleteRegTreeView(HKEY_LOCAL_MACHINE, L"Software\\Classes\\CLSID", kZhuinClsidStr, view);
    DeleteRegTreeView(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\CTF\\TIP", kZhuinClsidStr, view);
    DeleteRegTreeView(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall", L"Zhuin", view);
  }
  installFolder = NoTrailingSlash(installFolder);
  if (IsValidZhuinDir(installFolder)) {
    RetirePath(installFolder, true);
  }
}
