#include "theme.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace {

HMODULE SystemLib(const wchar_t* name) { return LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32); }

template <class Fn>
Fn Proc(HMODULE m, const char* name) {
  return m ? reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(m, name))) : nullptr;
}

struct AccentPolicy {
  int state, flags;
  DWORD color;  // tint, AABBGGRR
  int animation;
};

struct CompositionData {
  int attribute;
  void* data;
  SIZE_T size;
};

bool SetWindowAccent(HWND hwnd, int state, DWORD color) {
  using Fn = BOOL(WINAPI*)(HWND, CompositionData*);
  static Fn fn = Proc<Fn>(GetModuleHandleW(L"user32.dll"), "SetWindowCompositionAttribute");
  if (!fn) return false;
  AccentPolicy a = {state, 0, color, 0};
  CompositionData d = {19 /*WCA_ACCENT_POLICY*/, &a, sizeof(a)};
  return fn(hwnd, &d) != FALSE;
}

constexpr int kAccentDisabled = 0, kAccentAcrylic = 4;  // ACCENT_DISABLED, ACCENT_ENABLE_ACRYLICBLURBEHIND
constexpr DWORD kDwmDarkMode = 20;                    // DWMWA_USE_IMMERSIVE_DARK_MODE
constexpr DWORD kDwmCornerPreference = 33;            // DWMWA_WINDOW_CORNER_PREFERENCE (Windows 11)
constexpr DWORD kDwmBorderColor = 34;                 // DWMWA_BORDER_COLOR (Windows 11)
constexpr DWORD kDwmBackdrop = 38;                    // DWMWA_SYSTEMBACKDROP_TYPE (Windows 11 22H2)
constexpr int kDwmRound = 2;                          // DWMWCP_ROUND
constexpr int kBackdropNone = 1;                      // DWMSBT_NONE

const ThemePresetColors kPresets[] = {
    {RGB(250, 250, 250), RGB(26, 26, 26), RGB(118, 118, 118), RGB(222, 222, 222), RGB(0, 103, 192), false},  // (Windows)
    {RGB(247, 241, 230), RGB(47, 38, 25), RGB(140, 124, 99), RGB(214, 200, 174), RGB(160, 86, 28), false},   // paper
    {RGB(16, 37, 54), RGB(226, 238, 248), RGB(134, 163, 188), RGB(38, 71, 100), RGB(60, 207, 198), true},     // deep sea
    {RGB(255, 255, 255), RGB(20, 20, 20), RGB(111, 111, 111), RGB(224, 224, 224), RGB(214, 51, 108), false},  // vivid
};

COLORREF ContrastingText(COLORREF bg) {
  const int l = (GetRValue(bg) * 299 + GetGValue(bg) * 587 + GetBValue(bg) * 114) / 1000;
  return l > 150 ? RGB(16, 16, 16) : RGB(255, 255, 255);
}

}  // namespace

COLORREF MixColor(COLORREF a, COLORREF b, float t) {
  auto m = [t](int x, int y) { return static_cast<BYTE>(x + (y - x) * t + 0.5f); };
  return RGB(m(GetRValue(a), GetRValue(b)), m(GetGValue(a), GetGValue(b)), m(GetBValue(a), GetBValue(b)));
}

DWORD ReadUserDword(const wchar_t* key, const wchar_t* name, DWORD fallback) {
  DWORD v = 0, size = sizeof(v);
  if (RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS) return v;
  return fallback;
}

DWORD WindowsBuildNumber() {
  static DWORD build = [] {
    OSVERSIONINFOW os = {sizeof(os), 0, 0, 0, 0, {}};
    using Fn = LONG(WINAPI*)(OSVERSIONINFOW*);
    auto fn = Proc<Fn>(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    return fn && fn(&os) == 0 ? os.dwBuildNumber : 0ul;
  }();
  return build;
}

bool IsHighContrastOn() {
  HIGHCONTRASTW hc = {sizeof(hc), 0, nullptr};
  return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON);
}

COLORREF GetSystemAccentColor() {
  // AccentColor is ABGR, i.e. a COLORREF in the low 24 bits. Default: Windows blue #0067C0.
  return ReadUserDword(L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", 0xFFC06700) & 0x00FFFFFF;
}

bool GetThemePreset(int palette, ThemePresetColors* out) {
  if (palette <= 0 || palette >= static_cast<int>(std::size(kPresets))) return false;
  *out = kPresets[palette];
  return true;
}

ThemePalette ResolveThemePalette(int themeMode, int palette, COLORREF customAccent, int accentShade) {
  if (IsHighContrastOn()) {
    COLORREF hl = GetSysColor(COLOR_HIGHLIGHT), text = GetSysColor(COLOR_WINDOWTEXT);
    return {GetSysColor(COLOR_WINDOW), text, text, text, hl, GetSysColor(COLOR_HIGHLIGHTTEXT), hl, hl, 0.35f, 1.0f, true,
            text, text, false};
  }
  ThemePresetColors pr = kPresets[0];
  if (palette > 0 && palette < static_cast<int>(std::size(kPresets))) {
    pr = kPresets[palette];
  } else {
    const bool dark = themeMode == 2 ||
                      (themeMode == 0 &&
                       ReadUserDword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                                     L"AppsUseLightTheme", 1) == 0);
    if (dark) pr = {RGB(43, 43, 43), RGB(242, 242, 242), RGB(160, 160, 160), RGB(68, 68, 68), 0, true};
    pr.accent = GetSystemAccentColor();
  }
  COLORREF accent = customAccent != CLR_INVALID ? customAccent : pr.accent;
  if (accentShade != 0) {
    const float k = std::min(std::abs(accentShade), 100) / 100.0f;
    accent = MixColor(accent, accentShade > 0 ? RGB(255, 255, 255) : RGB(0, 0, 0), k);
  }
  if (pr.dark) accent = MixColor(accent, RGB(255, 255, 255), palette > 0 ? 0.1f : 0.35f);
  return {pr.bg, pr.text, pr.label, pr.border, accent, pr.text, pr.text, accent,
          pr.dark ? 0.08f : 0.05f, pr.dark ? 0.26f : 0.15f, false,
          MixColor(pr.text, pr.bg, 0.55f), MixColor(pr.border, pr.bg, 0.35f), pr.dark};
}

KeyboardColors DeriveKeyboardColors(const ThemePalette& p) {
  KeyboardColors c = {};
  c.bg = p.bg;
  c.border = p.border;
  c.dark = p.dark;
  c.highContrast = p.highContrast;
  if (p.highContrast) {
    c.keyBg = p.bg;
    c.keyHoverBg = p.hover;
    c.keyPressBg = p.sel;
    c.keyBorder = p.border;
    c.funcKeyBg = p.bg;
    c.funcKeyHoverBg = p.hover;
    c.funcKeyPressBg = p.sel;
    c.activeKeyBg = p.sel;
    c.activeKeyText = p.selText;
    c.keyText = p.text;
    c.keySubText = p.text;
    c.toneText = p.sel;
    c.previewBg = p.bg;
    c.previewBorder = p.border;
    c.previewText = p.text;
    return c;
  }
  if (p.dark) {
    c.keyBg = MixColor(p.bg, RGB(255, 255, 255), 0.10f);
    c.keyHoverBg = MixColor(p.bg, RGB(255, 255, 255), 0.16f);
    c.keyPressBg = MixColor(c.keyBg, p.bar, 0.35f);
    c.keyBorder = MixColor(p.border, RGB(255, 255, 255), 0.08f);
    c.funcKeyBg = MixColor(p.bg, RGB(255, 255, 255), 0.05f);
    c.funcKeyHoverBg = MixColor(p.bg, RGB(255, 255, 255), 0.11f);
    c.funcKeyPressBg = MixColor(c.funcKeyBg, p.bar, 0.35f);
    c.previewBg = MixColor(p.bg, RGB(255, 255, 255), 0.14f);
  } else {
    c.keyBg = MixColor(p.bg, RGB(255, 255, 255), 0.72f);
    c.keyHoverBg = MixColor(c.keyBg, p.bar, 0.08f);
    c.keyPressBg = MixColor(c.keyBg, p.bar, 0.24f);
    c.keyBorder = p.border;
    c.funcKeyBg = MixColor(p.bg, p.text, 0.065f);
    c.funcKeyHoverBg = MixColor(p.bg, p.text, 0.11f);
    c.funcKeyPressBg = MixColor(c.funcKeyBg, p.bar, 0.24f);
    c.previewBg = MixColor(p.bg, RGB(255, 255, 255), 0.90f);
  }
  c.activeKeyBg = p.bar;
  c.activeKeyText = ContrastingText(p.bar);
  c.keyText = p.text;
  c.keySubText = p.muted;
  c.toneText = p.bar;
  c.previewBorder = p.border;
  c.previewText = p.text;
  return c;
}

HRESULT DwmSetAttrDynamic(HWND hwnd, DWORD attr, const void* value, DWORD size) {
  using Fn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
  static Fn fn = Proc<Fn>(SystemLib(L"dwmapi.dll"), "DwmSetWindowAttribute");
  return fn ? fn(hwnd, attr, value, size) : E_NOTIMPL;
}

HRESULT DwmExtendDynamic(HWND hwnd, int left, int right, int top, int bottom) {
  struct Margins {
    int left, right, top, bottom;
  };
  using Fn = HRESULT(WINAPI*)(HWND, const Margins*);
  static Fn fn = Proc<Fn>(SystemLib(L"dwmapi.dll"), "DwmExtendFrameIntoClientArea");
  if (!fn) return E_NOTIMPL;
  const Margins m = {left, right, top, bottom};
  return fn(hwnd, &m);
}

bool EnableRoundedCorners(HWND hwnd) {
  return SUCCEEDED(DwmSetAttrDynamic(hwnd, kDwmCornerPreference, &kDwmRound, sizeof(kDwmRound)));
}

void ApplyDwmBorder(HWND hwnd, bool dwmCorners, COLORREF border) {
  if (hwnd && dwmCorners) DwmSetAttrDynamic(hwnd, kDwmBorderColor, &border, sizeof(border));
}

void ApplyAcrylicBackdrop(HWND hwnd, bool wantAcrylic, bool dwmCorners, const ThemePalette& p, bool* outBackdropOn) {
  if (!hwnd || !dwmCorners) {
    if (outBackdropOn) *outBackdropOn = false;
    return;
  }
  const BOOL dark = p.dark ? TRUE : FALSE;
  DwmSetAttrDynamic(hwnd, kDwmDarkMode, &dark, sizeof(dark));
  DwmSetAttrDynamic(hwnd, kDwmBackdrop, &kBackdropNone, sizeof(kBackdropNone));
  bool on = false;
  if (wantAcrylic) {
    on = SUCCEEDED(DwmExtendDynamic(hwnd, -1, -1, -1, -1)) &&
         SetWindowAccent(hwnd, kAccentAcrylic, (0x01u << 24) | (p.bg & 0xFFFFFF));
  }
  if (!on) {
    SetWindowAccent(hwnd, kAccentDisabled, 0);
    DwmExtendDynamic(hwnd, 0, 0, 0, 1);  // keeps the DWM shadow
  }
  if (outBackdropOn) *outBackdropOn = on;
}

unsigned MonitorDpiAt(HWND hwnd, POINT pt) {
  using GetCtx = DPI_AWARENESS_CONTEXT(WINAPI*)(HWND);
  using GetAwareness = DPI_AWARENESS(WINAPI*)(DPI_AWARENESS_CONTEXT);
  using GetSystemDpi = UINT(WINAPI*)();
  using GetMonitorDpi = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
  static HMODULE user = GetModuleHandleW(L"user32.dll");
  static GetCtx getCtx = Proc<GetCtx>(user, "GetWindowDpiAwarenessContext");
  static GetAwareness getAwareness = Proc<GetAwareness>(user, "GetAwarenessFromDpiAwarenessContext");
  static GetSystemDpi getSystemDpi = Proc<GetSystemDpi>(user, "GetDpiForSystem");
  if (getCtx && getAwareness && hwnd) {
    DPI_AWARENESS a = getAwareness(getCtx(hwnd));
    if (a == DPI_AWARENESS_UNAWARE) return 96;
    if (a == DPI_AWARENESS_PER_MONITOR_AWARE) {
      static GetMonitorDpi getMonitorDpi = Proc<GetMonitorDpi>(SystemLib(L"shcore.dll"), "GetDpiForMonitor");
      UINT x = 96, y = 96;
      if (getMonitorDpi &&
          SUCCEEDED(getMonitorDpi(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), 0 /*MDT_EFFECTIVE_DPI*/, &x, &y)))
        return y;
    }
    if (getSystemDpi) return getSystemDpi();
  }
  HDC dc = GetDC(nullptr);
  unsigned dpi = static_cast<unsigned>(GetDeviceCaps(dc, LOGPIXELSY));
  ReleaseDC(nullptr, dc);
  return dpi ? dpi : 96;
}
