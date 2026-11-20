// zhuin_settings.exe: the settings program, drawn with Direct2D in the style of Windows 11
// Settings (see settings_ui.*). Every change is written to %APPDATA%\Zhuin\settings.ini at once;
// the IME picks it up with the next key. Command-line switches for the installer: /enable,
// /disable, /default (keyboard list and default input method), without a window.
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <msi.h>
#include <shobjidl.h>
#include <winhttp.h>
#include <d2d1.h>

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <memory>
#include <string>
#include <vector>

#include "settings.h"
#include "settings_ui.h"

HINSTANCE g_hInst = nullptr;  // used by the candidate window code (preview)

#ifdef _MSC_VER  // themed message boxes
#pragma comment(linker, \
    "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' " \
    "processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#endif

namespace {

const wchar_t kReleases[] = L"https://github.com/iansu0826-collab/Zhuin/releases/latest";

// The TSF profile as Windows' keyboard-list functions name it: language:{CLSID}{profile}.
const wchar_t kProfile[] = L"0404:{6365A6CA-0250-43D3-9E36-62347A588B14}{E142AC08-0AB5-47D3-A1E5-B3628A7EA897}";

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
  if (reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd, L"open", L"msiexec.exe", args.c_str(), nullptr, SW_SHOWNORMAL)) <= 32) {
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
  const std::wstring keepName = lower(keepDir.substr(keepDir.find_last_of(L'\\') + 1));
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW((installDir + L"\\*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return 0;
  do {
    const std::wstring name = fd.cFileName;
    if (name == L"." || name == L".." || lower(name) == keepName) continue;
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

// ---- Update check (GitHub's latest release)

constexpr UINT kMsgUpdate = WM_APP + 1;  // lParam: new std::wstring tag ("" = failed)

std::wstring InstalledVersionNumber() {  // "0.10.0", or "" when not installed by MSI
  wchar_t code[39] = {};
  if (MsiEnumRelatedProductsW(L"{6E0F4B52-9D1A-4C37-8A55-2B7C1D9E4F10}", 0, 0, code) != ERROR_SUCCESS) return L"";
  wchar_t ver[64] = {};
  DWORD n = 64;
  if (MsiGetProductInfoW(code, INSTALLPROPERTY_VERSIONSTRING, ver, &n) != ERROR_SUCCESS) return L"";
  return ver;
}

std::vector<int> VersionParts(const std::wstring& v) {
  std::vector<int> out;
  int cur = -1;
  for (wchar_t c : v + L".") {
    if (c >= L'0' && c <= L'9') {
      cur = (cur < 0 ? 0 : cur) * 10 + (c - L'0');
    } else if (cur >= 0) {
      out.push_back(cur);
      cur = -1;
    }
  }
  return out;
}

bool IsNewer(const std::wstring& tag, const std::wstring& installed) {
  std::vector<int> a = VersionParts(tag), b = VersionParts(installed);
  while (a.size() < b.size()) a.push_back(0);
  while (b.size() < a.size()) b.push_back(0);
  return a > b;
}

// The tag of the latest release ("v0.11.0"), or "" if GitHub cannot be reached.
std::wstring LatestReleaseTag() {
  HINTERNET session = WinHttpOpen(L"Zhuin-Settings", 4 /*WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, 8.1+*/, WINHTTP_NO_PROXY_NAME,
                                  WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session)
    session = WinHttpOpen(L"Zhuin-Settings", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session) return L"";
  WinHttpSetTimeouts(session, 8000, 8000, 8000, 10000);
  std::string body;
  DWORD status = 0;
  if (HINTERNET conn = WinHttpConnect(session, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0)) {
    if (HINTERNET req = WinHttpOpenRequest(conn, L"GET", L"/repos/iansu0826-collab/Zhuin/releases/latest", nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)) {
      const wchar_t headers[] = L"Accept: application/vnd.github+json\r\n";
      if (WinHttpSendRequest(req, headers, static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
          WinHttpReceiveResponse(req, nullptr)) {
        DWORD size = sizeof(status);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status,
                            &size, WINHTTP_NO_HEADER_INDEX);
        char buf[8192];
        DWORD got = 0;
        while (WinHttpReadData(req, buf, sizeof(buf), &got) && got > 0 && body.size() < (1u << 20)) body.append(buf, got);
      }
      WinHttpCloseHandle(req);
    }
    WinHttpCloseHandle(conn);
  }
  WinHttpCloseHandle(session);
  if (status != 200) return L"";
  // "tag_name": "v0.11.0"
  size_t k = body.find("\"tag_name\"");
  if (k == std::string::npos) return L"";
  size_t a = body.find('"', body.find(':', k) + 1);
  size_t b = a == std::string::npos ? a : body.find('"', a + 1);
  if (b == std::string::npos || b - a > 40) return L"";
  std::wstring tag;
  for (size_t i = a + 1; i < b; ++i) tag += static_cast<wchar_t>(static_cast<unsigned char>(body[i]));
  return tag;
}

DWORD WINAPI UpdateThread(LPVOID param) {
  HWND hwnd = static_cast<HWND>(param);
  auto* tag = new std::wstring(LatestReleaseTag());
  if (!PostMessageW(hwnd, kMsgUpdate, 0, reinterpret_cast<LPARAM>(tag))) delete tag;
  return 0;
}

int Today() {  // days since 1601
  FILETIME ft;
  GetSystemTimeAsFileTime(&ft);
  const unsigned long long t = (static_cast<unsigned long long>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
  return static_cast<int>(t / 864000000000ULL);
}

bool g_checking = false;

void StartUpdateCheck(HWND hwnd) {
  if (g_checking) return;
  if (HANDLE h = CreateThread(nullptr, 0, UpdateThread, hwnd, 0, nullptr)) {
    g_checking = true;
    CloseHandle(h);
  }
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
void ApplyTheme(HWND hwnd) {
  const BOOL dark = g_ui->Dark() ? TRUE : FALSE;
  using SetAttr = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
  static SetAttr setAttr = reinterpret_cast<SetAttr>(
      reinterpret_cast<void*>(GetProcAddress(LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), "DwmSetWindowAttribute")));
  if (setAttr) setAttr(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
  // uxtheme: SetPreferredAppMode (ordinal 135) and FlushMenuThemes (136) make menus dark.
  HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  using SetMode = int(WINAPI*)(int);
  using Flush = void(WINAPI*)();
  OSVERSIONINFOW os = {sizeof(os)};
  using RtlGetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
  auto getVersion = reinterpret_cast<RtlGetVersion>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")));
  if (ux && getVersion && getVersion(&os) == 0 && os.dwMajorVersion >= 10 && os.dwBuildNumber >= 18362) {
    auto setMode = reinterpret_cast<SetMode>(reinterpret_cast<void*>(GetProcAddress(ux, MAKEINTRESOURCEA(135))));
    auto flush = reinterpret_cast<Flush>(reinterpret_cast<void*>(GetProcAddress(ux, MAKEINTRESOURCEA(136))));
    if (setMode) setMode(dark ? 2 /*ForceDark*/ : 3 /*ForceLight*/);
    if (flush) flush();
  }
}

DWORD WindowsBuild() {
  OSVERSIONINFOW os = {sizeof(os), 0, 0, 0, 0, {}};
  using RtlGetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
  auto getVersion = reinterpret_cast<RtlGetVersion>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")));
  return getVersion && getVersion(&os) == 0 ? os.dwBuildNumber : 0;
}

// Mica (Windows 11 22H2+): the system backdrop shows through a transparent client area.
void ApplyBackdrop(HWND hwnd) {
  HMODULE dwm = LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  struct Margins {
    int left, right, top, bottom;
  };
  using Extend = HRESULT(WINAPI*)(HWND, const Margins*);
  using SetAttr = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
  auto extend = reinterpret_cast<Extend>(reinterpret_cast<void*>(GetProcAddress(dwm, "DwmExtendFrameIntoClientArea")));
  auto setAttr = reinterpret_cast<SetAttr>(reinterpret_cast<void*>(GetProcAddress(dwm, "DwmSetWindowAttribute")));
  bool want = g_ui->Settings().mica && WindowsBuild() >= 22621 && extend && setAttr;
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
  if (want != g_mica && g_rt) {  // the render target's alpha mode depends on it
    g_rt->Release();
    g_rt = nullptr;
  }
  g_mica = want;
  g_ui->SetMica(want);
}

void UpdateEditFont() {
  if (g_editFont) DeleteObject(g_editFont);
  g_editFont = CreateFontW(-Px(g_ui->BodySize()), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft JhengHei UI");
  for (HWND e : {g_editWord, g_editReading, g_editSearch})
    if (e) SendMessageW(e, WM_SETFONT, reinterpret_cast<WPARAM>(g_editFont), TRUE);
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

void Save(HWND hwnd) {
  if (!SaveSettings(g_ui->Settings())) MessageBoxW(hwnd, L"無法寫入設定檔。", L"Zhuin", MB_ICONERROR);
  ApplyTheme(hwnd);
  ApplyBackdrop(hwnd);
  for (HWND e : {g_editWord, g_editReading, g_editSearch})
    if (e) InvalidateRect(e, nullptr, TRUE);  // colours may have changed
}

void Redraw(HWND hwnd) {
  PlaceEdits();
  InvalidateRect(hwnd, nullptr, FALSE);
}

std::wstring EditText(HWND e) {
  wchar_t buf[256] = {};
  GetWindowTextW(e, buf, 256);
  return buf;
}

void ReloadWordsAndStats() {
  g_ui->SetWords(LoadUserWords());
  size_t picks = 0, sentences = 0;
  LearningStats(&picks, &sentences);
  g_ui->SetLearningStats(picks, sentences);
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
  const int cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y, hwnd, nullptr);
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
        g_ui->SetPage(g_ui->Page());
        Save(hwnd);
      }
      break;
    case A::EditWords:
      OpenUserWordsFile();
      break;
    case A::OpenFolder:
      OpenUserDataFolder();
      break;
    case A::OpenReleases:
      ShellExecuteW(hwnd, L"open", kReleases, nullptr, nullptr, SW_SHOWNORMAL);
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
    case A::CheckUpdate:
      g_ui->SetUpdateStatus(L"檢查中…");
      StartUpdateCheck(hwnd);
      break;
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

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_CREATE: {
      g_dpi = WindowDpi(hwnd);
      ApplyTheme(hwnd);
      ApplyBackdrop(hwnd);
      for (HWND* e : {&g_editWord, &g_editReading, &g_editSearch}) {
        *e = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 10, 10, hwnd, nullptr,
                             g_hInst, nullptr);
      }
      SendMessageW(g_editWord, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"詞，例如：班詞"));
      SendMessageW(g_editReading, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"注音（可省略），例如：ㄅㄢ ㄘˊ 或 1j0 h6"));
      SendMessageW(g_editSearch, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"搜尋說明，例如：全形、希臘字母、刪除詞、emoji"));
      SendMessageW(g_editSearch, EM_LIMITTEXT, 60, 0);
      SendMessageW(g_editWord, EM_LIMITTEXT, 16, 0);
      SendMessageW(g_editReading, EM_LIMITTEXT, 120, 0);
      UpdateEditFont();
      ReloadWordsAndStats();
      if (g_ui->Settings().checkUpdates && g_ui->Settings().lastUpdateCheck != Today()) StartUpdateCheck(hwnd);
      return 0;
    }
    case kMsgUpdate: {
      g_checking = false;
      std::unique_ptr<std::wstring> tag(reinterpret_cast<std::wstring*>(lp));
      ZhuinSettings& st = g_ui->Settings();
      const std::wstring installed = InstalledVersionNumber();
      if (tag->empty()) {
        g_ui->SetUpdateStatus(L"無法連線到 GitHub，請稍後再試");
      } else {
        st.lastUpdateCheck = Today();
        if (!installed.empty() && IsNewer(*tag, installed)) {
          st.updateAvailable = *tag;
          g_ui->SetUpdateStatus(L"有新版本 " + *tag + L"（目前 " + installed + L"）");
        } else {
          st.updateAvailable.clear();
          g_ui->SetUpdateStatus(installed.empty() ? L"最新版本是 " + *tag : L"已是最新版本（" + installed + L"）");
        }
        Save(hwnd);
      }
      Redraw(hwnd);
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
      if (LOWORD(wp) != WA_INACTIVE && g_ui->RefreshTextScale()) {  // Windows text size changed meanwhile
        UpdateEditFont();
        ReloadWordsAndStats();
        Redraw(hwnd);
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
    case WM_SETTINGCHANGE:  // light / dark or text size changed in Windows
      ApplyTheme(hwnd);
      ApplyBackdrop(hwnd);
      if (g_ui->RefreshTextScale()) UpdateEditFont();
      Redraw(hwnd);
      return 0;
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
      return 0;
    case WM_LBUTTONUP: {
      const auto a = g_ui->Click(Dip(static_cast<short>(LOWORD(lp))), Dip(static_cast<short>(HIWORD(lp))));
      Perform(hwnd, a);
      Redraw(hwnd);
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
      Redraw(hwnd);
      return 0;
    case WM_GETDLGCODE:
      return DLGC_WANTALLKEYS;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmd, int show) {
  // Used by the installer (no window): /enable adds Zhuin to the keyboard list, /disable removes
  // it, /default also makes it the default input method.
  if (cmd && wcsstr(cmd, L"/retire")) {  // installer: /retire "<Program Files\Zhuin>\." "<new version folder>\."
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int r = argv && argc >= 4 ? RetireOldVersions(argv[2], argv[3]) : 1;
    if (argv) LocalFree(argv);
    return r;
  }
  if (cmd && wcsstr(cmd, L"/enable")) {  // also run by the installer after an install or upgrade
    if (!LoadSettings().updateAvailable.empty())  // the new version is the one just installed
      WritePrivateProfileStringW(L"Zhuin", L"UpdateAvailable", L"", SettingsPath().c_str());
    return AddToKeyboards() ? 0 : 1;
  }
  if (cmd && wcsstr(cmd, L"/disable")) return RemoveFromKeyboards() ? 0 : 1;
  if (cmd && wcsstr(cmd, L"/default")) return MakeDefault() ? 0 : 1;
  if (cmd && wcsstr(cmd, L"/uninstall")) {  // the Start menu's "Uninstall Zhuin"
    Uninstall(nullptr);
    return 0;
  }
  g_hInst = inst;
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);  // file dialogs

  // Per-monitor DPI (sharp text on every monitor); older systems: system DPI.
  using SetCtx = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
  auto setCtx = reinterpret_cast<SetCtx>(
      reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext")));
  if (!setCtx || !setCtx(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) SetProcessDPIAware();

  SettingsUI ui;
  using D2DCreate = HRESULT(WINAPI*)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS*, void**);
  auto d2create = reinterpret_cast<D2DCreate>(
      reinterpret_cast<void*>(GetProcAddress(LoadLibraryExW(L"d2d1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), "D2D1CreateFactory")));
  D2D1_FACTORY_OPTIONS opts = {D2D1_DEBUG_LEVEL_NONE};
  if (!d2create || FAILED(d2create(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), &opts, reinterpret_cast<void**>(&g_d2d))) ||
      !ui.Init()) {
    MessageBoxW(nullptr, L"無法顯示設定畫面（Direct2D 無法使用）。\n將以記事本開啟設定檔 settings.ini。", L"Zhuin", MB_ICONWARNING);
    SaveSettings(LoadSettings());
    ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + SettingsPath() + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
    return 1;
  }
  ui.SetAboutInfo(InstalledVersion(), ModelInfo(), UserDataDir());
  g_ui = &ui;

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
  if (!hwnd) return 1;
  ShowWindow(hwnd, show);
  UpdateWindow(hwnd);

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
