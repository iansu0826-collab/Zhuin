// zhuin_settings.exe: the settings program, drawn with Direct2D in the style of Windows 11
// Settings (see settings_ui.*). Every change is written to %APPDATA%\Zhuin\settings.ini at once;
// the IME picks it up with the next key. Command-line switches for the installer: /enable,
// /disable, /default (keyboard list and default input method), without a window.
#include <windows.h>
#include <shellapi.h>
#include <msi.h>
#include <d2d1.h>

#include <algorithm>
#include <cmath>
#include <string>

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
  std::wstring args = std::wstring(L"/x ") + code;
  if (reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd, L"open", L"msiexec.exe", args.c_str(), nullptr, SW_SHOWNORMAL)) <= 32) {
    MessageBoxW(hwnd, L"無法啟動 Windows Installer。", L"解除安裝 Zhuin", MB_ICONERROR | MB_OK);
    return;
  }
  // Close so this program's files are not in use while they are removed.
  DestroyWindow(hwnd);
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

// ---- Window

SettingsUI* g_ui = nullptr;
ID2D1Factory* g_d2d = nullptr;
ID2D1HwndRenderTarget* g_rt = nullptr;
UINT g_dpi = 96;
bool g_tracking = false;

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

void Save(HWND hwnd) {
  if (!SaveSettings(g_ui->Settings())) MessageBoxW(hwnd, L"無法寫入設定檔。", L"Zhuin", MB_ICONERROR);
  ApplyTheme(hwnd);
}

void Redraw(HWND hwnd) { InvalidateRect(hwnd, nullptr, FALSE); }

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
        g_ui->Settings() = ZhuinSettings{};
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
  }
  Redraw(hwnd);
}

void Paint(HWND hwnd) {
  PAINTSTRUCT ps;
  BeginPaint(hwnd, &ps);
  RECT rc;
  GetClientRect(hwnd, &rc);
  if (!g_rt) {
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                                                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
                                                    static_cast<float>(g_dpi), static_cast<float>(g_dpi));
    g_d2d->CreateHwndRenderTarget(props,
                                  D2D1::HwndRenderTargetProperties(
                                      hwnd, D2D1::SizeU(static_cast<UINT32>(rc.right), static_cast<UINT32>(rc.bottom))),
                                  &g_rt);
  }
  if (g_rt) {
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
    case WM_CREATE:
      g_dpi = WindowDpi(hwnd);
      ApplyTheme(hwnd);
      return 0;
    case WM_SIZE:
      Resize(hwnd);
      return 0;
    case WM_DPICHANGED: {
      g_dpi = HIWORD(wp);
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
    case WM_SETTINGCHANGE:  // light / dark switched in Windows
      ApplyTheme(hwnd);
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
  if (cmd && wcsstr(cmd, L"/enable")) return AddToKeyboards() ? 0 : 1;
  if (cmd && wcsstr(cmd, L"/disable")) return RemoveFromKeyboards() ? 0 : 1;
  if (cmd && wcsstr(cmd, L"/default")) return MakeDefault() ? 0 : 1;
  g_hInst = inst;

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
  const DWORD style = WS_OVERLAPPEDWINDOW;
  AdjustWindowRect(&r, style, FALSE);
  HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Zhuin 注音輸入法 設定", style, CW_USEDEFAULT, CW_USEDEFAULT,
                              r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
  if (!hwnd) return 1;
  ShowWindow(hwnd, show);
  UpdateWindow(hwnd);

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  if (g_rt) g_rt->Release();
  g_d2d->Release();
  return static_cast<int>(msg.wParam);
}
