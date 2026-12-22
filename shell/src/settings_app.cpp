// zhuin_settings.exe: the settings program, drawn with Direct2D in the style of Windows 11
// Settings (see settings_ui.*). Every change is written to %APPDATA%\Zhuin\settings.ini at once;
// the IME picks it up with the next key. Command-line switches for the installer: /enable,
// /disable, /default (keyboard list and default input method), without a window.
#include <windows.h>
#include <commdlg.h>
#include <commctrl.h>
#include <shellapi.h>
#include <msi.h>
#include <restartmanager.h>
#include <tlhelp32.h>
#include <shobjidl.h>
#include <d2d1.h>
#include <msctf.h>
#include <richedit.h>

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <memory>
#include <string>
#include <vector>

#include "settings.h"
#include "settings_ui.h"
#include "tour_ui.h"
#include "xray_window.h"
#include "keyboard_ipc.h"
#include "update_core.h"

HINSTANCE g_hInst = nullptr;  // used by the candidate window code (preview)

#ifdef _MSC_VER  // themed message boxes
#pragma comment(linker, \
    "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' " \
    "processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#endif

namespace {

// The TSF profile as Windows' keyboard-list functions name it: language:{CLSID}{profile}.
const wchar_t kProfile[] = L"0404:{6365A6CA-0250-43D3-9E36-62347A588B14}{E142AC08-0AB5-47D3-A1E5-B3628A7EA897}";
const CLSID kClsidZhuin = {0x6365A6CA, 0x0250, 0x43D3, {0x9E, 0x36, 0x62, 0x34, 0x7A, 0x58, 0x8B, 0x14}};
const GUID kGuidZhuinProfile = {0xE142AC08, 0x0AB5, 0x47D3, {0xA1, 0xE5, 0xB3, 0x62, 0x8A, 0x7E, 0xA8, 0x97}};
const CLSID kClsidTfProfiles = {0x33C53A50, 0xF456, 0x4884, {0xB0, 0x49, 0x85, 0xFD, 0x64, 0x3E, 0xCF, 0xED}};
const IID kIidTfProfileMgr = {0x71C6E74C, 0x0F28, 0x11D8, {0xA8, 0x2A, 0x00, 0x06, 0x5B, 0x84, 0x43, 0x5C}};
const GUID kGuidCatKeyboard = {0x34745C63, 0xB2F0, 0x4784, {0x8B, 0x67, 0x5E, 0x12, 0xC8, 0x70, 0x1A, 0x31}};
const IID kIidTfMessagePump = {0x8f1b8ad8, 0x0b6b, 0x4874, {0x90, 0xc5, 0xbd, 0x76, 0x01, 0x1e, 0x8f, 0x7c}};
const IID kIidTfKeystrokeMgr = {0xaa80e7f0, 0x2021, 0x11d2, {0x93, 0xe0, 0x00, 0x60, 0xb0, 0x67, 0xb8, 0x6e}};

// InstallLayoutOrTip / SetDefaultLayoutOrTip from input.dll (documented, but not in the SDK headers).
bool CallInputDll(const char* name, DWORD flags) {
  HMODULE m = LoadLibraryExW(L"input.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!m) return false;
  using Fn = BOOL(WINAPI*)(LPCWSTR, DWORD);
  auto fn = reinterpret_cast<Fn>(GetProcAddress(m, name));
  bool ok = fn && fn(kProfile, flags);
  FreeLibrary(m);
  return ok;
}
constexpr DWORD kIlotUninstall = 0x1;  // ILOT_UNINSTALL

// Add Zhuin to this user's keyboard list (Settings > Time & language > Language & region).
bool AddToKeyboards() { return CallInputDll("InstallLayoutOrTip", 0); }
bool RemoveFromKeyboards() { return CallInputDll("InstallLayoutOrTip", kIlotUninstall); }
// Make Zhuin the default input method (the "override for default input method" setting).
bool MakeDefault() { return AddToKeyboards() && CallInputDll("SetDefaultLayoutOrTip", 0); }

ITfInputProcessorProfileMgr* g_profileMgr = nullptr;

ITfInputProcessorProfileMgr* ProfileMgr() {
  if (!g_profileMgr) {
    CoCreateInstance(kClsidTfProfiles, nullptr, CLSCTX_INPROC_SERVER, kIidTfProfileMgr,
                     reinterpret_cast<void**>(&g_profileMgr));
  }
  return g_profileMgr;
}

void ReleaseProfileMgr() {
  if (g_profileMgr) {
    g_profileMgr->Release();
    g_profileMgr = nullptr;
  }
}

bool IsZhuinActive() {
  ITfInputProcessorProfileMgr* mgr = ProfileMgr();
  if (!mgr) return false;
  TF_INPUTPROCESSORPROFILE prof = {};
  bool active = false;
  if (SUCCEEDED(mgr->GetActiveProfile(kGuidCatKeyboard, &prof))) {
    active = prof.dwProfileType == TF_PROFILETYPE_INPUTPROCESSOR && IsEqualCLSID(prof.clsid, kClsidZhuin) &&
             IsEqualGUID(prof.guidProfile, kGuidZhuinProfile);
  }
  return active;
}

bool ActivateZhuinProfile() {
  AddToKeyboards();
  ITfInputProcessorProfileMgr* mgr = ProfileMgr();
  if (!mgr) return false;
  // TF_IPPMF_FORPROCESS (0x10000000) | TF_IPPMF_DONTCARECURRENTINPUTLANGUAGE (0x4)
  constexpr DWORD kForProc = 0x10000000 | 0x00000004;
  constexpr DWORD kForSess = 0x20000000 | 0x00000004;
  HRESULT hr = mgr->ActivateProfile(TF_PROFILETYPE_INPUTPROCESSOR, 0x0404, kClsidZhuin, kGuidZhuinProfile, nullptr, kForProc);
  if (FAILED(hr))
    hr = mgr->ActivateProfile(TF_PROFILETYPE_INPUTPROCESSOR, 0x0404, kClsidZhuin, kGuidZhuinProfile, nullptr, kForSess);
  return SUCCEEDED(hr);
}

bool IsProcessElevated() {
  HANDLE tok = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return true;
  TOKEN_ELEVATION elev = {};
  DWORD sz = sizeof(elev);
  const bool elevated = GetTokenInformation(tok, TokenElevation, &elev, sizeof(elev), &sz) && elev.TokenIsElevated != 0;
  CloseHandle(tok);
  return elevated;
}

void MarkWindowPrivate(HWND hwnd) {
  HMODULE m = LoadLibraryExW(L"msctf.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!m) return;
  using Fn = HRESULT(WINAPI*)(HWND, int);
  auto fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(m, "SetInputScope")));
  if (fn) fn(hwnd, 61 /* IS_PRIVATE */);
  FreeLibrary(m);
}

// Uninstalls the MSI package (found by its UpgradeCode) after asking. Learned words in
// %APPDATA%\Zhuin are left in place.
void Uninstall(HWND hwnd) {
  wchar_t code[39] = {};
  if (MsiEnumRelatedProductsW(L"{6E0F4B52-9D1A-4C37-8A55-2B7C1D9E4F10}", 0, 0, code) != ERROR_SUCCESS) {
    MessageBoxW(hwnd, L"找不到透過 MSI 安裝的 Zhuin。\n\n若是用 install.ps1 安裝，請改執行 uninstall.ps1。",
                L"解除安裝 Zhuin", MB_ICONINFORMATION | MB_OK);
    return;
  }
  if (MessageBoxW(hwnd, L"確定要解除安裝 Zhuin 注音輸入法嗎？\n\n使用者資料（自訂詞彙、學習紀錄）會保留在 %APPDATA%\\Zhuin，"
                        L"重新安裝後可繼續使用。",
                  L"解除安裝 Zhuin", MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2) != IDYES)
    return;
  // Progress only, no further prompts: files that running programs still use are removed at the
  // next restart instead of asking to close those programs (the MSI suppresses the restart prompt).
  std::wstring args = std::wstring(L"/x ") + code + L" /passive /norestart";
  if (reinterpret_cast<INT_PTR>(
          ShellExecuteW(hwnd, L"open", SystemExePath(L"msiexec.exe").c_str(), args.c_str(), nullptr, SW_SHOWNORMAL)) <= 32) {
    MessageBoxW(hwnd, L"無法啟動 Windows Installer。", L"解除安裝 Zhuin", MB_ICONERROR | MB_OK);
    return;
  }
  // Close so this program's files are not in use while they are removed.
  if (hwnd) DestroyWindow(hwnd);
}

// ---- Installer helper: retire older versions

// Run by the installer (deferred, elevated) after the new version's files are in place and
// registered: every older version under Program Files\Zhuin (other than `keep`) is moved out of
// the way. Files that running programs still use cannot be deleted, but they can be renamed;
// they are then deleted at the next restart. Removing the old product afterwards finds nothing
// in use, so Windows Installer does not ask to close programs.
void RetirePath(const std::wstring& path, bool dir) {
  if (dir) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((path + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
      do {
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        // A link (junction, symbolic link) is removed itself, never followed: this runs as
        // SYSTEM, and what a link points to is not ours to delete.
        const bool link = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        const bool sub = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (link) {
          const std::wstring p = path + L"\\" + name;
          if (sub) RemoveDirectoryW(p.c_str());
          else DeleteFileW(p.c_str());
          continue;
        }
        RetirePath(path + L"\\" + name, sub);
      } while (FindNextFileW(h, &fd));
      FindClose(h);
    }
    if (!RemoveDirectoryW(path.c_str())) MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    return;
  }
  SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
  // Rename first: a file that is deleted while open keeps its name until it is closed.
  const std::wstring old = path + L".old" + std::to_wstring(GetTickCount64());
  if (MoveFileExW(path.c_str(), old.c_str(), 0)) {
    if (!DeleteFileW(old.c_str())) MoveFileExW(old.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
  } else if (!DeleteFileW(path.c_str())) {
    MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
  }
}

// The installer passes "<folder>\." (a folder ending in a backslash before the closing quote
// would escape the quote): drop the "." and the separators.
std::wstring NoTrailingSlash(std::wstring p) {
  if (p.size() >= 2 && p.back() == L'.' && (p[p.size() - 2] == L'\\' || p[p.size() - 2] == L'/')) p.pop_back();
  while (!p.empty() && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
  return p;
}

int RetireOldVersions(std::wstring installDir, std::wstring keepDir) {
  installDir = NoTrailingSlash(installDir);
  keepDir = NoTrailingSlash(keepDir);
  auto lower = [](std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(towlower(c));
    return s;
  };
  // Only ever touch ...\Zhuin, and only when the version to keep is directly inside it.
  if (installDir.size() < 7 || lower(installDir.substr(installDir.size() - 6)) != L"\\zhuin") return 1;
  if (lower(keepDir.substr(0, keepDir.find_last_of(L'\\'))) != lower(installDir)) return 1;
  const DWORD attrs = GetFileAttributesW(installDir.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return 1;  // not a plain folder
  const DWORD keepAttrs = GetFileAttributesW(keepDir.c_str());
  if (keepAttrs == INVALID_FILE_ATTRIBUTES || (keepAttrs & FILE_ATTRIBUTE_REPARSE_POINT)) return 1;
  const std::wstring keepName = lower(keepDir.substr(keepDir.find_last_of(L'\\') + 1));
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW((installDir + L"\\*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return 0;
  do {
    const std::wstring name = fd.cFileName;
    if (name == L"." || name == L".." || lower(name) == keepName) continue;
    // Program Files\Zhuin\update: the installer running right now may come from there, and it holds
    // the state of silent updates. A plain folder of that name is kept (removed when uninstalling).
    if (lower(name) == L"update" && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
    const std::wstring p = installDir + L"\\" + name;
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {  // a link: remove it, do not follow it
      if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveDirectoryW(p.c_str());
      else DeleteFileW(p.c_str());
      continue;
    }
    RetirePath(p, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  return 0;
}

// ---- Installer helper: after an upgrade, restart the programs that still use the old version

struct Choice {
  std::wstring name, path;
  RM_UNIQUE_PROCESS process;
  bool registered;  // registered with Windows to be restarted (RegisterApplicationRestart)
};

// The command line of another process of this user, "" if it cannot be read.
std::wstring CommandLineOf(DWORD pid) {
  using NtQIP = LONG(WINAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
  auto q = reinterpret_cast<NtQIP>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess")));
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!q || !h) {
    if (h) CloseHandle(h);
    return {};
  }
  std::vector<BYTE> buf(8192);
  ULONG len = 0;
  LONG st = q(h, 60 /* ProcessCommandLineInformation */, buf.data(), static_cast<ULONG>(buf.size()), &len);
  if (st != 0 && len > buf.size()) {
    buf.resize(len);
    st = q(h, 60, buf.data(), static_cast<ULONG>(buf.size()), &len);
  }
  CloseHandle(h);
  if (st != 0) return {};
  struct US { USHORT Length, MaximumLength; PWSTR Buffer; };
  const US* us = reinterpret_cast<const US*>(buf.data());
  return us->Buffer ? std::wstring(us->Buffer, us->Length / sizeof(wchar_t)) : std::wstring();
}

// Asks a program to close as with its X button (WM_CLOSE to its windows), waits for it, and
// starts it again with the same command line. False if it did not close (or could not start).
bool CloseAndRestart(const RM_UNIQUE_PROCESS& procInfo, const std::wstring& path) {
  if (path.empty() || IsProcessElevated()) return false;  // never relaunch user apps from an elevated token
  const DWORD pid = procInfo.dwProcessId;
  HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
  if (!proc) return false;
  // Verify PID has not been recycled before sending WM_CLOSE or restarting.
  FILETIME createTime = {}, exitTime = {}, kernelTime = {}, userTime = {};
  wchar_t actualBuf[MAX_PATH * 2] = {};
  DWORD actualLen = MAX_PATH * 2;
  const bool sameProcess =
      GetProcessTimes(proc, &createTime, &exitTime, &kernelTime, &userTime) &&
      createTime.dwLowDateTime == procInfo.ProcessStartTime.dwLowDateTime &&
      createTime.dwHighDateTime == procInfo.ProcessStartTime.dwHighDateTime &&
      QueryFullProcessImageNameW(proc, 0, actualBuf, &actualLen) &&
      _wcsicmp(actualBuf, path.c_str()) == 0;
  if (!sameProcess) {
    CloseHandle(proc);
    return false;
  }
  std::wstring cmd = CommandLineOf(pid);
  if (cmd.empty()) cmd = L"\"" + path + L"\"";
  EnumWindows([](HWND w, LPARAM l) -> BOOL {
    DWORD owner = 0;
    GetWindowThreadProcessId(w, &owner);
    if (owner == static_cast<DWORD>(l) && IsWindowVisible(w) && !GetWindow(w, GW_OWNER)) PostMessageW(w, WM_CLOSE, 0, 0);
    return TRUE;
  }, static_cast<LPARAM>(pid));
  const bool closed = WaitForSingleObject(proc, 20000) == WAIT_OBJECT_0;
  CloseHandle(proc);
  if (!closed) return false;
  const size_t slash = path.find_last_of(L'\\');
  std::wstring dir = slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
  STARTUPINFOW si = {sizeof(si)};
  PROCESS_INFORMATION pi = {};
  std::vector<wchar_t> line(cmd.begin(), cmd.end());
  line.push_back(0);
  // Explicitly pass trusted `path` as lpApplicationName so an untrusted PEB command line cannot launch a different binary.
  if (!CreateProcessW(path.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.empty() ? nullptr : dir.c_str(), &si, &pi))
    return false;
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
}

// The installer's question after an upgrade: a dialog with the explanation, one check box per
// program (ticked as in `checked`) and 重新開啟勾選的程式 / 略過. False: skipped.
bool AskPrograms(const std::wstring& text, const std::vector<std::wstring>& manualNames, const std::vector<Choice>& choices,
                 std::vector<bool>& checked) {
  // An in-memory dialog template (dialog units).
  std::vector<WORD> t;
  auto align = [&] { if (t.size() % 2) t.push_back(0); };
  auto str = [&](const std::wstring& s) { for (wchar_t c : s) t.push_back(c); t.push_back(0); };
  auto dword = [&](DWORD d) { t.push_back(LOWORD(d)); t.push_back(HIWORD(d)); };
  std::wstring all = text;
  if (!manualNames.empty()) {
    all += L"\n\n另外請自行重新開啟：";
    for (size_t i = 0; i < manualNames.size() && i < 6; ++i) all += (i ? L"、" : L"") + manualNames[i];
  }
  const int width = 300, textH = 62 + (manualNames.empty() ? 0 : 18), rowH = 13;
  const int n = static_cast<int>(std::min<size_t>(choices.size(), 16));
  const int height = 8 + textH + n * rowH + 30;
  const int items = 1 + n + 2;
  dword(WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_CENTER | DS_SETFONT | DS_SETFOREGROUND);
  dword(0);
  t.push_back(static_cast<WORD>(items));
  t.push_back(0); t.push_back(0); t.push_back(width); t.push_back(static_cast<WORD>(height));
  t.push_back(0); t.push_back(0);  // no menu, default class
  str(L"Zhuin 安裝完成");
  t.push_back(9);
  str(L"Microsoft JhengHei UI");
  auto item = [&](DWORD style, short x, short y, short cx, short cy, WORD id, WORD cls, const std::wstring& s) {
    t.resize((t.size() + 1) & ~size_t(1));  // DWORD alignment (WORD units)
    dword(style | WS_CHILD | WS_VISIBLE);
    dword(0);
    t.push_back(x); t.push_back(y); t.push_back(cx); t.push_back(cy); t.push_back(id);
    t.push_back(0xFFFF); t.push_back(cls);
    str(s);
    t.push_back(0);
  };
  item(SS_LEFT, 8, 6, width - 16, static_cast<short>(textH), 0xFFFF, 0x0082, all);
  for (int i = 0; i < n; ++i)
    item(BS_AUTOCHECKBOX | WS_TABSTOP, 14, static_cast<short>(8 + textH + i * rowH), width - 28, 11, static_cast<WORD>(100 + i),
         0x0080, choices[i].name + (choices[i].registered ? L"" : L"（會請它先關閉，再以原來的方式開啟）"));
  item(BS_DEFPUSHBUTTON | WS_TABSTOP, width - 196, static_cast<short>(height - 22), 110, 15, IDOK, 0x0080, L"重新開啟勾選的程式(&R)");
  item(BS_PUSHBUTTON | WS_TABSTOP, width - 80, static_cast<short>(height - 22), 72, 15, IDCANCEL, 0x0080, L"略過(&N)");
  align();
  struct Ctx { std::vector<bool>* checked; int n; };
  Ctx ctx{&checked, n};
  INT_PTR r = DialogBoxIndirectParamW(GetModuleHandleW(nullptr), reinterpret_cast<LPCDLGTEMPLATEW>(t.data()), nullptr,
                                      [](HWND d, UINT msg, WPARAM wp, LPARAM lp) -> INT_PTR {
                                        auto* c = reinterpret_cast<Ctx*>(GetWindowLongPtrW(d, DWLP_USER));
                                        if (msg == WM_INITDIALOG) {
                                          SetWindowLongPtrW(d, DWLP_USER, lp);
                                          c = reinterpret_cast<Ctx*>(lp);
                                          for (int i = 0; i < c->n; ++i)
                                            CheckDlgButton(d, 100 + i, (*c->checked)[i] ? BST_CHECKED : BST_UNCHECKED);
                                          return TRUE;
                                        }
                                        if (msg == WM_COMMAND && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)) {
                                          if (LOWORD(wp) == IDOK && c)
                                            for (int i = 0; i < c->n; ++i) (*c->checked)[i] = IsDlgButtonChecked(d, 100 + i) == BST_CHECKED;
                                          EndDialog(d, LOWORD(wp));
                                          return TRUE;
                                        }
                                        return FALSE;
                                      },
                                      reinterpret_cast<LPARAM>(&ctx));
  for (size_t i = static_cast<size_t>(n); i < checked.size(); ++i) checked[i] = false;  // not shown
  return r == IDOK && std::any_of(checked.begin(), checked.end(), [](bool b) { return b; });
}

// Run from the installer's last page (as the user). Programs that loaded the old IME keep it
// until they restart. Restart Manager lists them; those that support being restarted (they
// registered with RegisterApplicationRestart: File Explorer, Office, most browsers ...) can be
// closed and reopened at once, after asking; the others are named so the user can do it.
void RestartProgramsUsingOldVersion(std::wstring installDir, std::wstring keepDir, const std::wstring& dryRun) {
  installDir = NoTrailingSlash(installDir);
  keepDir = NoTrailingSlash(keepDir);
  const std::wstring keepName = keepDir.substr(keepDir.find_last_of(L'\\') + 1);
  // The old DLLs: renamed in place by /retire (zhuin_tip.dll.old123), deleted at the next restart.
  std::vector<std::wstring> files;
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW((installDir + L"\\*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return;
  do {
    const std::wstring ver = fd.cFileName;
    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || ver == L"." ||
        ver == L".." || _wcsicmp(ver.c_str(), keepName.c_str()) == 0)
      continue;
    for (const wchar_t* arch : {L"x64", L"x86"}) {
      const std::wstring dir = installDir + L"\\" + ver + L"\\" + arch;
      WIN32_FIND_DATAW f2;
      HANDLE h2 = FindFirstFileW((dir + L"\\zhuin_*.dll*").c_str(), &f2);
      if (h2 == INVALID_HANDLE_VALUE) continue;
      do files.push_back(dir + L"\\" + f2.cFileName);
      while (FindNextFileW(h2, &f2));
      FindClose(h2);
    }
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  if (files.empty()) return;

  DWORD session = 0;
  WCHAR key[CCH_RM_SESSION_KEY + 1] = {};
  if (RmStartSession(&session, 0, key) != ERROR_SUCCESS) return;
  std::vector<LPCWSTR> names;
  for (const std::wstring& f : files) names.push_back(f.c_str());
  std::vector<RM_PROCESS_INFO> procs;
  UINT needed = 0, count = 0;
  DWORD reasons = 0, r = RmRegisterResources(session, static_cast<UINT>(names.size()), names.data(), 0, nullptr, 0, nullptr);
  if (r == ERROR_SUCCESS) {
    do {
      procs.resize(needed);
      count = needed;
      r = RmGetList(session, &needed, &count, procs.data(), &reasons);
    } while (r == ERROR_MORE_DATA);
  }
  RmEndSession(session);
  if (r != ERROR_SUCCESS) return;
  procs.resize(count);

  // What to do with each program, decided by its kind and where its program file is:
  //  - this program and the installer (msiexec): nothing, they are closing anyway;
  //  - File Explorer (the desktop, taskbar and Start) and Windows' own background components
  //    (Start menu, search, the touch keyboard ...): never closed. Closing them leaves a black
  //    screen if Windows does not start them again; they use the new version after signing in;
  //  - other Windows programs with a window (classic Notepad, Paint ...): named, to reopen;
  //  - programs with a window that registered with Windows to be restarted: offered to restart;
  //  - other programs with a window: named, to reopen; background programs: nothing.
  wchar_t winDirBuf[MAX_PATH] = {};
  GetWindowsDirectoryW(winDirBuf, MAX_PATH);
  const std::wstring winDir = std::wstring(winDirBuf) + L"\\";
  auto imagePath = [](DWORD pid) {
    std::wstring path;
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
      wchar_t buf[MAX_PATH * 2] = {};
      DWORD n = MAX_PATH * 2;
      if (QueryFullProcessImageNameW(h, 0, buf, &n)) path.assign(buf, n);
      CloseHandle(h);
    }
    return path;
  };
  auto startsWith = [](const std::wstring& s, const std::wstring& prefix) {
    return s.size() >= prefix.size() && _wcsnicmp(s.c_str(), prefix.c_str(), prefix.size()) == 0;
  };
  auto fileName = [](const std::wstring& path) { return path.substr(path.find_last_of(L'\\') + 1); };

  std::vector<Choice> choices;  // offered to restart (ticked: registered with Windows to restart)
  std::vector<std::wstring> manualNames;  // named only
  bool shell = false;
  std::wstring report;  // dry run: kind<TAB>name<TAB>path per program
  auto add = [](std::vector<std::wstring>& v, const std::wstring& n) {
    if (!n.empty() && std::find(v.begin(), v.end(), n) == v.end()) v.push_back(n);
  };
  for (const RM_PROCESS_INFO& p : procs) {
    const std::wstring path = imagePath(p.Process.dwProcessId);
    const std::wstring exe = fileName(path);
    const bool windowed = p.ApplicationType == RmMainWindow || p.ApplicationType == RmOtherWindow || p.ApplicationType == RmConsole;
    const wchar_t* kind;
    if (p.Process.dwProcessId == GetCurrentProcessId() || _wcsicmp(exe.c_str(), L"msiexec.exe") == 0) {
      kind = L"skip";
    } else if (p.ApplicationType == RmExplorer || _wcsicmp(exe.c_str(), L"explorer.exe") == 0) {
      kind = L"shell";
      shell = true;
    } else if (p.ApplicationType == RmService || p.ApplicationType == RmCritical || !windowed) {
      kind = L"skip";
      if (startsWith(path, winDir)) shell = true;  // a Windows background component
    } else if (path.empty() || startsWith(path, winDir)) {
      kind = L"manual";  // a Windows program, or one we may not even query (elevated): never closed by us
    } else if (p.bRestartable && p.ApplicationType == RmMainWindow) {
      kind = L"restart";
    } else {
      kind = L"manual";
    }
    report += std::wstring(kind) + L"\t" + p.strAppName + L"\t" + path + L"\r\n";
    const bool dup = std::any_of(choices.begin(), choices.end(), [&](const Choice& c) { return c.process.dwProcessId == p.Process.dwProcessId; });
    // A name to show: Restart Manager's (the file description), else the file name.
    std::wstring shown = p.strAppName;
    shown.erase(std::remove_if(shown.begin(), shown.end(), [](wchar_t c) { return c < 0x20; }), shown.end());
    if (shown.find_first_not_of(L" \t\u3000") == std::wstring::npos) {
      shown = exe;
      const size_t dot = shown.find_last_of(L'.');
      if (dot != std::wstring::npos) shown.resize(dot);
    }
    if (wcscmp(kind, L"restart") == 0 && !dup) {
      choices.push_back({shown, path, p.Process, true});
    } else if (wcscmp(kind, L"manual") == 0 && !dup) {
      // Non-Windows windowed apps with known path can be offered unchecked; Windows/elevated apps are named only.
      if (!path.empty() && !startsWith(path, winDir) && !IsProcessElevated() &&
          (p.ApplicationType == RmMainWindow || p.ApplicationType == RmOtherWindow))
        choices.push_back({shown, path, p.Process, false});
      else add(manualNames, shown);
    }
  }
  if (!dryRun.empty()) {  // CI: write the decisions instead of asking
    const std::string utf8 = [&] {
      int n = WideCharToMultiByte(CP_UTF8, 0, report.c_str(), static_cast<int>(report.size()), nullptr, 0, nullptr, nullptr);
      std::string out(n, '\0');
      WideCharToMultiByte(CP_UTF8, 0, report.c_str(), static_cast<int>(report.size()), out.data(), n, nullptr, nullptr);
      return out;
    }();
    HANDLE f = CreateFileW(dryRun.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
      DWORD w = 0;
      WriteFile(f, utf8.data(), static_cast<DWORD>(utf8.size()), &w, nullptr);
      CloseHandle(f);
    }
    return;
  }
  if (choices.empty() && manualNames.empty() && !shell) return;
  std::wstring text = L"新版 Zhuin 已安裝完成。\n選字與語言模型的更新，開著的程式在下次切換視窗時就會自動改用，不需要重新開啟；"
                      L"候選字視窗與按鍵功能的改動，要重新開啟程式才會生效。";
  if (shell) text += L"\n檔案總管、工作列與開始功能表不會被關閉。";
  std::vector<bool> checked;
  for (const Choice& c : choices) checked.push_back(c.registered);
  if (!choices.empty()) {
    text += L"\n\n勾選要現在重新開啟的程式（有勾的會關閉再開啟；還沒儲存的文件，程式會先詢問）：";
    if (!AskPrograms(text, manualNames, choices, checked)) return;
  } else {
    if (!manualNames.empty()) text += L"\n\n請自行關閉再開啟：\n" + [&] {
      std::wstring s;
      for (size_t i = 0; i < manualNames.size() && i < 12; ++i) s += L"　• " + manualNames[i] + L"\n";
      return s;
    }();
    MessageBoxW(nullptr, text.c_str(), L"Zhuin 安裝完成", MB_ICONINFORMATION | MB_OK | MB_SETFOREGROUND);
    return;
  }
  // Safety net: should the desktop disappear anyway, start it again.
  auto explorerRunning = [] {
    DWORD session = 0, mine = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &mine);
    bool found = false;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return true;  // cannot tell: do nothing
    PROCESSENTRY32W pe = {sizeof(pe)};
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe))
      found = _wcsicmp(pe.szExeFile, L"explorer.exe") == 0 && ProcessIdToSessionId(pe.th32ProcessID, &session) && session == mine;
    CloseHandle(snap);
    return found;
  };
  const bool hadExplorer = explorerRunning();
  std::vector<std::wstring> failed;
  // Programs registered with Windows to be restarted: Restart Manager closes them politely
  // (they save their state) and starts them again.
  std::vector<RM_UNIQUE_PROCESS> registered;
  for (size_t i = 0; i < choices.size(); ++i)
    if (checked[i] && choices[i].registered) registered.push_back(choices[i].process);
  if (!registered.empty() && RmStartSession(&session, 0, key) == ERROR_SUCCESS) {
    DWORD shut = ERROR_GEN_FAILURE;
    if (RmRegisterResources(session, 0, nullptr, static_cast<UINT>(registered.size()), registered.data(), 0, nullptr) == ERROR_SUCCESS) {
      shut = RmShutdown(session, RmShutdownOnlyRegistered, nullptr);
      if (shut == ERROR_SUCCESS || shut == ERROR_FAIL_SHUTDOWN) RmRestart(session, 0, nullptr);
    }
    RmEndSession(session);
    if (shut != ERROR_SUCCESS)
      for (size_t i = 0; i < choices.size(); ++i)
        if (checked[i] && choices[i].registered) failed.push_back(choices[i].name);
  }
  // The others: asked to close as with the X button, then started again with the same command
  // line (as this user). One that does not close (unsaved work, the user said Cancel) is left.
  for (size_t i = 0; i < choices.size(); ++i) {
    if (!checked[i] || choices[i].registered) continue;
    if (!CloseAndRestart(choices[i].process, choices[i].path)) failed.push_back(choices[i].name);
  }
  Sleep(2000);
  if (hadExplorer && !explorerRunning()) {
    wchar_t exe[MAX_PATH * 2];
    swprintf_s(exe, L"%sexplorer.exe", winDir.c_str());
    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi = {};
    if (CreateProcessW(exe, nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
      CloseHandle(pi.hThread);
      CloseHandle(pi.hProcess);
    }
  }
  if (!failed.empty()) {
    std::wstring msg = L"這些程式沒有重新開啟（可能還在等你儲存文件），請自行關閉再開啟：\n";
    for (const std::wstring& n : failed) msg += L"　• " + n + L"\n";
    MessageBoxW(nullptr, msg.c_str(), L"Zhuin 安裝完成", MB_ICONINFORMATION | MB_OK | MB_SETFOREGROUND);
  }
}

// ---- About information

std::wstring InstalledVersion() {
  wchar_t code[39] = {};
  if (MsiEnumRelatedProductsW(L"{6E0F4B52-9D1A-4C37-8A55-2B7C1D9E4F10}", 0, 0, code) != ERROR_SUCCESS)
    return L"開發版（不是用 MSI 安裝）";
  wchar_t ver[64] = {};
  DWORD n = 64;
  if (MsiGetProductInfoW(code, INSTALLPROPERTY_VERSIONSTRING, ver, &n) != ERROR_SUCCESS) return L"";
  return std::wstring(L"版本 ") + ver;
}

std::wstring ModelInfo() {
  wchar_t path[MAX_PATH];
  DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
  std::wstring dir(path, n);
  dir = dir.substr(0, dir.find_last_of(L"\\/"));
  for (const std::wstring& m : {dir + L"\\model\\model.bin", dir + L"\\..\\model\\model.bin"}) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(m.c_str(), GetFileExInfoStandard, &d)) continue;
    const unsigned long long bytes = (static_cast<unsigned long long>(d.nFileSizeHigh) << 32) | d.nFileSizeLow;
    SYSTEMTIME st;
    FILETIME local;
    FileTimeToLocalFileTime(&d.ftLastWriteTime, &local);
    FileTimeToSystemTime(&local, &st);
    wchar_t buf[128];
    swprintf_s(buf, L"三連語言模型 model.bin，%llu MB，%04u-%02u-%02u", bytes >> 20, st.wYear, st.wMonth, st.wDay);
    return buf;
  }
  return L"";
}

// ---- Backup: folder and file pickers

bool PickFolder(HWND hwnd, const wchar_t* title, std::wstring* out) {
  IFileOpenDialog* dlg = nullptr;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
  DWORD opts = 0;
  dlg->GetOptions(&opts);
  dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
  dlg->SetTitle(title);
  bool ok = false;
  if (SUCCEEDED(dlg->Show(hwnd))) {
    IShellItem* item = nullptr;
    if (SUCCEEDED(dlg->GetResult(&item))) {
      PWSTR path = nullptr;
      if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
        *out = path;
        CoTaskMemFree(path);
        ok = true;
      }
      item->Release();
    }
  }
  dlg->Release();
  return ok;
}

bool PickTextFile(HWND hwnd, std::wstring* out) {
  IFileOpenDialog* dlg = nullptr;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
  const COMDLG_FILTERSPEC types[] = {{L"文字檔 (*.txt; *.tsv; *.csv)", L"*.txt;*.tsv;*.csv"}, {L"所有檔案", L"*.*"}};
  dlg->SetFileTypes(2, types);
  dlg->SetTitle(L"選擇詞彙清單");
  bool ok = false;
  if (SUCCEEDED(dlg->Show(hwnd))) {
    IShellItem* item = nullptr;
    if (SUCCEEDED(dlg->GetResult(&item))) {
      PWSTR path = nullptr;
      if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
        *out = path;
        CoTaskMemFree(path);
        ok = true;
      }
      item->Release();
    }
  }
  dlg->Release();
  return ok;
}

// ---- Window

SettingsUI* g_ui = nullptr;
ID2D1Factory* g_d2d = nullptr;
ID2D1HwndRenderTarget* g_rt = nullptr;
UINT g_dpi = 96;
bool g_tracking = false;
bool g_mica = false;               // the Mica backdrop is on (transparent client area)
HWND g_editWord = nullptr, g_editReading = nullptr, g_editSearch = nullptr;
HFONT g_editFont = nullptr;
HBRUSH g_editBrush = nullptr;
COLORREF g_editBg = 0, g_editText = 0;
RECT g_editRect[3] = {};

float Dip(int px) { return px * 96.0f / static_cast<float>(g_dpi); }
int Px(float dip) { return static_cast<int>(std::lround(dip * static_cast<float>(g_dpi) / 96.0f)); }

UINT WindowDpi(HWND hwnd) {
  using Fn = UINT(WINAPI*)(HWND);
  static Fn fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow")));
  if (fn) return fn(hwnd);
  HDC dc = GetDC(nullptr);
  UINT d = static_cast<UINT>(GetDeviceCaps(dc, LOGPIXELSX));
  ReleaseDC(nullptr, dc);
  return d;
}

// Title bar and pop-up menus follow the theme in use (Windows 10 1809+; ignored elsewhere).
void ApplyWindowTheme(HWND hwnd, bool isDark) {
  const BOOL dark = isDark ? TRUE : FALSE;
  using SetAttr = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
  static HMODULE dwmMod = LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  static SetAttr setAttr =
      dwmMod ? reinterpret_cast<SetAttr>(reinterpret_cast<void*>(GetProcAddress(dwmMod, "DwmSetWindowAttribute"))) : nullptr;
  if (setAttr) setAttr(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
  // uxtheme: SetPreferredAppMode (ordinal 135) and FlushMenuThemes (136) make menus dark.
  using SetMode = int(WINAPI*)(int);
  using Flush = void(WINAPI*)();
  static const struct UxFns {
    SetMode setMode = nullptr;
    Flush flush = nullptr;
  } uxFns = [] {
    UxFns f;
    OSVERSIONINFOW os = {sizeof(os)};
    using RtlGetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
    auto getVersion = reinterpret_cast<RtlGetVersion>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")));
    if (getVersion && getVersion(&os) == 0 && os.dwMajorVersion >= 10 && os.dwBuildNumber >= 18362) {
      HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
      if (ux) {
        f.setMode = reinterpret_cast<SetMode>(reinterpret_cast<void*>(GetProcAddress(ux, MAKEINTRESOURCEA(135))));
        f.flush = reinterpret_cast<Flush>(reinterpret_cast<void*>(GetProcAddress(ux, MAKEINTRESOURCEA(136))));
      }
    }
    return f;
  }();
  if (uxFns.setMode) uxFns.setMode(dark ? 2 /*ForceDark*/ : 3 /*ForceLight*/);
  if (uxFns.flush) uxFns.flush();
}

void ApplyTheme(HWND hwnd) { ApplyWindowTheme(hwnd, g_ui->Dark()); }

DWORD WindowsBuild() {
  static const DWORD build = [] {
    OSVERSIONINFOW os = {sizeof(os), 0, 0, 0, 0, {}};
    using RtlGetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
    auto getVersion = reinterpret_cast<RtlGetVersion>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")));
    return getVersion && getVersion(&os) == 0 ? os.dwBuildNumber : 0ul;
  }();
  return build;
}

// Mica (Windows 11 22H2+): the system backdrop shows through a transparent client area.
bool ApplyWindowBackdrop(HWND hwnd, bool wantMica, bool* micaFlag, ID2D1HwndRenderTarget** rt) {
  struct Margins {
    int left, right, top, bottom;
  };
  using Extend = HRESULT(WINAPI*)(HWND, const Margins*);
  using SetAttr = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
  static HMODULE dwm = LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  static Extend extend = dwm ? reinterpret_cast<Extend>(reinterpret_cast<void*>(GetProcAddress(dwm, "DwmExtendFrameIntoClientArea"))) : nullptr;
  static SetAttr setAttr = dwm ? reinterpret_cast<SetAttr>(reinterpret_cast<void*>(GetProcAddress(dwm, "DwmSetWindowAttribute"))) : nullptr;
  bool want = wantMica && WindowsBuild() >= 22621 && extend && setAttr;
  if (want) {
    const Margins all = {-1, -1, -1, -1};
    const int mainWindow = 2;  // DWMSBT_MAINWINDOW
    want = SUCCEEDED(extend(hwnd, &all)) && SUCCEEDED(setAttr(hwnd, 38 /*DWMWA_SYSTEMBACKDROP_TYPE*/, &mainWindow, sizeof(int)));
  }
  if (!want && extend && setAttr) {
    const Margins none = {0, 0, 0, 0};
    const int noBackdrop = 1;  // DWMSBT_NONE
    extend(hwnd, &none);
    setAttr(hwnd, 38, &noBackdrop, sizeof(int));
  }
  if (want != *micaFlag && *rt) {  // the render target's alpha mode depends on it
    (*rt)->Release();
    *rt = nullptr;
  }
  *micaFlag = want;
  return want;
}

void ApplyBackdrop(HWND hwnd) {
  // Mica tints with the Windows colours: not under a fixed palette (paper, deep sea, vivid).
  const bool want = ApplyWindowBackdrop(hwnd, g_ui->Settings().mica && !g_ui->UsesPreset(), &g_mica, &g_rt);
  g_ui->SetMica(want);
}

void UpdateEditFont() {
  HFONT next = CreateFontW(-Px(g_ui->BodySize()), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft JhengHei UI");
  if (!next) return;
  for (HWND e : {g_editWord, g_editReading, g_editSearch})
    if (e) SendMessageW(e, WM_SETFONT, reinterpret_cast<WPARAM>(next), TRUE);
  if (g_editFont) DeleteObject(g_editFont);
  g_editFont = next;
}

// The edit boxes of the "add a word" card: child windows inside the frames drawn by SettingsUI.
void PlaceEdits() {
  SettingsUI::Rect a, b, c;
  const bool form = g_ui->FormRects(&a, &b), search = g_ui->SearchRect(&c);
  HWND edits[3] = {g_editWord, g_editReading, g_editSearch};
  const SettingsUI::Rect* rects[3] = {&a, &b, &c};
  const bool shown[3] = {form, form, search};
  for (int i = 0; i < 3; ++i) {
    if (!edits[i]) continue;
    if (!shown[i]) {
      ShowWindow(edits[i], SW_HIDE);
      continue;
    }
    const int lineH = Px(g_ui->BodySize() * 1.45f);
    const RECT r = {Px(rects[i]->left) + 10, (Px(rects[i]->top) + Px(rects[i]->bottom) - lineH) / 2,
                    Px(rects[i]->right) - 10, (Px(rects[i]->top) + Px(rects[i]->bottom) + lineH) / 2};
    if (!EqualRect(&r, &g_editRect[i]) || !IsWindowVisible(edits[i])) {
      g_editRect[i] = r;
      SetWindowPos(edits[i], nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
  }
}

void LaunchKeyboardExe(const wchar_t* arg) {
  wchar_t self[MAX_PATH * 2] = {};
  if (GetModuleFileNameW(nullptr, self, MAX_PATH * 2) == 0) return;
  std::wstring p(self);
  const size_t slash = p.find_last_of(L"\\/");
  if (slash == std::wstring::npos) return;
  const std::wstring exe = p.substr(0, slash + 1) + L"zhuin_keyboard.exe";
  if (GetFileAttributesW(exe.c_str()) != INVALID_FILE_ATTRIBUTES) {
    ShellExecuteW(nullptr, L"open", exe.c_str(), arg, nullptr, SW_SHOWNORMAL);
  }
}

// ---- Software updates: zhuin_update.exe goes online, this program only starts it and shows what it
// wrote down.

constexpr UINT_PTR kUpdateTimer = 8;
constexpr UINT kMsgAskUpdates = WM_APP + 2;
UpdatePrefs g_savedUpdate;  // as in update.ini
bool g_choosing = false;    // a drop-down list is open: the page under it must stay as it is

UINT MsgSettingsPage() {  // from a second start with /page update
  static const UINT m = RegisterWindowMessageW(L"ZhuinSettingsPage");
  return m;
}

void RefreshUpdate() {
  SettingsUI::UpdateView v;
  v.installed = InstalledVersion4();
  v.user = LoadUpdateState(UserStatePath());
  v.silent = LoadUpdateState(SilentStatePath());
  v.busy = UpdateBusy();
  v.restart = RestartPending(v.silent, UnixNow(), GetTickCount64());
  g_ui->SetUpdate(g_ui->Update(), v);
}

// True when something the update page shows has changed since the last call.
bool UpdateChanged() {
  static unsigned long long user = 0, silent = 0;
  static bool busy = false;
  const unsigned long long u = FileStamp(UserStatePath()), s = FileStamp(SilentStatePath());
  const bool b = UpdateBusy();
  const bool changed = u != user || s != silent || b != busy;
  user = u, silent = s, busy = b;
  return changed;
}

// Starts zhuin_update.exe; with `elevate`, asks for an administrator and waits for the result.
bool RunUpdater(HWND hwnd, const wchar_t* args, bool elevate) {
  const std::wstring exe = ProgramDir() + L"\\zhuin_update.exe";
  SHELLEXECUTEINFOW x = {sizeof(x)};
  x.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | (elevate ? SEE_MASK_FLAG_NO_UI : 0);
  x.hwnd = hwnd;
  x.lpVerb = elevate ? L"runas" : L"open";
  x.lpFile = exe.c_str();
  x.lpParameters = args;
  x.nShow = SW_SHOWNORMAL;
  if (!ShellExecuteExW(&x)) return false;
  DWORD code = 0;
  if (elevate && x.hProcess) {
    WaitForSingleObject(x.hProcess, 30000);
    GetExitCodeProcess(x.hProcess, &code);
  }
  if (x.hProcess) CloseHandle(x.hProcess);
  return code == 0;
}

// Saves the choice on the update page. Silent installation needs an administrator's agreement once.
void SaveUpdate(HWND hwnd) {
  UpdatePrefs& p = g_ui->Update();
  if (p.mode == g_savedUpdate.mode && p.days == g_savedUpdate.days && p.custom == g_savedUpdate.custom && p.asked == g_savedUpdate.asked) return;
  if (p.mode == kUpdateSilent && !SilentAllowed()) {
    const bool agreed =
        MessageBoxW(hwnd,
                    L"靜默安裝會在背景以系統權限更新 Zhuin，不再逐次詢問。\n只會安裝以 Zhuin 專屬金鑰簽署的新版本。\n\n"
                    L"需要系統管理員同意一次。要繼續嗎？",
                    L"Zhuin 軟體更新", MB_ICONQUESTION | MB_OKCANCEL) == IDOK &&
        RunUpdater(hwnd, L"/allow-silent on", true) && SilentAllowed();
    if (!agreed) {
      p.mode = kUpdateDownload;
      MessageBoxW(hwnd, L"沒有管理員同意，已改為「自動檢查並下載」。", L"Zhuin 軟體更新", MB_ICONINFORMATION);
    }
  }
  p.asked = true;  // chosen here: no need to ask
  if (SaveUpdatePrefs(p)) g_savedUpdate = p;
  else MessageBoxW(hwnd, L"無法寫入更新設定。", L"Zhuin", MB_ICONERROR);
  RefreshUpdate();
}

// The one-time question, for installed copies only. Returns true for "其他選項".
bool AskAboutUpdates(HWND hwnd) {
  UpdatePrefs p = LoadUpdatePrefs();
  if (p.asked || ProtectedUpdateDir().empty()) return false;
  using Fn = HRESULT(WINAPI*)(const TASKDIALOGCONFIG*, int*, int*, BOOL*);
  HMODULE m = GetModuleHandleW(L"comctl32.dll");
  auto dialog = m ? reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(m, "TaskDialogIndirect"))) : nullptr;
  if (!dialog) return false;
  enum { kWeekly = 101, kNo, kMore };
  const TASKDIALOG_BUTTON buttons[] = {
      {kWeekly, L"每週自動檢查\n有新版本時通知我，由我決定要不要安裝"},
      {kNo, L"不要\n不連線到網路；之後可以在「設定 > 軟體更新」手動檢查"},
      {kMore, L"其他選項…\n自動下載、靜默安裝，或改變檢查頻率"},
  };
  TASKDIALOGCONFIG c = {sizeof(c)};
  c.hwndParent = hwnd;
  c.hInstance = g_hInst;
  c.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
  c.pszWindowTitle = L"Zhuin 軟體更新";
  c.pszMainIcon = TD_INFORMATION_ICON;
  c.pszMainInstruction = L"要讓 Zhuin 自動檢查更新嗎？";
  c.pszContent = L"檢查時只會連線到 GitHub，不會傳送你輸入的內容或任何識別碼。輸入法本身不連網。";
  c.cButtons = 3;
  c.pButtons = buttons;
  c.nDefaultButton = kWeekly;
  int pick = 0;
  if (FAILED(dialog(&c, &pick, nullptr, nullptr))) return false;
  if (pick == kWeekly) p.mode = kUpdateCheck, p.days = 7, p.custom = false;
  p.asked = true;
  SaveUpdatePrefs(p);
  g_savedUpdate = p;
  if (g_ui) {
    g_ui->Update() = p;
    RefreshUpdate();
  }
  return pick == kMore;
}

void GoUpdatePage() { g_ui->SetPage(g_ui->PageNamed(L"軟體更新")); }

void Save(HWND hwnd) {
  SaveUpdate(hwnd);
  if (!SaveSettings(g_ui->Settings())) MessageBoxW(hwnd, L"無法寫入設定檔。", L"Zhuin", MB_ICONERROR);
  ShareWithSandboxedApps(g_ui->Settings().appWords);
  ApplyTheme(hwnd);
  ApplyBackdrop(hwnd);
  for (HWND e : {g_editWord, g_editReading, g_editSearch})
    if (e) InvalidateRect(e, nullptr, TRUE);  // colours may have changed
  if (HWND kbHost = FindWindowW(kTouchKeyboardHostClass, nullptr)) {
    PostMessageW(kbHost, MsgTouchKeyboardCmd(), kKbCmdReloadSettings, 0);
  } else if (g_ui->Settings().touchKeyboardFab) {
    LaunchKeyboardExe(L"/fab");
  }
}

constexpr UINT_PTR kAnimTimer = 7;

void Redraw(HWND hwnd) {
  PlaceEdits();
  InvalidateRect(hwnd, nullptr, FALSE);
  // While something moves (page change, a switch), draw again about 60 times a second.
  if (g_ui->Animating()) SetTimer(hwnd, kAnimTimer, 15, nullptr);
}

std::wstring EditText(HWND e) {
  wchar_t buf[256] = {};
  GetWindowTextW(e, buf, 256);
  return buf;
}

void ReloadWordsAndStats() {
  std::vector<UserWord> words = LoadUserWords();
  ShareWithSandboxedApps(g_ui->Settings().appWords);  // the list may have been rewritten
  size_t picks = 0, sentences = 0;
  LearningStats(&picks, &sentences);
  g_ui->SetWordsAndStats(std::move(words), picks, sentences);
}

void AddWordFromEdits(HWND hwnd) {
  std::wstring word = EditText(g_editWord), typed = EditText(g_editReading), reading, error;
  word.erase(0, word.find_first_not_of(L" \t\x3000"));
  word.erase(word.find_last_not_of(L" \t\x3000") + 1);
  if (word.empty()) {
    MessageBoxW(hwnd, L"請先輸入要加入的詞。", L"新增詞彙", MB_ICONINFORMATION);
    SetFocus(g_editWord);
    return;
  }
  if (word.find_first_of(L"\t#") != std::wstring::npos || word.size() > 16) {
    MessageBoxW(hwnd, L"詞不能包含 Tab 或 #，最多 16 個字。", L"新增詞彙", MB_ICONINFORMATION);
    return;
  }
  if (!NormalizeReading(word, typed, &reading, &error)) {
    MessageBoxW(hwnd, error.c_str(), L"新增詞彙", MB_ICONINFORMATION);
    SetFocus(g_editReading);
    return;
  }
  for (const UserWord& w : LoadUserWords()) {
    if (w.word == word) {
      MessageBoxW(hwnd, (L"「" + word + L"」已經在詞彙清單裡。").c_str(), L"新增詞彙", MB_ICONINFORMATION);
      return;
    }
  }
  if (!AddUserWord(word, reading)) {
    MessageBoxW(hwnd, L"無法寫入 user_words.tsv。", L"新增詞彙", MB_ICONERROR);
    return;
  }
  SetWindowTextW(g_editWord, L"");
  SetWindowTextW(g_editReading, L"");
  SetFocus(g_editWord);
  ReloadWordsAndStats();
}

void ShowChoice(HWND hwnd) {
  const auto options = g_ui->ChoiceOptions();
  if (options.empty()) return;
  HMENU menu = CreatePopupMenu();
  const int sel = g_ui->ChoiceSelected();
  for (size_t i = 0; i < options.size(); ++i)
    AppendMenuW(menu, MF_STRING | (static_cast<int>(i) == sel ? MF_CHECKED : 0), i + 1, options[i].c_str());
  const SettingsUI::Rect r = g_ui->ChoiceRect();
  POINT pt = {Px(r.left), Px(r.bottom) + 2};
  ClientToScreen(hwnd, &pt);
  g_choosing = true;
  const int cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y, hwnd, nullptr);
  g_choosing = false;
  DestroyMenu(menu);
  if (cmd > 0) {
    g_ui->SetChoice(cmd - 1);
    Save(hwnd);
  }
  Redraw(hwnd);
}

void Perform(HWND hwnd, SettingsUI::Action a) {
  using A = SettingsUI::Action;
  switch (a) {
    case A::None:
      break;
    case A::Changed:
      Save(hwnd);
      break;
    case A::Choose:
      ShowChoice(hwnd);
      break;
    case A::PickColor: {
      // The Windows colour dialog, opened with the custom colour; the 16 custom swatches persist
      // while the settings program is open.
      static COLORREF custom[16] = {};
      CHOOSECOLORW cc = {};
      cc.lStructSize = sizeof(cc);
      cc.hwndOwner = hwnd;
      cc.rgbResult = g_ui->PickColorCurrent();
      cc.lpCustColors = custom;
      cc.Flags = CC_FULLOPEN | CC_RGBINIT | CC_ANYCOLOR;
      if (ChooseColorW(&cc)) g_ui->SetPickedColor(cc.rgbResult);
      Save(hwnd);  // the custom swatch was chosen either way
      break;
    }
    case A::AddKeyboard:
      if (AddToKeyboards())
        MessageBoxW(hwnd, L"已把「注音 (Zhuin)」加入中文（臺灣）的鍵盤清單，可以用 Win+Space 切換。", L"Zhuin", MB_ICONINFORMATION);
      else
        MessageBoxW(hwnd, L"無法加入鍵盤清單。請到「設定 > 時間與語言 > 語言與地區 > 中文（臺灣）> 鍵盤」手動新增。", L"Zhuin",
                    MB_ICONWARNING);
      break;
    case A::MakeDefault:
      if (MakeDefault())
        MessageBoxW(hwnd, L"已把「注音 (Zhuin)」設為預設輸入法。\n\n要改回來，到「設定 > 時間與語言 > 輸入 > 進階鍵盤設定 > 覆寫預設輸入法」。",
                    L"Zhuin", MB_ICONINFORMATION);
      else
        MessageBoxW(hwnd, L"無法設為預設輸入法。請到「設定 > 時間與語言 > 輸入 > 進階鍵盤設定 > 覆寫預設輸入法」選擇 Zhuin。", L"Zhuin",
                    MB_ICONWARNING);
      break;
    case A::ResetDefaults:
      if (MessageBoxW(hwnd, L"要把所有設定還原成預設值嗎？\n\n自訂詞彙與學習紀錄不受影響。", L"Zhuin",
                      MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2) == IDYES) {
        const ZhuinSettings old = g_ui->Settings();
        g_ui->Settings() = ZhuinSettings{};
        g_ui->Settings().resetPicks = old.resetPicks;  // counters, not preferences
        g_ui->Settings().resetSentences = old.resetSentences;
        g_ui->Settings().reloadLearning = old.reloadLearning;
        g_ui->Update() = UpdatePrefs{};  // offline again
        g_ui->Update().asked = true;
        g_ui->SetPage(g_ui->Page());
        Save(hwnd);
      }
      break;
    case A::EditWords:
      OpenUserWordsFile();
      break;
    case A::GoWords:
      g_ui->SetPage(g_ui->PageNamed(L"詞彙與學習"));
      break;
    case A::StartTour: {
      wchar_t self[MAX_PATH * 2] = {};
      if (GetModuleFileNameW(nullptr, self, MAX_PATH * 2) > 0) {
        std::wstring cmd = std::wstring(L"\"") + self + L"\" /tour";
        std::vector<wchar_t> buf(cmd.begin(), cmd.end());
        buf.push_back(0);
        STARTUPINFOW si = {sizeof(si)};
        PROCESS_INFORMATION pi = {};
        if (CreateProcessW(self, buf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
          CloseHandle(pi.hThread);
          CloseHandle(pi.hProcess);
        }
      }
      break;
    }
    case A::OpenXRay: {
      wchar_t self[MAX_PATH * 2] = {};
      if (GetModuleFileNameW(nullptr, self, MAX_PATH * 2) > 0) {
        std::wstring cmd = std::wstring(L"\"") + self + L"\" /xray";
        std::vector<wchar_t> buf(cmd.begin(), cmd.end());
        buf.push_back(0);
        STARTUPINFOW si = {sizeof(si)};
        PROCESS_INFORMATION pi = {};
        if (CreateProcessW(self, buf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
          CloseHandle(pi.hThread);
          CloseHandle(pi.hProcess);
        }
      }
      break;
    }
    case A::OpenFolder:
      OpenUserDataFolder();
      break;
    case A::Uninstall:
      Uninstall(hwnd);
      return;  // the window may be gone
    case A::AddWord:
      AddWordFromEdits(hwnd);
      break;
    case A::RemoveWord: {
      const std::wstring w = g_ui->ActionData();
      if (MessageBoxW(hwnd, (L"要刪除自訂詞彙「" + w + L"」嗎？").c_str(), L"Zhuin", MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2) == IDYES) {
        if (!RemoveUserWord(w)) MessageBoxW(hwnd, L"無法寫入 user_words.tsv。", L"Zhuin", MB_ICONERROR);
        ReloadWordsAndStats();
      }
      break;
    }
    case A::EditQuickText:
      OpenQuickTextFile();
      break;
    case A::ExportData: {
      std::wstring folder, result;
      if (!PickFolder(hwnd, L"匯出到哪個資料夾？", &folder)) break;
      const int n = ExportUserData(folder, &result);
      if (n < 0) MessageBoxW(hwnd, result.c_str(), L"匯出", MB_ICONERROR);
      else
        MessageBoxW(hwnd, (L"已匯出 " + std::to_wstring(n) + L" 個檔案到：\n" + result + L"\n\n在另一台電腦用「匯入」選這個資料夾即可還原。").c_str(),
                    L"匯出", MB_ICONINFORMATION);
      break;
    }
    case A::ImportData: {
      std::wstring folder, error;
      if (!PickFolder(hwnd, L"選擇備份資料夾（「Zhuin 備份 …」）", &folder)) break;
      if (!HasUserData(folder)) {
        MessageBoxW(hwnd, L"這個資料夾裡沒有 Zhuin 的資料（settings.ini、user_words.tsv…）。\n請選擇用「匯出」建立的「Zhuin 備份」資料夾。",
                    L"匯入", MB_ICONINFORMATION);
        break;
      }
      if (MessageBoxW(hwnd, L"要用這個備份取代目前的設定、自訂詞彙與學習紀錄嗎？\n\n目前的資料會先另存在使用者資料夾的 before-import。",
                      L"匯入", MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2) != IDYES)
        break;
      const int n = ImportUserData(folder, &error);
      g_ui->Settings() = LoadSettings();  // the imported settings, so later saves keep them
      g_ui->SetPage(g_ui->Page());
      ApplyTheme(hwnd);
      ApplyBackdrop(hwnd);
      ReloadWordsAndStats();
      if (!error.empty()) MessageBoxW(hwnd, error.c_str(), L"匯入", MB_ICONWARNING);
      else
        MessageBoxW(hwnd, (L"已匯入 " + std::to_wstring(n) + L" 個檔案。各程式在下一次按鍵時就會套用。").c_str(), L"匯入",
                    MB_ICONINFORMATION);
      break;
    }
    case A::ImportWords: {
      std::wstring file, error;
      if (!PickTextFile(hwnd, &file)) break;
      int added = 0, skipped = 0;
      if (!ImportWordList(file, &added, &skipped, &error)) {
        MessageBoxW(hwnd, error.c_str(), L"匯入詞彙清單", MB_ICONERROR);
        break;
      }
      ReloadWordsAndStats();
      MessageBoxW(hwnd, (L"加入 " + std::to_wstring(added) + L" 個詞" +
                         (skipped ? L"，略過 " + std::to_wstring(skipped) + L" 個（已經有、太長或格式不符）" : L"") + L"。").c_str(),
                  L"匯入詞彙清單", MB_ICONINFORMATION);
      break;
    }
    case A::ClearPicks:
    case A::ClearSentences: {
      const bool picks = a == A::ClearPicks;
      const wchar_t* what = picks ? L"選字紀錄（選過的字詞與單字的預設選擇）" : L"整句學習（詞語接續的紀錄）";
      if (MessageBoxW(hwnd, (std::wstring(L"要清除") + what + L"嗎？\n\n這個動作無法復原；自訂詞彙不受影響。").c_str(), L"Zhuin",
                      MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2) == IDYES) {
        DeleteLearning(picks, !picks);
        // The IME (in every program) sees the counter change and forgets it in memory too.
        if (picks) ++g_ui->Settings().resetPicks;
        else ++g_ui->Settings().resetSentences;
        Save(hwnd);
        ReloadWordsAndStats();
      }
      break;
    }
    case A::ToggleTouchKeyboard:
      if (HWND kbHost = FindWindowW(kTouchKeyboardHostClass, nullptr)) {
        PostMessageW(kbHost, MsgTouchKeyboardCmd(), kKbCmdToggle, 0);
      } else {
        LaunchKeyboardExe(L"/toggle");
      }
      break;
    case A::CheckUpdate:
    case A::InstallUpdate:
      if (!UpdateBusy() && !RunUpdater(hwnd, a == A::CheckUpdate ? L"/check-now" : L"/install", false))
        MessageBoxW(hwnd, L"無法啟動更新程式（zhuin_update.exe）。請重新安裝 Zhuin。", L"Zhuin", MB_ICONERROR);
      break;
    case A::UpdateNotes:
      if (Version4 v; g_ui->UpdateAvailable(&v))
        ShellExecuteW(hwnd, L"open", (std::wstring(kUpdateRepo) + L"/releases/tag/v" + v.ProductText()).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
      break;
    case A::ResetKeyboardPos:
      g_ui->Settings().keyboardX = -1;
      g_ui->Settings().keyboardY = -1;
      g_ui->Settings().fabEdge = 1;
      g_ui->Settings().fabY = -1;
      Save(hwnd);
      break;
  }
  Redraw(hwnd);
}

void Paint(HWND hwnd) {
  PAINTSTRUCT ps;
  BeginPaint(hwnd, &ps);
  RECT rc;
  GetClientRect(hwnd, &rc);
  if (!g_rt) {
    const auto props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, g_mica ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE),
        static_cast<float>(g_dpi), static_cast<float>(g_dpi));
    g_d2d->CreateHwndRenderTarget(props,
                                  D2D1::HwndRenderTargetProperties(
                                      hwnd, D2D1::SizeU(static_cast<UINT32>(rc.right), static_cast<UINT32>(rc.bottom))),
                                  &g_rt);
  }
  if (g_rt) {
    // ClearType needs an opaque background; over Mica text is antialiased in greyscale.
    g_rt->SetTextAntialiasMode(g_mica ? D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE : D2D1_TEXT_ANTIALIAS_MODE_DEFAULT);
    g_rt->BeginDraw();
    g_ui->Draw(g_rt);
    if (g_rt->EndDraw() == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) {
      g_rt->Release();
      g_rt = nullptr;
      InvalidateRect(hwnd, nullptr, FALSE);
    }
  }
  EndPaint(hwnd, &ps);
}

void Resize(HWND hwnd) {
  RECT rc;
  GetClientRect(hwnd, &rc);
  g_ui->SetSize(Dip(rc.right), Dip(rc.bottom));
  if (g_rt) {
    g_rt->SetDpi(static_cast<float>(g_dpi), static_cast<float>(g_dpi));
    g_rt->Resize(D2D1::SizeU(static_cast<UINT32>(rc.right), static_cast<UINT32>(rc.bottom)));
  }
  Redraw(hwnd);
}

// Mica extends the frame over the whole client area, so DWM treats GDI-drawn child controls as
// transparent glass (dark text on the light backdrop disappears). Giving an edit control its own
// opaque layered surface keeps its text and cue banner visible (child layered windows need the
// Windows 8+ compatibility entry in zhuin_settings.manifest).
void MakeOpaqueChild(HWND child) {
  if (!child) return;
  SetWindowLongPtrW(child, GWL_EXSTYLE, GetWindowLongPtrW(child, GWL_EXSTYLE) | WS_EX_LAYERED);
  SetLayeredWindowAttributes(child, 0, 255, LWA_ALPHA);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == MsgSettingsPage()) {
    GoUpdatePage();
    Redraw(hwnd);
    return 0;
  }
  switch (msg) {
    case kMsgAskUpdates:
      if (AskAboutUpdates(hwnd)) GoUpdatePage();
      Redraw(hwnd);
      return 0;
    case WM_CREATE: {
      g_dpi = WindowDpi(hwnd);
      ApplyTheme(hwnd);
      ApplyBackdrop(hwnd);
      for (HWND* e : {&g_editWord, &g_editReading, &g_editSearch}) {
        *e = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 10, 10, hwnd, nullptr,
                             g_hInst, nullptr);
        MakeOpaqueChild(*e);
      }
      SendMessageW(g_editWord, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"詞，例如：班詞"));
      SendMessageW(g_editReading, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"注音（可省略），例如：ㄅㄢ ㄘˊ 或 1j0 h6"));
      SendMessageW(g_editSearch, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"搜尋說明，例如：全形、希臘字母、刪除詞、emoji"));
      SendMessageW(g_editSearch, EM_LIMITTEXT, 60, 0);
      SendMessageW(g_editWord, EM_LIMITTEXT, 16, 0);
      SendMessageW(g_editReading, EM_LIMITTEXT, 120, 0);
      UpdateEditFont();
      ReloadWordsAndStats();
      SetTimer(hwnd, kUpdateTimer, 700, nullptr);
      return 0;
    }
    case WM_CTLCOLOREDIT: {
      COLORREF bg, text;
      g_ui->EditColors(&bg, &text);
      if (!g_editBrush || bg != g_editBg) {
        if (g_editBrush) DeleteObject(g_editBrush);
        g_editBrush = CreateSolidBrush(bg);
        g_editBg = bg;
      }
      g_editText = text;
      HDC dc = reinterpret_cast<HDC>(wp);
      SetTextColor(dc, text);
      SetBkColor(dc, bg);
      return reinterpret_cast<LRESULT>(g_editBrush);
    }
    case WM_COMMAND:
      if (HIWORD(wp) == EN_CHANGE && reinterpret_cast<HWND>(lp) == g_editSearch) {
        g_ui->SetSearch(EditText(g_editSearch));  // results as you type
        Redraw(hwnd);
        return 0;
      }
      break;
    case WM_ACTIVATE:
      if (LOWORD(wp) != WA_INACTIVE) {
        static unsigned long long s_lastStamp = FileStamp(SettingsPath());
        static unsigned long long s_lastWordsStamp = FileStamp(UserWordsPath());
        const unsigned long long stamp = FileStamp(SettingsPath());
        const unsigned long long wstamp = FileStamp(UserWordsPath());
        bool dirty = false;
        if (stamp != s_lastStamp) {
          s_lastStamp = stamp;
          g_ui->Settings() = LoadSettings();
          g_ui->RefreshSettingsLayout();
          ApplyTheme(hwnd);
          ApplyBackdrop(hwnd);
          for (HWND e : {g_editWord, g_editReading, g_editSearch})
            if (e) InvalidateRect(e, nullptr, TRUE);
          dirty = true;
        }
        if (g_ui->RefreshTextScale()) {
          UpdateEditFont();
          dirty = true;
        }
        if (wstamp != s_lastWordsStamp) {
          s_lastWordsStamp = wstamp;
          ReloadWordsAndStats();
          dirty = true;
        } else {
          // Learning stats may have changed while typing in other apps.
          size_t picks = 0, sentences = 0;
          LearningStats(&picks, &sentences);
          g_ui->SetLearningStats(picks, sentences);
          dirty = true;
        }
        if (dirty) Redraw(hwnd);
      }
      break;
    case WM_SIZE:
      Resize(hwnd);
      return 0;
    case WM_DPICHANGED: {
      g_dpi = HIWORD(wp);
      UpdateEditFont();
      const RECT* r = reinterpret_cast<const RECT*>(lp);
      SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
      Resize(hwnd);
      return 0;
    }
    case WM_GETMINMAXINFO: {
      auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
      mm->ptMinTrackSize = {Px(720), Px(480)};
      return 0;
    }
    case WM_PAINT:
      Paint(hwnd);
      return 0;
    case WM_ERASEBKGND:
      return 1;
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case 0x0320:  // WM_DWMCOLORIZATIONCOLORCHANGED
      g_ui->InvalidateTheme();
      ApplyTheme(hwnd);
      ApplyBackdrop(hwnd);
      if (g_ui->RefreshTextScale()) UpdateEditFont();
      Redraw(hwnd);
      return 0;
    case WM_TIMER:
      if (wp == kAnimTimer) {
        InvalidateRect(hwnd, nullptr, FALSE);
        if (!g_ui->Animating()) KillTimer(hwnd, kAnimTimer);
        return 0;
      }
      if (wp == kUpdateTimer) {
        if (!g_choosing && !g_ui->Dragging() && UpdateChanged()) {
          RefreshUpdate();
          Redraw(hwnd);
        }
        return 0;
      }
      break;
    case WM_MOUSEMOVE:
      if (!g_tracking) {
        TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, hwnd, 0};
        g_tracking = TrackMouseEvent(&tme) != FALSE;
      }
      if (g_ui->MouseMove(Dip(static_cast<short>(LOWORD(lp))), Dip(static_cast<short>(HIWORD(lp))))) Redraw(hwnd);
      return 0;
    case WM_MOUSELEAVE:
      g_tracking = false;
      if (g_ui->MouseLeave()) Redraw(hwnd);
      return 0;
    case WM_LBUTTONDOWN:
      SetFocus(hwnd);  // leave the edit boxes
      if (g_ui->MouseDown(Dip(static_cast<short>(LOWORD(lp))), Dip(static_cast<short>(HIWORD(lp))))) {
        SetCapture(hwnd);  // a slider: keep following the mouse outside the window
        Redraw(hwnd);
      }
      return 0;
    case WM_LBUTTONUP: {
      if (GetCapture() == hwnd) ReleaseCapture();
      const auto a = g_ui->Click(Dip(static_cast<short>(LOWORD(lp))), Dip(static_cast<short>(HIWORD(lp))));
      Perform(hwnd, a);
      if (IsWindow(hwnd)) Redraw(hwnd);
      return 0;
    }
    case WM_MOUSEWHEEL:
      if (g_ui->Wheel(GET_WHEEL_DELTA_WPARAM(wp))) {
        POINT pt = {static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
        ScreenToClient(hwnd, &pt);
        g_ui->MouseMove(Dip(pt.x), Dip(pt.y));
        Redraw(hwnd);
      }
      return 0;
    case WM_KEYDOWN:
      if (wp == VK_ESCAPE) {
        DestroyWindow(hwnd);
        return 0;
      }
      Perform(hwnd, g_ui->Key(wp, GetKeyState(VK_SHIFT) < 0));
      if (IsWindow(hwnd)) Redraw(hwnd);
      return 0;
    case WM_GETDLGCODE:
      return DLGC_WANTALLKEYS;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---- Interactive Onboarding Tour Window (/welcome, /tour)

TourUI* g_tour = nullptr;
ID2D1HwndRenderTarget* g_tourRt = nullptr;
UINT g_tourDpi = 96;
bool g_tourTracking = false;
bool g_tourMica = false;
bool g_tourOpenSettings = false;
bool g_tourComposing = false;
int g_tourLastStep = 0;
HWND g_tourEdit = nullptr;
HFONT g_tourPhFont = nullptr;
HBRUSH g_tourEditBrush = nullptr;
COLORREF g_tourEditBg = 0;
COLORREF g_tourStyledBg = CLR_INVALID, g_tourStyledFg = CLR_INVALID;
UINT g_tourStyledDpi = 0;
float g_tourStyledSize = 0.0f;
RECT g_tourEditRect = {};
constexpr UINT_PTR kTourAnimTimer = 11;
constexpr UINT_PTR kTourImeTimer = 12;
constexpr UINT kTourComboMsg = WM_APP + 41;  // wParam = TourUI::Combo, posted by the keyboard hook
HWND g_tourHwnd = nullptr;
HHOOK g_tourKbHook = nullptr;
bool g_tourShiftAlone = false;

// Low-level keyboard hook (tour window only, in this process): sees the key combinations a practice
// step asks for even when Zhuin's TSF key handling eats them before they reach the RichEdit.
LRESULT CALLBACK TourKeyboardHook(int code, WPARAM wp, LPARAM lp) {
  if (code == HC_ACTION && g_tourHwnd && GetForegroundWindow() == g_tourHwnd) {
    const auto* k = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp);
    const bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
    const bool up = wp == WM_KEYUP || wp == WM_SYSKEYUP;
    const DWORD vk = k->vkCode;
    const bool isShift = vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT;
    auto held = [](int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; };
    using C = TourUI::Combo;
    C combo = C::None;
    if (isShift) {
      // First press (not auto-repeat) with no other modifier starts a lone-Shift tap.
      if (down && !held(VK_SHIFT) && !held(VK_CONTROL) && !held(VK_MENU) && !held(VK_LWIN) && !held(VK_RWIN))
        g_tourShiftAlone = true;
      if (up && g_tourShiftAlone) {
        combo = C::ShiftTap;
        g_tourShiftAlone = false;
      }
    } else if (down) {
      g_tourShiftAlone = false;
      const bool ctrl = held(VK_CONTROL), alt = held(VK_MENU), win = held(VK_LWIN) || held(VK_RWIN);
      if (vk == VK_SPACE && win) combo = C::WinSpace;
      else if (vk == 'R' && ctrl && alt) combo = C::CtrlAltR;
      else if (vk == VK_OEM_COMMA && ctrl && !alt) combo = C::CtrlComma;
      else if (vk == VK_DOWN && !ctrl && !alt) combo = C::Down;
      // Typing-related combos only count inside the practice box.
      if (combo != C::None && combo != C::WinSpace && GetFocus() != g_tourEdit) combo = C::None;
    }
    if (combo != C::None) PostMessageW(g_tourHwnd, kTourComboMsg, static_cast<WPARAM>(combo), 0);
  }
  return CallNextHookEx(g_tourKbHook, code, wp, lp);
}

float TourDip(int px) { return px * 96.0f / static_cast<float>(g_tourDpi); }
int TourPx(float dip) { return static_cast<int>(std::lround(dip * static_cast<float>(g_tourDpi) / 96.0f)); }

void TourStylePractice(bool force = false) {
  if (!g_tourEdit || !g_tour) return;
  COLORREF bg = 0, fg = 0;
  g_tour->EditColors(&bg, &fg);
  const float sz = g_tour->BodySize();
  if (!force && bg == g_tourStyledBg && fg == g_tourStyledFg && g_tourDpi == g_tourStyledDpi && sz == g_tourStyledSize)
    return;
  g_tourStyledBg = bg;
  g_tourStyledFg = fg;
  g_tourStyledDpi = g_tourDpi;
  g_tourStyledSize = sz;
  SendMessageW(g_tourEdit, EM_SETBKGNDCOLOR, 0, static_cast<LPARAM>(bg));
  CHARFORMAT2W cf = {};
  cf.cbSize = sizeof(cf);
  cf.dwMask = CFM_COLOR | CFM_FACE | CFM_SIZE;
  cf.crTextColor = fg;
  cf.yHeight = static_cast<LONG>(std::lround(sz * 15.0f));  // DIP -> twips
  wcscpy_s(cf.szFaceName, L"Microsoft JhengHei UI");
  SendMessageW(g_tourEdit, EM_SETCHARFORMAT, SCF_DEFAULT, reinterpret_cast<LPARAM>(&cf));
  SendMessageW(g_tourEdit, EM_SETCHARFORMAT, SCF_ALL, reinterpret_cast<LPARAM>(&cf));
  if (g_tourPhFont) DeleteObject(g_tourPhFont);
  g_tourPhFont = CreateFontW(-TourPx(sz * 0.94f), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft JhengHei UI");
  InvalidateRect(g_tourEdit, nullptr, TRUE);
}

void TourPlacePractice() {
  if (!g_tourEdit || !g_tour) return;
  TourUI::Rect box;
  if (!g_tour->PracticeRect(&box)) {
    if (GetFocus() == g_tourEdit) SetFocus(GetParent(g_tourEdit));
    if (IsWindowVisible(g_tourEdit)) ShowWindow(g_tourEdit, SW_HIDE);
    return;
  }
  const int padX = TourPx(8.0f), padY = TourPx(6.0f);
  const RECT r = {TourPx(box.left) + padX, TourPx(box.top) + padY, TourPx(box.right) - padX, TourPx(box.bottom) - padY - TourPx(3.0f)};
  if (!EqualRect(&r, &g_tourEditRect) || !IsWindowVisible(g_tourEdit)) {
    g_tourEditRect = r;
    SetWindowPos(g_tourEdit, nullptr, r.left, r.top, std::max(10, static_cast<int>(r.right - r.left)),
                 std::max(10, static_cast<int>(r.bottom - r.top)), SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  }
}

void TourApplyAppearance(HWND hwnd) {
  ApplyWindowTheme(hwnd, g_tour->Dark());
  const bool want = ApplyWindowBackdrop(hwnd, g_tour->Settings().mica && !g_tour->UsesPreset(), &g_tourMica, &g_tourRt);
  g_tour->SetMica(want);
  TourStylePractice();
}

void TourRedraw(HWND hwnd) {
  if (g_tour->Step() != g_tourLastStep) {
    g_tourLastStep = g_tour->Step();
    g_tourComposing = false;
    if (g_tourEdit) SetWindowTextW(g_tourEdit, L"");
  }
  TourPlacePractice();
  InvalidateRect(hwnd, nullptr, FALSE);
  if (g_tour->Animating()) SetTimer(hwnd, kTourAnimTimer, 15, nullptr);
}

void TourSave(HWND hwnd) {
  if (!SaveSettings(g_tour->Settings())) MessageBoxW(hwnd, L"無法寫入設定檔。", L"Zhuin", MB_ICONERROR);
  ShareWithSandboxedApps(g_tour->Settings().appWords);
  TourApplyAppearance(hwnd);
}

void TourShowChoice(HWND hwnd) {
  const auto options = g_tour->ChoiceOptions();
  if (options.empty()) return;
  HMENU menu = CreatePopupMenu();
  const int sel = g_tour->ChoiceSelected();
  for (size_t i = 0; i < options.size(); ++i)
    AppendMenuW(menu, MF_STRING | (static_cast<int>(i) == sel ? MF_CHECKED : 0), i + 1, options[i].c_str());
  const TourUI::Rect r = g_tour->ChoiceRect();
  POINT pt = {TourPx(r.left), TourPx(r.bottom) + 2};
  ClientToScreen(hwnd, &pt);
  const int cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y, hwnd, nullptr);
  DestroyMenu(menu);
  if (cmd > 0) {
    g_tour->SetChoice(cmd - 1);
    TourSave(hwnd);
  }
  TourRedraw(hwnd);
}

void TourPerform(HWND hwnd, TourUI::Action a) {
  using A = TourUI::Action;
  switch (a) {
    case A::None:
      break;
    case A::Changed:
      TourSave(hwnd);
      break;
    case A::Choose:
      TourShowChoice(hwnd);
      break;
    case A::PickColor: {
      static COLORREF custom[16] = {};
      CHOOSECOLORW cc = {};
      cc.lStructSize = sizeof(cc);
      cc.hwndOwner = hwnd;
      cc.rgbResult = g_tour->PickColorCurrent();
      cc.lpCustColors = custom;
      cc.Flags = CC_FULLOPEN | CC_RGBINIT | CC_ANYCOLOR;
      if (ChooseColorW(&cc)) g_tour->SetPickedColor(cc.rgbResult);
      TourSave(hwnd);
      break;
    }
    case A::MakeDefault:
      if (MakeDefault()) {
        g_tour->SetDefaultDone(true);
      } else {
        MessageBoxW(hwnd, L"無法設為預設輸入法。請到「設定 > 時間與語言 > 輸入 > 進階鍵盤設定 > 覆寫預設輸入法」選擇 Zhuin。", L"Zhuin",
                    MB_ICONWARNING);
      }
      break;
    case A::SwitchToZhuin:
      if (g_tourEdit && IsWindowVisible(g_tourEdit)) SetFocus(g_tourEdit);
      ActivateZhuinProfile();
      g_tour->SetImeActive(IsZhuinActive());
      break;
    case A::ResetPractice:
      if (g_tourEdit) {
        const std::wstring sample = g_tour->PracticeResetText();
        SetWindowTextW(g_tourEdit, sample.c_str());
        TourStylePractice(true);
        const int len = static_cast<int>(sample.size());
        SendMessageW(g_tourEdit, EM_SETSEL, len, len);
        SetFocus(g_tourEdit);
      }
      break;
    case A::ClearPractice:
      if (g_tourEdit) {
        SetWindowTextW(g_tourEdit, L"");
        TourStylePractice(true);
        SetFocus(g_tourEdit);
      }
      break;
    case A::FocusPractice:
      if (g_tourEdit && IsWindowVisible(g_tourEdit)) SetFocus(g_tourEdit);
      break;
    case A::Skip:
    case A::Finish:
      g_tourOpenSettings = false;
      DestroyWindow(hwnd);
      return;
    case A::OpenSettings:
      g_tourOpenSettings = true;
      DestroyWindow(hwnd);
      return;
  }
  TourRedraw(hwnd);
}

LRESULT CALLBACK TourPracticeSubclass(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
  switch (msg) {
    case WM_IME_STARTCOMPOSITION:
      g_tourComposing = true;
      InvalidateRect(h, nullptr, FALSE);
      break;
    case WM_IME_ENDCOMPOSITION:
      g_tourComposing = false;
      InvalidateRect(h, nullptr, FALSE);
      break;
    case WM_SETFOCUS:
      if (g_tour) {
        g_tour->SetPracticeFocused(true);
        g_tour->SetImeActive(IsZhuinActive());
        InvalidateRect(h, nullptr, TRUE);  // erase placeholder cleanly before any typing/TSF composition
        InvalidateRect(GetParent(h), nullptr, FALSE);
      }
      break;
    case WM_KILLFOCUS:
      if (g_tour) {
        g_tour->SetPracticeFocused(false);
        InvalidateRect(h, nullptr, TRUE);
        InvalidateRect(GetParent(h), nullptr, FALSE);
      }
      break;
    case WM_PAINT: {
      LRESULT r = DefSubclassProc(h, msg, wp, lp);
      // Only draw placeholder when unfocused AND empty, so RichEdit partial repaints while typing
      // can never leave placeholder pixels overlapping typed text or TSF compositions.
      if (g_tour && !g_tourComposing && GetFocus() != h && GetWindowTextLengthW(h) == 0) {
        const std::wstring ph = g_tour->PracticePlaceholder();
        if (!ph.empty()) {
          HDC dc = GetDC(h);
          if (dc) {
            RECT rc;
            GetClientRect(h, &rc);
            rc.left += 2;
            rc.top += 2;
            HGDIOBJ oldFont = g_tourPhFont ? SelectObject(dc, g_tourPhFont) : nullptr;
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, g_tour->Dark() ? RGB(142, 146, 156) : RGB(130, 136, 148));
            DrawTextW(dc, ph.c_str(), static_cast<int>(ph.size()), &rc, DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);
            if (oldFont) SelectObject(dc, oldFont);
            ReleaseDC(h, dc);
          }
        }
      }
      return r;
    }
    case WM_MOUSEWHEEL:
      if (SendMessageW(h, EM_GETLINECOUNT, 0, 0) <= 2) {
        SendMessageW(GetParent(h), msg, wp, lp);
        return 0;
      }
      break;
    case WM_NCDESTROY:
      RemoveWindowSubclass(h, TourPracticeSubclass, 1);
      break;
  }
  return DefSubclassProc(h, msg, wp, lp);
}

void TourPaint(HWND hwnd) {
  PAINTSTRUCT ps;
  BeginPaint(hwnd, &ps);
  RECT rc;
  GetClientRect(hwnd, &rc);
  if (!g_tourRt) {
    const auto props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, g_tourMica ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE),
        static_cast<float>(g_tourDpi), static_cast<float>(g_tourDpi));
    g_d2d->CreateHwndRenderTarget(
        props, D2D1::HwndRenderTargetProperties(hwnd, D2D1::SizeU(static_cast<UINT32>(rc.right), static_cast<UINT32>(rc.bottom))),
        &g_tourRt);
  }
  if (g_tourRt) {
    g_tourRt->SetTextAntialiasMode(g_tourMica ? D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE : D2D1_TEXT_ANTIALIAS_MODE_DEFAULT);
    g_tourRt->BeginDraw();
    g_tour->Draw(g_tourRt);
    if (g_tourRt->EndDraw() == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) {
      g_tourRt->Release();
      g_tourRt = nullptr;
      InvalidateRect(hwnd, nullptr, FALSE);
    }
  }
  EndPaint(hwnd, &ps);
}

void TourResize(HWND hwnd) {
  RECT rc;
  GetClientRect(hwnd, &rc);
  g_tour->SetSize(TourDip(rc.right), TourDip(rc.bottom));
  if (g_tourRt) {
    if (g_tourMica) {
      // Recreate premultiplied render target on Mica resize so DWM never retains stale strips.
      g_tourRt->Release();
      g_tourRt = nullptr;
    } else {
      g_tourRt->SetDpi(static_cast<float>(g_tourDpi), static_cast<float>(g_tourDpi));
      g_tourRt->Resize(D2D1::SizeU(static_cast<UINT32>(rc.right), static_cast<UINT32>(rc.bottom)));
    }
  }
  TourRedraw(hwnd);
}

LRESULT CALLBACK TourWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_CREATE: {
      g_tourDpi = WindowDpi(hwnd);
      const bool hasRich = LoadLibraryExW(L"msftedit.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) != nullptr;
      const wchar_t* cls = hasRich ? MSFTEDIT_CLASS : L"EDIT";
      g_tourEdit = CreateWindowExW(0, cls, L"", WS_CHILD | WS_TABSTOP | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN,
                                   0, 0, 10, 10, hwnd, nullptr, g_hInst, nullptr);
      if (g_tourEdit) {
        if (hasRich) {
          // Enable native TSF (SES_USECTF) so RichEdit exposes its full text store to Zhuin
          // (enables Ctrl+Alt+R reconversion, 64-char preceding context, and English auto-pairing).
          constexpr WPARAM kSesUseCtf = 0x00010000;  // SES_USECTF
          SendMessageW(g_tourEdit, EM_SETEDITSTYLE, kSesUseCtf, static_cast<LPARAM>(kSesUseCtf));
        }
        MakeOpaqueChild(g_tourEdit);  // keep typed text visible over the Mica backdrop
        SendMessageW(g_tourEdit, EM_SETEVENTMASK, 0, ENM_CHANGE);
        SendMessageW(g_tourEdit, EM_LIMITTEXT, 240, 0);
        MarkWindowPrivate(g_tourEdit);
        SetWindowSubclass(g_tourEdit, TourPracticeSubclass, 1, 0);
      }
      TourApplyAppearance(hwnd);
      g_tour->SetImeActive(IsZhuinActive());
      SetTimer(hwnd, kTourImeTimer, 350, nullptr);
      g_tourHwnd = hwnd;
      g_tourKbHook = SetWindowsHookExW(WH_KEYBOARD_LL, TourKeyboardHook, g_hInst, 0);
      return 0;
    }
    case kTourComboMsg: {
      if (g_tour->OnCombo(static_cast<TourUI::Combo>(wp))) TourRedraw(hwnd);
      return 0;
    }
    case WM_CTLCOLOREDIT: {
      COLORREF bg, fg;
      g_tour->EditColors(&bg, &fg);
      if (!g_tourEditBrush || bg != g_tourEditBg) {
        if (g_tourEditBrush) DeleteObject(g_tourEditBrush);
        g_tourEditBrush = CreateSolidBrush(bg);
        g_tourEditBg = bg;
      }
      HDC dc = reinterpret_cast<HDC>(wp);
      SetTextColor(dc, fg);
      SetBkColor(dc, bg);
      return reinterpret_cast<LRESULT>(g_tourEditBrush);
    }
    case WM_COMMAND:
      if (HIWORD(wp) == EN_CHANGE && reinterpret_cast<HWND>(lp) == g_tourEdit) {
        const int len = GetWindowTextLengthW(g_tourEdit);
        std::wstring text(static_cast<size_t>(std::max(0, len)) + 1, L'\0');
        if (len > 0) GetWindowTextW(g_tourEdit, text.data(), len + 1);
        text.resize(static_cast<size_t>(std::max(0, len)));
        g_tour->OnPracticeTextChanged(text);
        TourRedraw(hwnd);
        return 0;
      }
      break;
    case WM_INPUTLANGCHANGE:
      g_tour->SetImeActive(IsZhuinActive());
      TourRedraw(hwnd);
      return 0;
    case WM_ACTIVATE:
      if (LOWORD(wp) != WA_INACTIVE) {
        static unsigned long long s_tourStamp = FileStamp(SettingsPath());
        const unsigned long long stamp = FileStamp(SettingsPath());
        if (stamp != s_tourStamp) {
          s_tourStamp = stamp;
          g_tour->ReloadSettings();
          TourApplyAppearance(hwnd);
        }
        g_tour->SetImeActive(IsZhuinActive());
        if (g_tour->RefreshTextScale()) TourStylePractice();
        TourRedraw(hwnd);
      }
      break;
    case WM_SIZE:
      TourResize(hwnd);
      return 0;
    case WM_DPICHANGED: {
      g_tourDpi = HIWORD(wp);
      TourStylePractice();
      const RECT* r = reinterpret_cast<const RECT*>(lp);
      SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
      TourResize(hwnd);
      return 0;
    }
    case WM_GETMINMAXINFO: {
      auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
      mm->ptMinTrackSize = {TourPx(840), TourPx(560)};
      return 0;
    }
    case WM_PAINT:
      TourPaint(hwnd);
      return 0;
    case WM_ERASEBKGND:
      return 1;
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case 0x0320:  // WM_DWMCOLORIZATIONCOLORCHANGED
      g_tour->InvalidateTheme();
      TourApplyAppearance(hwnd);
      if (g_tour->RefreshTextScale()) TourStylePractice();
      TourRedraw(hwnd);
      return 0;
    case WM_TIMER:
      if (wp == kTourAnimTimer) {
        InvalidateRect(hwnd, nullptr, FALSE);
        if (!g_tour->Animating()) KillTimer(hwnd, kTourAnimTimer);
        return 0;
      }
      if (wp == kTourImeTimer) {
        if (g_tour->Step() == 0 && GetForegroundWindow() == hwnd && !IsIconic(hwnd)) {
          if (g_tour->SetImeActive(IsZhuinActive())) TourRedraw(hwnd);
        }
        return 0;
      }
      break;
    case WM_MOUSEMOVE:
      if (!g_tourTracking) {
        TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, hwnd, 0};
        g_tourTracking = TrackMouseEvent(&tme) != FALSE;
      }
      if (g_tour->MouseMove(TourDip(static_cast<short>(LOWORD(lp))), TourDip(static_cast<short>(HIWORD(lp)))))
        TourRedraw(hwnd);
      return 0;
    case WM_MOUSELEAVE:
      g_tourTracking = false;
      if (g_tour->MouseLeave()) TourRedraw(hwnd);
      return 0;
    case WM_LBUTTONDOWN:
      SetFocus(hwnd);
      if (g_tour->MouseDown(TourDip(static_cast<short>(LOWORD(lp))), TourDip(static_cast<short>(HIWORD(lp))))) {
        SetCapture(hwnd);
        TourRedraw(hwnd);
      }
      return 0;
    case WM_LBUTTONUP: {
      if (GetCapture() == hwnd) ReleaseCapture();
      const auto a = g_tour->Click(TourDip(static_cast<short>(LOWORD(lp))), TourDip(static_cast<short>(HIWORD(lp))));
      TourPerform(hwnd, a);
      if (IsWindow(hwnd)) TourRedraw(hwnd);
      return 0;
    }
    case WM_MOUSEWHEEL:
      if (g_tour->Wheel(GET_WHEEL_DELTA_WPARAM(wp))) {
        POINT pt = {static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
        ScreenToClient(hwnd, &pt);
        g_tour->MouseMove(TourDip(pt.x), TourDip(pt.y));
        TourRedraw(hwnd);
      }
      return 0;
    case WM_KEYDOWN:
      if (wp == VK_ESCAPE) {
        DestroyWindow(hwnd);
        return 0;
      }
      TourPerform(hwnd, g_tour->Key(wp, GetKeyState(VK_SHIFT) < 0));
      if (IsWindow(hwnd)) TourRedraw(hwnd);
      return 0;
    case WM_SYSKEYDOWN:
      if (wp == VK_LEFT || wp == VK_RIGHT) {
        TourPerform(hwnd, g_tour->Key(wp, GetKeyState(VK_SHIFT) < 0));
        if (IsWindow(hwnd)) TourRedraw(hwnd);
        return 0;
      }
      break;
    case WM_DESTROY:
      if (g_tourKbHook) UnhookWindowsHookEx(g_tourKbHook);
      g_tourKbHook = nullptr;
      g_tourHwnd = nullptr;
      KillTimer(hwnd, kTourAnimTimer);
      KillTimer(hwnd, kTourImeTimer);
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

bool RunTourWindow(HINSTANCE inst, int show, bool* openSettingsAfter) {
  *openSettingsAfter = false;
  TourUI tour;
  if (!tour.Init()) return false;
  tour.SetVersion(InstalledVersion());
  g_tour = &tour;
  g_tourOpenSettings = false;
  g_tourLastStep = 0;
  g_tourEditRect = {};
  g_tourStyledBg = g_tourStyledFg = CLR_INVALID;
  g_tourStyledDpi = 0;
  g_tourStyledSize = 0.0f;

  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.style = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc = TourWndProc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
  wc.lpszClassName = L"ZhuinTour";
  RegisterClassExW(&wc);

  HDC dc = GetDC(nullptr);
  const int sys = GetDeviceCaps(dc, LOGPIXELSX);
  ReleaseDC(nullptr, dc);
  RECT r = {0, 0, MulDiv(1020, sys, 96), MulDiv(700, sys, 96)};
  const DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
  AdjustWindowRect(&r, style, FALSE);
  const int w = r.right - r.left, h = r.bottom - r.top;
  RECT wa = {};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
  const int x = wa.left + std::max(0, static_cast<int>((wa.right - wa.left - w) / 2));
  const int y = wa.top + std::max(0, static_cast<int>((wa.bottom - wa.top - h) / 2));

  // Activate TSF on this UI thread and pump through ITfMessagePump + ITfKeystrokeMgr so normal
  // Chinese typing, lone Shift, and preserved keys (Ctrl+Alt+R) all work natively in RichEdit.
  ITfThreadMgr* tfMgr = nullptr;
  ITfMessagePump* tfPump = nullptr;
  ITfKeystrokeMgr* tfKeys = nullptr;
  TfClientId tfClient = TF_CLIENTID_NULL;
  if (HMODULE ctf = LoadLibraryExW(L"msctf.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
    using CreateFn = HRESULT(WINAPI*)(ITfThreadMgr**);
    auto createMgr = reinterpret_cast<CreateFn>(reinterpret_cast<void*>(GetProcAddress(ctf, "TF_CreateThreadMgr")));
    if (createMgr && SUCCEEDED(createMgr(&tfMgr)) && tfMgr) {
      if (SUCCEEDED(tfMgr->Activate(&tfClient))) {
        tfMgr->QueryInterface(kIidTfMessagePump, reinterpret_cast<void**>(&tfPump));
        tfMgr->QueryInterface(kIidTfKeystrokeMgr, reinterpret_cast<void**>(&tfKeys));
      } else {
        tfMgr->Release();
        tfMgr = nullptr;
      }
    }
  }

  HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"歡迎使用 Zhuin 注音輸入法 — 互動上手導覽", style, x, y, w, h,
                              nullptr, nullptr, inst, nullptr);
  if (!hwnd) {
    if (tfKeys) tfKeys->Release();
    if (tfPump) tfPump->Release();
    if (tfMgr) {
      tfMgr->Deactivate();
      tfMgr->Release();
    }
    g_tour = nullptr;
    return false;
  }
  ShowWindow(hwnd, show);
  UpdateWindow(hwnd);

  MSG msg;
  for (;;) {
    BOOL got = FALSE;
    if (tfPump) {
      if (FAILED(tfPump->GetMessageW(&msg, nullptr, 0, 0, &got)) || !got) break;
    } else {
      if (GetMessageW(&msg, nullptr, 0, 0) <= 0) break;
    }
    if (tfKeys && msg.hwnd == g_tourEdit) {
      BOOL eaten = FALSE;
      if (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN) {
        if (SUCCEEDED(tfKeys->TestKeyDown(msg.wParam, msg.lParam, &eaten)) && eaten) {
          if (SUCCEEDED(tfKeys->KeyDown(msg.wParam, msg.lParam, &eaten)) && eaten) continue;
        }
      } else if (msg.message == WM_KEYUP || msg.message == WM_SYSKEYUP) {
        if (SUCCEEDED(tfKeys->TestKeyUp(msg.wParam, msg.lParam, &eaten)) && eaten) {
          if (SUCCEEDED(tfKeys->KeyUp(msg.wParam, msg.lParam, &eaten)) && eaten) continue;
        }
      }
    }
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  if (tfKeys) tfKeys->Release();
  if (tfPump) tfPump->Release();
  if (tfMgr) {
    tfMgr->Deactivate();
    tfMgr->Release();
  }
  if (g_tourRt) {
    g_tourRt->Release();
    g_tourRt = nullptr;
  }
  if (g_tourPhFont) {
    DeleteObject(g_tourPhFont);
    g_tourPhFont = nullptr;
  }
  if (g_tourEditBrush) {
    DeleteObject(g_tourEditBrush);
    g_tourEditBrush = nullptr;
  }
  g_tourEdit = nullptr;
  g_tour = nullptr;
  *openSettingsAfter = g_tourOpenSettings;
  return true;
}

struct OleGuard {
  HRESULT hr = E_FAIL;
  OleGuard() { hr = OleInitialize(nullptr); }
  ~OleGuard() {
    ReleaseProfileMgr();
    if (SUCCEEDED(hr)) OleUninitialize();
  }
};

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  auto hasFlag = [&](const wchar_t* flag) {
    for (int i = 1; argv && i < argc; ++i)
      if (_wcsicmp(argv[i], flag) == 0) return true;
    return false;
  };
  auto flagIndex = [&](const wchar_t* flag) {
    for (int i = 1; argv && i < argc; ++i)
      if (_wcsicmp(argv[i], flag) == 0) return i;
    return -1;
  };
  struct ArgvGuard {
    LPWSTR* p;
    ~ArgvGuard() {
      if (p) LocalFree(p);
    }
  } argvGuard{argv};

  // Used by the installer (no window): /enable adds Zhuin to the keyboard list, /disable removes
  // it, /default also makes it the default input method.
  if (const int idx = flagIndex(L"/retire"); idx > 0) {
    return (argv && idx + 2 < argc) ? RetireOldVersions(argv[idx + 1], argv[idx + 2]) : 1;
  }
  // Installer, last page (as the user): /after-install "<Program Files\Zhuin>\." "<new version folder>\." [/welcome]
  const bool welcome = hasFlag(L"/welcome");
  const bool tour = hasFlag(L"/tour");
  const bool xray = hasFlag(L"/xray");
  if (const int idx = flagIndex(L"/after-install"); idx > 0) {
    // CI: /after-install <root> <new> /dry-run <file> writes what it would do, asks nothing.
    std::wstring dryRun;
    if (const int dr = flagIndex(L"/dry-run"); dr > 0 && dr + 1 < argc) dryRun = argv[dr + 1];
    if (argv && idx + 2 < argc) RestartProgramsUsingOldVersion(argv[idx + 1], argv[idx + 2], dryRun);
    if (!welcome) return 0;  // else: open the interactive onboarding tour (first install)
  }
  if (hasFlag(L"/enable")) return AddToKeyboards() ? 0 : 1;
  if (hasFlag(L"/disable")) return RemoveFromKeyboards() ? 0 : 1;
  if (hasFlag(L"/default")) return MakeDefault() ? 0 : 1;
  if (hasFlag(L"/uninstall")) {  // the Start menu's "Uninstall Zhuin"
    Uninstall(nullptr);
    return 0;
  }
  const bool updatePage = hasFlag(L"/page");  // /page update, from a notification
  if (updatePage) {
    if (HWND existing = FindWindowW(L"ZhuinSettings", nullptr)) {
      if (IsIconic(existing)) ShowWindow(existing, SW_RESTORE);
      SetForegroundWindow(existing);
      PostMessageW(existing, MsgSettingsPage(), 0, 0);
      return 0;
    }
  }
  g_hInst = inst;
  OleGuard ole;  // file dialogs, RichEdit native TSF & TSF profile APIs

  // Per-monitor DPI (sharp text on every monitor); older systems: system DPI.
  using SetCtx = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
  auto setCtx = reinterpret_cast<SetCtx>(
      reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext")));
  if (!setCtx || !setCtx(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) SetProcessDPIAware();

  using D2DCreate = HRESULT(WINAPI*)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS*, void**);
  auto d2create = reinterpret_cast<D2DCreate>(
      reinterpret_cast<void*>(GetProcAddress(LoadLibraryExW(L"d2d1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), "D2D1CreateFactory")));
  D2D1_FACTORY_OPTIONS opts = {D2D1_DEBUG_LEVEL_NONE};
  if (!d2create || FAILED(d2create(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), &opts, reinterpret_cast<void**>(&g_d2d)))) {
    MessageBoxW(nullptr, L"無法顯示設定畫面（Direct2D 無法使用）。\n將以記事本開啟設定檔 settings.ini。", L"Zhuin", MB_ICONWARNING);
    SaveSettings(LoadSettings());
    ShellExecuteW(nullptr, L"open", SystemExePath(L"notepad.exe").c_str(), (L"\"" + SettingsPath() + L"\"").c_str(), nullptr,
                  SW_SHOWNORMAL);
    return 1;
  }

  if (xray) {
    g_d2d->Release();
    return RunXRayWindow(inst, show);
  }
  bool openUpdates = updatePage;
  // First install (/welcome) or re-launched tour (/tour): show the interactive onboarding wizard.
  if (welcome || tour) {
    bool openSettings = false;
    if (RunTourWindow(inst, show, &openSettings) && !openSettings) {
      if (!AskAboutUpdates(nullptr)) {
        g_d2d->Release();
        return 0;
      }
      openUpdates = openSettings = true;  // "其他選項": the settings window, on that page
    }
    if (openSettings) {
      if (HWND existing = FindWindowW(L"ZhuinSettings", nullptr)) {
        if (IsIconic(existing)) ShowWindow(existing, SW_RESTORE);
        SetForegroundWindow(existing);
        g_d2d->Release();
        return 0;
      }
    }
  }

  SettingsUI ui;
  if (!ui.Init()) {
    g_d2d->Release();
    MessageBoxW(nullptr, L"無法顯示設定畫面（DirectWrite 無法使用）。\n將以記事本開啟設定檔 settings.ini。", L"Zhuin", MB_ICONWARNING);
    SaveSettings(LoadSettings());
    ShellExecuteW(nullptr, L"open", SystemExePath(L"notepad.exe").c_str(), (L"\"" + SettingsPath() + L"\"").c_str(), nullptr,
                  SW_SHOWNORMAL);
    return 1;
  }
  ui.SetAboutInfo(InstalledVersion(), ModelInfo(), UserDataDir());
  g_ui = &ui;
  g_savedUpdate = ui.Update() = LoadUpdatePrefs();
  RefreshUpdate();
  if (openUpdates) GoUpdatePage();

  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = WndProc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
  wc.lpszClassName = L"ZhuinSettings";  // the IME looks for this class to bring the window forward
  RegisterClassExW(&wc);

  // 960 x 680 DIPs on the primary monitor's scale; WM_DPICHANGED adjusts it elsewhere.
  HDC dc = GetDC(nullptr);
  const int sys = GetDeviceCaps(dc, LOGPIXELSX);
  ReleaseDC(nullptr, dc);
  RECT r = {0, 0, MulDiv(960, sys, 96), MulDiv(680, sys, 96)};
  const DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
  AdjustWindowRect(&r, style, FALSE);
  HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Zhuin 注音輸入法 設定", style, CW_USEDEFAULT, CW_USEDEFAULT,
                              r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
  if (!hwnd) {
    g_d2d->Release();
    return 1;
  }
  ShowWindow(hwnd, show);
  UpdateWindow(hwnd);
  PostMessageW(hwnd, kMsgAskUpdates, 0, 0);

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    // F1 anywhere: the help page, ready to search.
    if (msg.message == WM_KEYDOWN && msg.wParam == VK_F1) {
      g_ui->SetPage(g_ui->HelpPage());
      Redraw(hwnd);
      SetFocus(g_editSearch);
      continue;
    }
    // In the search box: Esc clears it (then leaves it); Enter does nothing.
    if (msg.message == WM_KEYDOWN && msg.hwnd == g_editSearch) {
      if (msg.wParam == VK_ESCAPE) {
        if (GetWindowTextLengthW(g_editSearch) > 0) SetWindowTextW(g_editSearch, L"");
        else SetFocus(hwnd);
        continue;
      }
      if (msg.wParam == VK_RETURN || msg.wParam == VK_TAB) {
        if (msg.wParam == VK_TAB) SetFocus(hwnd);
        continue;
      }
    }
    // In the edit boxes: Enter adds the word, Tab moves on, Esc goes back to the window.
    if (msg.message == WM_KEYDOWN && (msg.hwnd == g_editWord || msg.hwnd == g_editReading)) {
      if (msg.wParam == VK_RETURN) {
        Perform(hwnd, SettingsUI::Action::AddWord);
        continue;
      }
      if (msg.wParam == VK_TAB) {
        SetFocus(msg.hwnd == g_editWord && GetKeyState(VK_SHIFT) >= 0 ? g_editReading : msg.hwnd == g_editReading && GetKeyState(VK_SHIFT) < 0 ? g_editWord : hwnd);
        continue;
      }
      if (msg.wParam == VK_ESCAPE) {
        SetFocus(hwnd);
        continue;
      }
    }
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  if (g_rt) g_rt->Release();
  g_d2d->Release();
  if (g_editFont) DeleteObject(g_editFont);
  if (g_editBrush) DeleteObject(g_editBrush);
  return static_cast<int>(msg.wParam);
}
