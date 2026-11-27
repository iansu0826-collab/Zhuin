#include "keyboard_window.h"
#include "keyboard_ipc.h"

#include <d2d1.h>
#include <dwrite.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cwctype>

namespace {

const wchar_t kPreviewClass[] = L"ZhuinKeyPreview";
const wchar_t kAltClass[] = L"ZhuinKeyAlternates";
const wchar_t kPreviewFont[] = L"Segoe UI";

constexpr float kBaseWidthDip = 680.0f;
constexpr float kOuterPadDip = 8.0f;
constexpr float kToolbarHDip = 34.0f;
constexpr float kRowGapDip = 6.0f;
constexpr float kKeyGapDip = 5.0f;
constexpr float kKeyHDip = 48.0f;
constexpr float kKeyRadiusDip = 6.0f;
constexpr float kFabSizeDip = 44.0f;

constexpr D2D1_DRAW_TEXT_OPTIONS kColorFont = static_cast<D2D1_DRAW_TEXT_OPTIONS>(0x4);

#ifndef WM_POINTERUPDATE
#define WM_POINTERUPDATE 0x0245
#define WM_POINTERDOWN 0x0246
#define WM_POINTERUP 0x0247
#define WM_POINTERCAPTURECHANGED 0x024C
#define GET_POINTERID_WPARAM(wParam) (LOWORD(wParam))
#endif

struct LocalPointerInfo {
  DWORD pointerType;
  UINT32 pointerId;
  UINT32 frameId;
  UINT32 pointerFlags;
  HANDLE sourceDevice;
  HWND hwndTarget;
  POINT ptPixelLocation;
  POINT ptHimetricLocation;
  POINT ptPixelLocationRaw;
  POINT ptHimetricLocationRaw;
  DWORD dwTime;
  UINT32 historyCount;
  INT32 InputData;
  DWORD dwKeyStates;
  UINT64 PerformanceCount;
  int ButtonChangeType;
};

bool QueryPointerScreenPoint(UINT32 pointerId, POINT* pt) {
  using Fn = BOOL(WINAPI*)(UINT32, LocalPointerInfo*);
  static Fn fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetPointerInfo")));
  if (!fn) return false;
  LocalPointerInfo info = {};
  if (!fn(pointerId, &info)) return false;
  *pt = info.ptPixelLocation;
  return true;
}

template <class T>
void SafeRelease(T*& p) {
  if (p) {
    p->Release();
    p = nullptr;
  }
}

HMODULE SystemLib(const wchar_t* name) { return LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32); }

D2D1_COLOR_F ColorF(COLORREF c, float a = 1.0f) {
  return D2D1::ColorF(GetRValue(c) / 255.0f, GetGValue(c) / 255.0f, GetBValue(c) / 255.0f, a);
}

D2D1_RECT_F ToD2D(float l, float t, float r, float b) { return D2D1::RectF(l, t, r, b); }

bool IsExtendedVk(WORD vk) {
  switch (vk) {
    case VK_LEFT:
    case VK_RIGHT:
    case VK_UP:
    case VK_DOWN:
    case VK_HOME:
    case VK_END:
    case VK_PRIOR:
    case VK_NEXT:
    case VK_INSERT:
    case VK_DELETE:
      return true;
    default:
      return false;
  }
}

void PushKeyEvent(std::vector<INPUT>& in, WORD vk, bool up) {
  INPUT i = {};
  i.type = INPUT_KEYBOARD;
  i.ki.wVk = vk;
  i.ki.wScan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
  i.ki.dwFlags = (up ? KEYEVENTF_KEYUP : 0) | (IsExtendedVk(vk) ? KEYEVENTF_EXTENDEDKEY : 0);
  in.push_back(i);
}

std::wstring ExeDirectory() {
  std::vector<wchar_t> buf(MAX_PATH);
  for (;;) {
    DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0) return {};
    if (n < buf.size()) {
      std::wstring p(buf.data(), n);
      size_t slash = p.find_last_of(L"\\/");
      return slash == std::wstring::npos ? std::wstring() : p.substr(0, slash);
    }
    if (buf.size() >= 32768) return {};
    buf.resize(buf.size() * 2);
  }
}

void EnsureTargetSize(ID2D1Factory* d2d, HWND hwnd, ID2D1HwndRenderTarget*& rt, ID2D1SolidColorBrush*& brush,
                      bool& rtAlpha, UINT32& rtW, UINT32& rtH, unsigned& rtDpi, bool backdrop, unsigned dpi) {
  RECT rc;
  GetClientRect(hwnd, &rc);
  const UINT32 w = std::max<UINT32>(1, static_cast<UINT32>(rc.right - rc.left));
  const UINT32 h = std::max<UINT32>(1, static_cast<UINT32>(rc.bottom - rc.top));
  if (rt && rtAlpha != backdrop) {
    SafeRelease(brush);
    SafeRelease(rt);
  }
  if (!rt) {
    const auto props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, backdrop ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE),
        static_cast<float>(dpi), static_cast<float>(dpi));
    if (SUCCEEDED(d2d->CreateHwndRenderTarget(props, D2D1::HwndRenderTargetProperties(hwnd, D2D1::SizeU(w, h)), &rt))) {
      rtAlpha = backdrop;
      rtW = w;
      rtH = h;
      rtDpi = dpi;
      rt->SetTextAntialiasMode(backdrop ? D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE : D2D1_TEXT_ANTIALIAS_MODE_DEFAULT);
    }
  } else {
    if (rtDpi != dpi) {
      rt->SetDpi(static_cast<float>(dpi), static_cast<float>(dpi));
      rtDpi = dpi;
    }
    if (rtW != w || rtH != h) {
      rt->Resize(D2D1::SizeU(w, h));
      rtW = w;
      rtH = h;
    }
  }
}

}  // namespace

KeyboardWindow::~KeyboardWindow() {
  ReleaseTargets();
  ReleaseFormats();
  SafeRelease(dwrite_);
  SafeRelease(d2d_);
  for (HWND w : {previewHwnd_, altHwnd_, fabHwnd_, hwnd_, hostHwnd_}) {
    if (w && IsWindow(w)) DestroyWindow(w);
  }
}

void KeyboardWindow::ReleaseTargets() {
  SafeRelease(brush_);
  SafeRelease(rt_);
  SafeRelease(previewBrush_);
  SafeRelease(previewRt_);
  SafeRelease(altBrush_);
  SafeRelease(altRt_);
  SafeRelease(fabBrush_);
  SafeRelease(fabRt_);
  rtW_ = rtH_ = 0;
  rtDpi_ = 0;
}

void KeyboardWindow::ReleaseFormats() {
  SafeRelease(primaryFmt_);
  SafeRelease(secondaryFmt_);
  SafeRelease(funcFmt_);
  SafeRelease(toolbarFmt_);
  SafeRelease(previewFmt_);
  SafeRelease(fabFmt_);
  fmtScale_ = 0.0f;
}

bool KeyboardWindow::EnsureFactories() {
  if (d2d_ && dwrite_) return true;
  using D2DCreate = HRESULT(WINAPI*)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS*, void**);
  using DWCreate = HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
  auto d2create = reinterpret_cast<D2DCreate>(reinterpret_cast<void*>(GetProcAddress(SystemLib(L"d2d1.dll"), "D2D1CreateFactory")));
  auto dwcreate = reinterpret_cast<DWCreate>(reinterpret_cast<void*>(GetProcAddress(SystemLib(L"dwrite.dll"), "DWriteCreateFactory")));
  D2D1_FACTORY_OPTIONS opts = {D2D1_DEBUG_LEVEL_NONE};
  if (!d2create || !dwcreate ||
      FAILED(d2create(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), &opts, reinterpret_cast<void**>(&d2d_))) ||
      FAILED(dwcreate(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dwrite_)))) {
    SafeRelease(d2d_);
    SafeRelease(dwrite_);
    return false;
  }
  return true;
}

bool KeyboardWindow::EnsureFormats(float scale) {
  if (primaryFmt_ && std::abs(fmtScale_ - scale) < 0.001f) return true;
  ReleaseFormats();
  const wchar_t* font = kFontChoices[std::clamp(settings_.candFont, 0, 2)];
  auto make = [this](const wchar_t* family, float sz, DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT align,
                     IDWriteTextFormat** out) {
    if (FAILED(dwrite_->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sz,
                                         L"zh-TW", out)))
      return false;
    (*out)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    (*out)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    (*out)->SetTextAlignment(align);
    return true;
  };
  constexpr auto center = DWRITE_TEXT_ALIGNMENT_CENTER;
  constexpr auto lead = DWRITE_TEXT_ALIGNMENT_LEADING;
  if (!make(font, 18.0f * scale, DWRITE_FONT_WEIGHT_SEMI_BOLD, center, &primaryFmt_) ||
      !make(kPreviewFont, 10.5f * scale, DWRITE_FONT_WEIGHT_NORMAL, lead, &secondaryFmt_) ||
      !make(font, 13.5f * scale, DWRITE_FONT_WEIGHT_MEDIUM, center, &funcFmt_) ||
      !make(font, 12.5f * scale, DWRITE_FONT_WEIGHT_SEMI_BOLD, center, &toolbarFmt_) ||
      !make(font, 28.0f * scale, DWRITE_FONT_WEIGHT_SEMI_BOLD, center, &previewFmt_) ||
      !make(font, 15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, center, &fabFmt_)) {
    ReleaseFormats();
    return false;
  }
  fmtScale_ = scale;
  return true;
}

void KeyboardWindow::DisableTouchFeedback(HWND w) {
  if (!w) return;
  using Fn = BOOL(WINAPI*)(HWND, DWORD, DWORD, const void*);
  static Fn fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowFeedbackSetting")));
  if (!fn) return;
  BOOL off = FALSE;
  for (DWORD fb : {1 /*TOUCH_CONTACTVISUALIZATION*/, 7 /*TOUCH_TAP*/, 8 /*TOUCH_DOUBLETAP*/,
                   9 /*TOUCH_PRESSANDHOLD*/, 10 /*TOUCH_RIGHTTAP*/, 11 /*GESTURE_PRESSANDTAP*/}) {
    fn(w, fb, sizeof(off), &off);
  }
}

bool KeyboardWindow::CreateWindows() {
  const bool modernShadow = WindowsBuildNumber() >= 22000;
  auto reg = [&](const wchar_t* cls, WNDPROC proc, UINT style, HCURSOR cur) {
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = style;
    wc.lpfnWndProc = proc;
    wc.hInstance = inst_;
    wc.hCursor = cur;
    wc.lpszClassName = cls;
    return RegisterClassExW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
  };
  if (!reg(kTouchKeyboardHostClass, HostProc, 0, nullptr) ||
      !reg(kTouchKeyboardClass, KeyboardProc, modernShadow ? 0 : CS_DROPSHADOW, LoadCursorW(nullptr, IDC_ARROW)) ||
      !reg(kPreviewClass, PreviewProc, modernShadow ? 0 : CS_DROPSHADOW, LoadCursorW(nullptr, IDC_ARROW)) ||
      !reg(kAltClass, AlternatesProc, modernShadow ? 0 : CS_DROPSHADOW, LoadCursorW(nullptr, IDC_HAND)) ||
      !reg(kTouchKeyboardFabClass, FabProc, modernShadow ? 0 : CS_DROPSHADOW, LoadCursorW(nullptr, IDC_HAND))) {
    return false;
  }

  hostHwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kTouchKeyboardHostClass, L"", WS_POPUP, 0, 0, 0, 0,
                              nullptr, nullptr, inst_, this);
  if (!hostHwnd_) return false;
  SetWindowLongPtrW(hostHwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));

  const DWORD exNoAct = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
  hwnd_ = CreateWindowExW(exNoAct, kTouchKeyboardClass, L"Zhuin 觸控鍵盤", WS_POPUP, 0, 0, 100, 100, nullptr, nullptr, inst_, this);
  if (!hwnd_) return false;
  SetWindowLongPtrW(hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
  dwmCorners_ = EnableRoundedCorners(hwnd_);
  DisableTouchFeedback(hwnd_);

  previewHwnd_ = CreateWindowExW(exNoAct | WS_EX_TRANSPARENT, kPreviewClass, L"", WS_POPUP, 0, 0, 50, 50, hwnd_, nullptr, inst_, this);
  if (previewHwnd_) {
    SetWindowLongPtrW(previewHwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    dwmCornersPreview_ = EnableRoundedCorners(previewHwnd_);
  }

  altHwnd_ = CreateWindowExW(exNoAct, kAltClass, L"", WS_POPUP, 0, 0, 50, 50, hwnd_, nullptr, inst_, this);
  if (altHwnd_) {
    SetWindowLongPtrW(altHwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    dwmCornersAlt_ = EnableRoundedCorners(altHwnd_);
    DisableTouchFeedback(altHwnd_);
  }

  fabHwnd_ = CreateWindowExW(exNoAct, kTouchKeyboardFabClass, L"Zhuin", WS_POPUP, 0, 0, 44, 44, nullptr, nullptr, inst_, this);
  if (fabHwnd_) {
    SetWindowLongPtrW(fabHwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    dwmCornersFab_ = EnableRoundedCorners(fabHwnd_);
    DisableTouchFeedback(fabHwnd_);
  }
  return true;
}

bool KeyboardWindow::Init(HINSTANCE inst, bool startVisible, bool startFabOnly) {
  inst_ = inst;
  settings_ = LoadSettings();
  settingsStamp_ = FileStamp(SettingsPath());
  imeChinese_ = settings_.startChinese;
  imeFullWidth_ = imeChinese_ ? settings_.startFullWidth : settings_.startFullWidthEnglish;
  if (!EnsureFactories() || !CreateWindows()) return false;
  SetTimer(hostHwnd_, kTimerSettings, 600, nullptr);
  RebuildLayout();
  if (startVisible && !startFabOnly) {
    ShowKeyboard();
  } else if (settings_.touchKeyboardFab || startFabOnly) {
    ShowFab(true);
  }
  return true;
}

const ThemePalette& KeyboardWindow::CurrentTheme() const {
  if (themeValid_) return theme_;
  const COLORREF accent = settings_.accent == 7 ? settings_.accentCustom
                                                : kAccentChoices[std::clamp(settings_.accent, 0, 6)];
  theme_ = ResolveThemePalette(settings_.theme, settings_.palette, accent, settings_.accentShade);
  themeValid_ = true;
  return theme_;
}

KeyboardColors KeyboardWindow::CurrentColors() const { return DeriveKeyboardColors(CurrentTheme()); }

void KeyboardWindow::ApplyWindowTheme(HWND w, bool wantAcrylic, bool dwmCorners, bool* outBackdrop, bool* outValid,
                                      bool* outLastWant, bool* outLastDark, COLORREF* outLastBg) {
  if (!w || !dwmCorners) return;
  const ThemePalette& p = CurrentTheme();
  if (*outValid && *outLastWant == wantAcrylic && *outLastDark == p.dark && *outLastBg == p.bg) return;
  *outValid = true;
  *outLastWant = wantAcrylic;
  *outLastDark = p.dark;
  *outLastBg = p.bg;
  ApplyAcrylicBackdrop(w, wantAcrylic, dwmCorners, p, outBackdrop);
  ApplyDwmBorder(w, dwmCorners, p.border);
}

void KeyboardWindow::UpdateAllBackdrops() {
  const bool want = settings_.acrylic && !IsHighContrastOn();
  ApplyWindowTheme(hwnd_, want, dwmCorners_, &backdropMain_, &backdropMainValid_, &lastMainWant_, &lastMainDark_, &lastMainBg_);
  ApplyWindowTheme(previewHwnd_, want, dwmCornersPreview_, &backdropPreview_, &backdropPreviewValid_, &lastPreviewWant_,
                   &lastPreviewDark_, &lastPreviewBg_);
  ApplyWindowTheme(altHwnd_, want, dwmCornersAlt_, &backdropAlt_, &backdropAltValid_, &lastAltWant_, &lastAltDark_, &lastAltBg_);
  ApplyWindowTheme(fabHwnd_, want, dwmCornersFab_, &backdropFab_, &backdropFabValid_, &lastFabWant_, &lastFabDark_, &lastFabBg_);
}

void KeyboardWindow::ComputeDimensionsDip(float* outW, float* outH) const {
  const float scale = std::clamp(settings_.touchKeyboardScale, 70, 150) / 100.0f;
  const KeyboardLayoutSpec spec =
      BuildKeyboardLayout(imeChinese_, shiftOnce_ || shiftLocked_, symbolsLayer_, settings_.touchKeyboardExpanded);
  const float pad = kOuterPadDip * scale;
  const float toolH = kToolbarHDip * scale;
  const float rowH = kKeyHDip * scale;
  const float rowGap = kRowGapDip * scale;
  const size_t nRows = spec.rows.size();
  *outW = std::ceil(kBaseWidthDip * scale);
  *outH = std::ceil(pad + toolH + rowGap + static_cast<float>(nRows) * rowH +
                    static_cast<float>(nRows > 0 ? nRows - 1 : 0) * rowGap + pad);
}

void KeyboardWindow::RebuildLayout() {
  const float scale = std::clamp(settings_.touchKeyboardScale, 70, 150) / 100.0f;
  EnsureFormats(scale);
  ComputeDimensionsDip(&widthDip_, &heightDip_);

  const float pad = kOuterPadDip * scale;
  const float toolH = kToolbarHDip * scale;
  const float rowGap = kRowGapDip * scale;
  const float keyGap = kKeyGapDip * scale;
  const float keyH = kKeyHDip * scale;

  toolbarRect_ = {pad, pad, widthDip_ - pad, pad + toolH};
  resizeGripRect_ = {widthDip_ - 10.0f * scale, heightDip_ - 10.0f * scale, widthDip_, heightDip_};

  // Toolbar buttons laid out right-to-left on the top bar.
  toolbar_.clear();
  const float btnH = toolH - 4.0f * scale;
  const float btnY = pad + 2.0f * scale;
  const float btnGap = 4.0f * scale;
  float rx = widthDip_ - pad;
  auto pushBtn = [&](ToolbarBtn id, const std::wstring& label, float wDip, bool active) {
    const float w = wDip * scale;
    rx -= w;
    toolbar_.push_back({id, label, {rx, btnY, rx + w, btnY + btnH}, active});
    rx -= btnGap;
  };
  pushBtn(ToolbarBtn::Close, L"✕", 32.0f, false);
  pushBtn(ToolbarBtn::MinimizeFab, L"－", 32.0f, false);
  pushBtn(ToolbarBtn::Settings, L"設定", 46.0f, false);
  pushBtn(ToolbarBtn::Expand, settings_.touchKeyboardExpanded ? L"精簡" : L"完整", 46.0f, settings_.touchKeyboardExpanded);
  pushBtn(ToolbarBtn::Width, imeFullWidth_ ? L"全形" : L"半形", 46.0f, imeFullWidth_);
  pushBtn(ToolbarBtn::Mode, imeChinese_ ? L"中文" : L"英文", 46.0f, imeChinese_);

  // Key rows
  keys_.clear();
  const KeyboardLayoutSpec spec =
      BuildKeyboardLayout(imeChinese_, shiftOnce_ || shiftLocked_, symbolsLayer_, settings_.touchKeyboardExpanded);
  const float contentW = widthDip_ - 2.0f * pad;
  float y = pad + toolH + rowGap;
  for (const KeyRow& row : spec.rows) {
    const size_t cnt = row.keys.size();
    const float usableW = contentW - static_cast<float>(cnt > 0 ? cnt - 1 : 0) * keyGap;
    const float unitW = usableW / spec.totalUnits;
    float x = pad;
    for (size_t i = 0; i < cnt; ++i) {
      const KeyDef& kd = row.keys[i];
      const float w = (i + 1 == cnt) ? (widthDip_ - pad - x) : (kd.units * unitW);
      keys_.push_back({kd, {x, y, x + w, y + keyH}});
      x += w + keyGap;
    }
    y += keyH + rowGap;
  }
}

void KeyboardWindow::ClampToMonitorWorkArea(int* x, int* y, int w, int h, POINT refPt) const {
  MONITORINFO mi = {sizeof(mi), {}, {}, 0};
  if (GetMonitorInfoW(MonitorFromPoint(refPt, MONITOR_DEFAULTTONEAREST), &mi)) {
    if (*x + w > mi.rcWork.right) *x = mi.rcWork.right - w;
    if (*x < mi.rcWork.left) *x = mi.rcWork.left;
    if (*y + h > mi.rcWork.bottom) *y = mi.rcWork.bottom - h;
    if (*y < mi.rcWork.top) *y = mi.rcWork.top;
  }
}

void KeyboardWindow::PositionKeyboardInitial(int wPx, int hPx) {
  int x = settings_.keyboardX;
  int y = settings_.keyboardY;
  POINT ref = {x, y};
  if (x < 0 || y < 0) {
    POINT cursor = {};
    GetCursorPos(&cursor);
    MONITORINFO mi = {sizeof(mi), {}, {}, 0};
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST), &mi);
    x = mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - wPx) / 2;
    y = mi.rcWork.bottom - hPx - MulDiv(14, static_cast<int>(dpi_), 96);
    ref = {x + wPx / 2, y + hPx / 2};
  } else {
    ref = {x + wPx / 2, y + hPx / 2};
  }
  ClampToMonitorWorkArea(&x, &y, wPx, hPx, ref);
  SetWindowPos(hwnd_, HWND_TOPMOST, x, y, wPx, hPx, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void KeyboardWindow::PositionFabInitial() {
  if (!fabHwnd_) return;
  POINT cursor = {};
  GetCursorPos(&cursor);
  HMONITOR mon = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi = {sizeof(mi), {}, {}, 0};
  GetMonitorInfoW(mon, &mi);
  fabDpi_ = MonitorDpiAt(fabHwnd_, {mi.rcWork.left + 10, mi.rcWork.top + 10});
  const int sz = static_cast<int>(std::ceil(kFabSizeDip * fabDpi_ / 96.0f));
  const int margin = MulDiv(10, static_cast<int>(fabDpi_), 96);
  const int x = settings_.fabEdge == 0 ? (mi.rcWork.left + margin) : (mi.rcWork.right - sz - margin);
  int y = settings_.fabY >= 0 ? settings_.fabY : (mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top) * 70 / 100);
  if (y + sz > mi.rcWork.bottom - margin) y = mi.rcWork.bottom - sz - margin;
  if (y < mi.rcWork.top + margin) y = mi.rcWork.top + margin;
  SetWindowPos(fabHwnd_, HWND_TOPMOST, x, y, sz, sz, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void KeyboardWindow::ShowKeyboard() {
  if (!hwnd_) return;
  if (fabHwnd_) ShowWindow(fabHwnd_, SW_HIDE);
  themeValid_ = false;
  RebuildLayout();
  POINT ref = {settings_.keyboardX >= 0 ? settings_.keyboardX : 0, settings_.keyboardY >= 0 ? settings_.keyboardY : 0};
  if (settings_.keyboardX < 0) GetCursorPos(&ref);
  dpi_ = MonitorDpiAt(hwnd_, ref);
  const int w = static_cast<int>(std::ceil(widthDip_ * dpi_ / 96.0f));
  const int h = static_cast<int>(std::ceil(heightDip_ * dpi_ / 96.0f));
  UpdateAllBackdrops();
  if (IsWindowVisible(hwnd_)) {
    RECT rc;
    GetWindowRect(hwnd_, &rc);
    int x = rc.left, y = rc.top;
    ClampToMonitorWorkArea(&x, &y, w, h, {x + w / 2, y + h / 2});
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  } else {
    PositionKeyboardInitial(w, h);
  }
  InvalidateRect(hwnd_, nullptr, FALSE);
}

void KeyboardWindow::HideKeyboard() {
  OnCancelPointer();
  HidePreview();
  HideAlternates();
  if (hwnd_) ShowWindow(hwnd_, SW_HIDE);
  if (settings_.touchKeyboardFab) ShowFab(true);
}

void KeyboardWindow::ToggleKeyboard() {
  if (hwnd_ && IsWindowVisible(hwnd_)) HideKeyboard();
  else ShowKeyboard();
}

void KeyboardWindow::ShowFab(bool show) {
  if (!fabHwnd_) return;
  if (show && (!hwnd_ || !IsWindowVisible(hwnd_))) {
    themeValid_ = false;
    UpdateAllBackdrops();
    PositionFabInitial();
    InvalidateRect(fabHwnd_, nullptr, FALSE);
  } else {
    ShowWindow(fabHwnd_, SW_HIDE);
  }
}

void KeyboardWindow::ReloadSettings(bool force) {
  const unsigned long long st = FileStamp(SettingsPath());
  if (!force && st == settingsStamp_) return;
  settingsStamp_ = st;
  const ZhuinSettings prev = settings_;
  settings_ = LoadSettings();
  themeValid_ = false;
  backdropMainValid_ = backdropPreviewValid_ = backdropAltValid_ = backdropFabValid_ = false;
  const bool layoutChanged = prev.touchKeyboardExpanded != settings_.touchKeyboardExpanded ||
                             prev.touchKeyboardScale != settings_.touchKeyboardScale ||
                             prev.candFont != settings_.candFont;
  if (layoutChanged) RebuildLayout();
  if (hwnd_ && IsWindowVisible(hwnd_)) {
    UpdateAllBackdrops();
    if (layoutChanged || settings_.keyboardX != prev.keyboardX || settings_.keyboardY != prev.keyboardY) {
      const int w = static_cast<int>(std::ceil(widthDip_ * dpi_ / 96.0f));
      const int h = static_cast<int>(std::ceil(heightDip_ * dpi_ / 96.0f));
      if (settings_.keyboardX < 0 || settings_.keyboardY < 0) {
        PositionKeyboardInitial(w, h);
      } else {
        RECT rc;
        GetWindowRect(hwnd_, &rc);
        int x = rc.left, y = rc.top;
        ClampToMonitorWorkArea(&x, &y, w, h, {x + w / 2, y + h / 2});
        SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);
      }
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
  } else {
    ShowFab(settings_.touchKeyboardFab);
  }
}

void KeyboardWindow::HandleCommand(WPARAM cmd) {
  switch (cmd) {
    case kKbCmdShow: ShowKeyboard(); break;
    case kKbCmdHide: HideKeyboard(); break;
    case kKbCmdToggle: ToggleKeyboard(); break;
    case kKbCmdShowFab:
      settings_.touchKeyboardFab = true;
      SaveGeometryAndSettings();
      ShowFab(true);
      break;
    case kKbCmdReloadSettings: ReloadSettings(true); break;
    case kKbCmdQuit: PostQuitMessage(0); break;
  }
}

void KeyboardWindow::HandleSyncState(WPARAM flags, LPARAM pid) {
  const bool zh = (flags & kKbStateChinese) != 0;
  const bool fw = (flags & kKbStateFullWidth) != 0;
  const bool simp = (flags & kKbStateSimplified) != 0;
  const bool hasFocus = (flags & kKbStateHasFocus) != 0;
  const bool secure = (flags & kKbStateSecure) != 0;
  const DWORD senderPid = static_cast<DWORD>(pid);

  if (hasFocus) {
    lastFocusPid_ = senderPid;
    if (hostHwnd_) KillTimer(hostHwnd_, kTimerAutoHide);
  } else if (senderPid != 0 && lastFocusPid_ != 0 && senderPid != lastFocusPid_) {
    // Ignore stale kill-focus from a previous app after another app already acquired focus.
    return;
  }

  const bool modeChanged = (zh != imeChinese_ || fw != imeFullWidth_ || simp != imeSimplified_);
  imeChinese_ = zh;
  imeFullWidth_ = fw;
  imeSimplified_ = simp;
  imeHasFocus_ = hasFocus;
  imeSecure_ = secure;

  if (modeChanged) {
    RebuildLayout();
    if (hwnd_ && IsWindowVisible(hwnd_)) InvalidateRect(hwnd_, nullptr, FALSE);
    if (fabHwnd_ && IsWindowVisible(fabHwnd_)) InvalidateRect(fabHwnd_, nullptr, FALSE);
  }

  if (settings_.touchKeyboardAuto) {
    if (hasFocus && !secure) {
      if (hwnd_ && !IsWindowVisible(hwnd_)) ShowKeyboard();
    } else if (hwnd_ && IsWindowVisible(hwnd_)) {
      if (hostHwnd_) SetTimer(hostHwnd_, kTimerAutoHide, 160, nullptr);
    }
  }
}

void KeyboardWindow::PaintKeyboard() {
  PAINTSTRUCT ps;
  BeginPaint(hwnd_, &ps);
  if (EnsureFactories() && EnsureFormats(std::clamp(settings_.touchKeyboardScale, 70, 150) / 100.0f)) {
    EnsureTargetSize(d2d_, hwnd_, rt_, brush_, rtAlpha_, rtW_, rtH_, rtDpi_, backdropMain_, dpi_);
    if (rt_) {
      const KeyboardColors c = CurrentColors();
      if (!brush_ && FAILED(rt_->CreateSolidColorBrush(ColorF(c.keyText), &brush_))) {
        EndPaint(hwnd_, &ps);
        return;
      }
      const float scale = std::clamp(settings_.touchKeyboardScale, 70, 150) / 100.0f;
      rt_->BeginDraw();
      if (backdropMain_) rt_->Clear(ColorF(c.bg, std::clamp(settings_.opacity, 30, 100) / 100.0f));
      else rt_->Clear(ColorF(c.bg));

      if (!dwmCorners_ || c.highContrast) {
        brush_->SetColor(ColorF(c.border));
        rt_->DrawRectangle(ToD2D(0.5f, 0.5f, widthDip_ - 0.5f, heightDip_ - 0.5f), brush_, 1.0f);
      }

      // Top drag grip dots (left of toolbar)
      const float gripY = (toolbarRect_.top + toolbarRect_.bottom) / 2.0f;
      brush_->SetColor(ColorF(c.keySubText, 0.7f));
      for (int col = 0; col < 5; ++col) {
        for (int row = 0; row < 2; ++row) {
          const float gx = toolbarRect_.left + (8.0f + col * 6.0f) * scale;
          const float gy = gripY + (row == 0 ? -2.5f : 2.5f) * scale;
          rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(gx, gy), 1.3f * scale, 1.3f * scale), brush_);
        }
      }
      // Subtle status label next to grip
      std::wstring statusText = L"Zhuin";
      if (imeSimplified_) statusText += L" · 簡";
      if (symbolsLayer_) statusText += L" · 標點";
      brush_->SetColor(ColorF(c.keySubText));
      toolbarFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
      rt_->DrawText(statusText.c_str(), static_cast<UINT32>(statusText.size()), toolbarFmt_,
                    ToD2D(toolbarRect_.left + 44.0f * scale, toolbarRect_.top, toolbarRect_.left + 190.0f * scale, toolbarRect_.bottom),
                    brush_);
      toolbarFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);

      // Toolbar buttons
      for (const ToolbarItem& tb : toolbar_) {
        const bool hot = (tb.id == hoverToolbar_);
        const bool down = (tb.id == pressedToolbar_);
        COLORREF fill = tb.active ? c.activeKeyBg : (down ? c.funcKeyPressBg : hot ? c.funcKeyHoverBg : c.funcKeyBg);
        brush_->SetColor(ColorF(fill));
        rt_->FillRoundedRectangle(D2D1::RoundedRect(ToD2D(tb.rect.left, tb.rect.top, tb.rect.right, tb.rect.bottom),
                                                    5.0f * scale, 5.0f * scale),
                                  brush_);
        brush_->SetColor(ColorF(c.keyBorder, 0.55f));
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(ToD2D(tb.rect.left + 0.5f, tb.rect.top + 0.5f, tb.rect.right - 0.5f,
                                                          tb.rect.bottom - 0.5f),
                                                    5.0f * scale, 5.0f * scale),
                                  brush_, 1.0f);
        brush_->SetColor(ColorF(tb.active ? c.activeKeyText : c.keyText));
        rt_->DrawText(tb.label.c_str(), static_cast<UINT32>(tb.label.size()), toolbarFmt_,
                      ToD2D(tb.rect.left, tb.rect.top, tb.rect.right, tb.rect.bottom), brush_);
      }

      // Keycaps
      const float radius = kKeyRadiusDip * scale;
      for (size_t i = 0; i < keys_.size(); ++i) {
        const KeyBox& kb = keys_[i];
        const bool isPressed = static_cast<int>(i) == pressedKey_;
        const bool isHover = static_cast<int>(i) == hoverKey_;
        const bool isShiftActive = kb.def.action == KeyAction::Shift && (shiftOnce_ || shiftLocked_);
        const bool isSymActive = kb.def.action == KeyAction::ToggleSymbols && symbolsLayer_;
        const bool isActive = isShiftActive || isSymActive;
        const bool isFunc = (kb.def.kind == KeyKind::Func || kb.def.kind == KeyKind::Mode);

        COLORREF fill = isActive ? c.activeKeyBg
                                 : (isPressed ? (isFunc ? c.funcKeyPressBg : c.keyPressBg)
                                              : isHover ? (isFunc ? c.funcKeyHoverBg : c.keyHoverBg)
                                                        : (isFunc ? c.funcKeyBg : c.keyBg));
        const auto rr = D2D1::RoundedRect(ToD2D(kb.rect.left, kb.rect.top, kb.rect.right, kb.rect.bottom), radius, radius);
        brush_->SetColor(ColorF(fill));
        rt_->FillRoundedRectangle(rr, brush_);
        brush_->SetColor(ColorF(isActive ? c.activeKeyBg : c.keyBorder, isActive ? 0.9f : 0.7f));
        rt_->DrawRoundedRectangle(
            D2D1::RoundedRect(ToD2D(kb.rect.left + 0.5f, kb.rect.top + 0.5f, kb.rect.right - 0.5f, kb.rect.bottom - 0.5f),
                              radius, radius),
            brush_, 1.0f);

        // Secondary legend (top-left)
        if (!kb.def.secondary.empty()) {
          const bool isSpace = kb.def.vk == VK_SPACE;
          brush_->SetColor(ColorF(isActive ? c.activeKeyText : (kb.def.kind == KeyKind::Tone ? c.toneText : c.keySubText),
                                  isActive ? 0.9f : 0.85f));
          if (isSpace) {
            secondaryFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            rt_->DrawText(kb.def.secondary.c_str(), static_cast<UINT32>(kb.def.secondary.size()), secondaryFmt_,
                          ToD2D(kb.rect.left + 4.0f * scale, kb.rect.bottom - 16.0f * scale, kb.rect.right - 4.0f * scale,
                                kb.rect.bottom - 2.0f * scale),
                          brush_);
            secondaryFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
          } else {
            rt_->DrawText(kb.def.secondary.c_str(), static_cast<UINT32>(kb.def.secondary.size()), secondaryFmt_,
                          ToD2D(kb.rect.left + 5.0f * scale, kb.rect.top + 2.0f * scale, kb.rect.right - 4.0f * scale,
                                kb.rect.top + 15.0f * scale),
                          brush_);
          }
        }

        // Long-press dot hint (top-right) if alternates exist
        if (!kb.def.alternates.empty()) {
          brush_->SetColor(ColorF(isActive ? c.activeKeyText : c.keySubText, 0.55f));
          rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kb.rect.right - 6.0f * scale, kb.rect.top + 6.0f * scale),
                                         1.3f * scale, 1.3f * scale),
                           brush_);
        }

        // Primary legend
        IDWriteTextFormat* fmt = isFunc ? funcFmt_ : primaryFmt_;
        COLORREF textCol = isActive ? c.activeKeyText : (kb.def.kind == KeyKind::Tone ? c.toneText : c.keyText);
        brush_->SetColor(ColorF(textCol));
        const float topShift = (!kb.def.secondary.empty() && kb.def.vk != VK_SPACE && !isFunc) ? 6.0f * scale : 0.0f;
        const float botShift = (kb.def.vk == VK_SPACE && !kb.def.secondary.empty()) ? -6.0f * scale : 0.0f;
        rt_->DrawText(kb.def.primary.c_str(), static_cast<UINT32>(kb.def.primary.size()), fmt,
                      ToD2D(kb.rect.left + 2.0f * scale, kb.rect.top + topShift, kb.rect.right - 2.0f * scale,
                            kb.rect.bottom + botShift),
                      brush_, static_cast<D2D1_DRAW_TEXT_OPTIONS>(kColorFont | D2D1_DRAW_TEXT_OPTIONS_CLIP));
      }

      // Subtle bottom-right resize corner indicator
      brush_->SetColor(ColorF(c.keySubText, 0.55f));
      const float r = widthDip_ - 3.5f * scale, b = heightDip_ - 3.5f * scale;
      rt_->DrawLine(D2D1::Point2F(r - 7.0f * scale, b), D2D1::Point2F(r, b - 7.0f * scale), brush_, 1.2f);
      rt_->DrawLine(D2D1::Point2F(r - 3.5f * scale, b), D2D1::Point2F(r, b - 3.5f * scale), brush_, 1.2f);

      if (rt_->EndDraw() == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) {
        SafeRelease(brush_);
        SafeRelease(rt_);
      }
    }
  }
  EndPaint(hwnd_, &ps);
}

void KeyboardWindow::PaintPreview() {
  PAINTSTRUCT ps;
  BeginPaint(previewHwnd_, &ps);
  const float scale = std::clamp(settings_.touchKeyboardScale, 70, 150) / 100.0f;
  if (EnsureFactories() && EnsureFormats(scale)) {
    UINT32 w = 0, h = 0;
    unsigned d = 0;
    EnsureTargetSize(d2d_, previewHwnd_, previewRt_, previewBrush_, previewRtAlpha_, w, h, d, backdropPreview_, dpi_);
    if (previewRt_) {
      const KeyboardColors c = CurrentColors();
      if (!previewBrush_ && FAILED(previewRt_->CreateSolidColorBrush(ColorF(c.previewText), &previewBrush_))) {
        EndPaint(previewHwnd_, &ps);
        return;
      }
      previewRt_->BeginDraw();
      if (backdropPreview_) previewRt_->Clear(ColorF(c.previewBg, std::clamp(settings_.opacity, 30, 100) / 100.0f));
      else previewRt_->Clear(ColorF(c.previewBg));
      if (!dwmCornersPreview_ || c.highContrast) {
        previewBrush_->SetColor(ColorF(c.previewBorder));
        previewRt_->DrawRectangle(ToD2D(0.5f, 0.5f, previewW_ - 0.5f, previewH_ - 0.5f), previewBrush_, 1.0f);
      }
      previewBrush_->SetColor(ColorF(c.previewText));
      previewRt_->DrawText(previewText_.c_str(), static_cast<UINT32>(previewText_.size()), previewFmt_,
                           ToD2D(0, 0, previewW_, previewH_), previewBrush_, kColorFont);
      if (previewRt_->EndDraw() == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) {
        SafeRelease(previewBrush_);
        SafeRelease(previewRt_);
      }
    }
  }
  EndPaint(previewHwnd_, &ps);
}

void KeyboardWindow::PaintAlternates() {
  PAINTSTRUCT ps;
  BeginPaint(altHwnd_, &ps);
  const float scale = std::clamp(settings_.touchKeyboardScale, 70, 150) / 100.0f;
  if (EnsureFactories() && EnsureFormats(scale)) {
    UINT32 w = 0, h = 0;
    unsigned d = 0;
    EnsureTargetSize(d2d_, altHwnd_, altRt_, altBrush_, altRtAlpha_, w, h, d, backdropAlt_, dpi_);
    if (altRt_) {
      const KeyboardColors c = CurrentColors();
      if (!altBrush_ && FAILED(altRt_->CreateSolidColorBrush(ColorF(c.previewText), &altBrush_))) {
        EndPaint(altHwnd_, &ps);
        return;
      }
      altRt_->BeginDraw();
      if (backdropAlt_) altRt_->Clear(ColorF(c.previewBg, std::clamp(settings_.opacity, 30, 100) / 100.0f));
      else altRt_->Clear(ColorF(c.previewBg));
      if (!dwmCornersAlt_ || c.highContrast) {
        altBrush_->SetColor(ColorF(c.previewBorder));
        altRt_->DrawRectangle(ToD2D(0.5f, 0.5f, altW_ - 0.5f, altH_ - 0.5f), altBrush_, 1.0f);
      }
      for (size_t i = 0; i < altItems_.size() && i < altCells_.size(); ++i) {
        const RectF& r = altCells_[i];
        const bool sel = static_cast<int>(i) == hoverAlt_;
        if (sel) {
          altBrush_->SetColor(ColorF(c.activeKeyBg));
          altRt_->FillRoundedRectangle(D2D1::RoundedRect(ToD2D(r.left, r.top, r.right, r.bottom), 5.0f, 5.0f), altBrush_);
        }
        altBrush_->SetColor(ColorF(sel ? c.activeKeyText : c.previewText));
        altRt_->DrawText(altItems_[i].c_str(), static_cast<UINT32>(altItems_[i].size()), primaryFmt_,
                         ToD2D(r.left, r.top, r.right, r.bottom), altBrush_, kColorFont);
      }
      if (altRt_->EndDraw() == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) {
        SafeRelease(altBrush_);
        SafeRelease(altRt_);
      }
    }
  }
  EndPaint(altHwnd_, &ps);
}

void KeyboardWindow::PaintFab() {
  PAINTSTRUCT ps;
  BeginPaint(fabHwnd_, &ps);
  if (EnsureFactories() && EnsureFormats(1.0f)) {
    UINT32 w = 0, h = 0;
    unsigned d = 0;
    EnsureTargetSize(d2d_, fabHwnd_, fabRt_, fabBrush_, fabRtAlpha_, w, h, d, backdropFab_, fabDpi_);
    if (fabRt_) {
      const KeyboardColors c = CurrentColors();
      if (!fabBrush_ && FAILED(fabRt_->CreateSolidColorBrush(ColorF(c.keyText), &fabBrush_))) {
        EndPaint(fabHwnd_, &ps);
        return;
      }
      fabRt_->BeginDraw();
      if (backdropFab_) fabRt_->Clear(ColorF(c.bg, std::clamp(settings_.opacity, 30, 100) / 100.0f));
      else fabRt_->Clear(ColorF(c.bg));
      if (!dwmCornersFab_ || c.highContrast) {
        fabBrush_->SetColor(ColorF(c.border));
        fabRt_->DrawRectangle(ToD2D(0.5f, 0.5f, kFabSizeDip - 0.5f, kFabSizeDip - 0.5f), fabBrush_, 1.0f);
      }
      // Keyboard icon badge + 中/英 accent bar
      fabBrush_->SetColor(ColorF(c.keyText));
      const std::wstring glyph = imeChinese_ ? L"中" : L"英";
      fabRt_->DrawText(glyph.c_str(), static_cast<UINT32>(glyph.size()), fabFmt_,
                       ToD2D(0, 2, kFabSizeDip, kFabSizeDip - 8), fabBrush_);
      fabBrush_->SetColor(ColorF(imeChinese_ ? c.activeKeyBg : c.keySubText));
      fabRt_->FillRoundedRectangle(D2D1::RoundedRect(ToD2D(12, kFabSizeDip - 8, kFabSizeDip - 12, kFabSizeDip - 5), 1.5f, 1.5f),
                                   fabBrush_);
      if (fabRt_->EndDraw() == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) {
        SafeRelease(fabBrush_);
        SafeRelease(fabRt_);
      }
    }
  }
  EndPaint(fabHwnd_, &ps);
}

int KeyboardWindow::HitResizeEdge(float xDip, float yDip) const {
  const float scale = std::clamp(settings_.touchKeyboardScale, 70, 150) / 100.0f;
  const float margin = 6.0f * scale;  // strictly in the outer padding, never overlapping keys
  int edge = kEdgeNone;
  if (xDip < margin) edge |= kEdgeLeft;
  else if (xDip >= widthDip_ - margin) edge |= kEdgeRight;
  if (yDip < margin) edge |= kEdgeTop;
  else if (yDip >= heightDip_ - margin) edge |= kEdgeBottom;
  if (resizeGripRect_.Contains(xDip, yDip)) edge |= (kEdgeRight | kEdgeBottom);
  if ((edge == kEdgeTop) && HitToolbar(xDip, yDip) != ToolbarBtn::None) return kEdgeNone;
  return edge;
}

KeyboardWindow::ToolbarBtn KeyboardWindow::HitToolbar(float xDip, float yDip) const {
  for (const ToolbarItem& tb : toolbar_) {
    if (tb.rect.Contains(xDip, yDip)) return tb.id;
  }
  return ToolbarBtn::None;
}

int KeyboardWindow::HitKey(float xDip, float yDip, bool forgiving) const {
  for (size_t i = 0; i < keys_.size(); ++i) {
    if (keys_[i].rect.Contains(xDip, yDip)) return static_cast<int>(i);
  }
  if (!forgiving) return -1;
  // Slightly expand hit-test in gaps for touchscreen ergonomics
  int best = -1;
  float bestD2 = 1e9f;
  for (size_t i = 0; i < keys_.size(); ++i) {
    const RectF& r = keys_[i].rect;
    const float cx = std::clamp(xDip, r.left, r.right);
    const float cy = std::clamp(yDip, r.top, r.bottom);
    const float d2 = (xDip - cx) * (xDip - cx) + (yDip - cy) * (yDip - cy);
    if (d2 <= 64.0f && d2 < bestD2) {
      bestD2 = d2;
      best = static_cast<int>(i);
    }
  }
  return best;
}

int KeyboardWindow::HitAlternate(float xDip, float yDip) const {
  for (size_t i = 0; i < altCells_.size(); ++i) {
    if (altCells_[i].Contains(xDip, yDip)) return static_cast<int>(i);
  }
  return -1;
}

void KeyboardWindow::ShowPreviewForKey(int idx) {
  if (!previewHwnd_ || !settings_.touchKeyboardPreview || idx < 0 || idx >= static_cast<int>(keys_.size())) return;
  const KeyDef& kd = keys_[idx].def;
  if (kd.kind == KeyKind::Func || kd.kind == KeyKind::Mode || kd.vk == VK_SPACE) return;
  previewText_ = kd.primary;
  const float scale = std::clamp(settings_.touchKeyboardScale, 70, 150) / 100.0f;
  previewW_ = 52.0f * scale;
  previewH_ = 58.0f * scale;
  const int w = static_cast<int>(std::ceil(previewW_ * dpi_ / 96.0f));
  const int h = static_cast<int>(std::ceil(previewH_ * dpi_ / 96.0f));
  POINT tl = {static_cast<LONG>(std::lround(keys_[idx].rect.left * dpi_ / 96.0f)),
              static_cast<LONG>(std::lround(keys_[idx].rect.top * dpi_ / 96.0f))};
  ClientToScreen(hwnd_, &tl);
  const int kw = static_cast<int>(std::lround((keys_[idx].rect.right - keys_[idx].rect.left) * dpi_ / 96.0f));
  int x = tl.x + (kw - w) / 2;
  int y = tl.y - h - MulDiv(4, static_cast<int>(dpi_), 96);
  ClampToMonitorWorkArea(&x, &y, w, h, {tl.x, tl.y});
  SetWindowPos(previewHwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  InvalidateRect(previewHwnd_, nullptr, FALSE);
}

void KeyboardWindow::HidePreview() {
  if (previewHwnd_) ShowWindow(previewHwnd_, SW_HIDE);
}

void KeyboardWindow::ShowAlternatesForKey(int idx) {
  if (!altHwnd_ || idx < 0 || idx >= static_cast<int>(keys_.size())) return;
  const auto& alts = keys_[idx].def.alternates;
  if (alts.empty()) return;
  HidePreview();
  altOpenedForPress_ = true;
  altItems_ = alts;
  altCells_.clear();
  const float scale = std::clamp(settings_.touchKeyboardScale, 70, 150) / 100.0f;
  const float pad = 4.0f * scale;
  const float cellW = 42.0f * scale;
  const float cellH = 42.0f * scale;
  altW_ = pad * 2 + static_cast<float>(altItems_.size()) * cellW;
  altH_ = pad * 2 + cellH;
  for (size_t i = 0; i < altItems_.size(); ++i) {
    altCells_.push_back({pad + i * cellW, pad, pad + (i + 1) * cellW, pad + cellH});
  }
  hoverAlt_ = 0;

  const int w = static_cast<int>(std::ceil(altW_ * dpi_ / 96.0f));
  const int h = static_cast<int>(std::ceil(altH_ * dpi_ / 96.0f));
  POINT tl = {static_cast<LONG>(std::lround(keys_[idx].rect.left * dpi_ / 96.0f)),
              static_cast<LONG>(std::lround(keys_[idx].rect.top * dpi_ / 96.0f))};
  ClientToScreen(hwnd_, &tl);
  const int kw = static_cast<int>(std::lround((keys_[idx].rect.right - keys_[idx].rect.left) * dpi_ / 96.0f));
  int x = tl.x + (kw - w) / 2;
  int y = tl.y - h - MulDiv(6, static_cast<int>(dpi_), 96);
  ClampToMonitorWorkArea(&x, &y, w, h, {tl.x, tl.y});
  SetWindowPos(altHwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  InvalidateRect(altHwnd_, nullptr, FALSE);
}

void KeyboardWindow::HideAlternates() {
  altOpenedForPress_ = false;
  hoverAlt_ = -1;
  altItems_.clear();
  altCells_.clear();
  if (altHwnd_) ShowWindow(altHwnd_, SW_HIDE);
}

void KeyboardWindow::OnPress(POINT screenPt, bool isTouch, UINT32 pointerId) {
  if (pointerActive_) return;
  pointerActive_ = true;
  pointerIsTouch_ = isTouch;
  activePointerId_ = pointerId;
  if (!isTouch) SetCapture(hwnd_);

  POINT pt = screenPt;
  ScreenToClient(hwnd_, &pt);
  const float x = pt.x * 96.0f / static_cast<float>(dpi_);
  const float y = pt.y * 96.0f / static_cast<float>(dpi_);

  dragStartScreen_ = screenPt;
  GetWindowRect(hwnd_, &dragStartRect_);

  if (const int edge = HitResizeEdge(x, y); edge != kEdgeNone) {
    dragMode_ = DragMode::Resize;
    resizeEdge_ = edge;
    resizeStartScale_ = std::clamp(settings_.touchKeyboardScale, 70, 150);
    return;
  }

  if (const ToolbarBtn tb = HitToolbar(x, y); tb != ToolbarBtn::None) {
    dragMode_ = DragMode::Key;
    pressedToolbar_ = tb;
    InvalidateRect(hwnd_, nullptr, FALSE);
    return;
  }

  if (toolbarRect_.Contains(x, y)) {
    dragMode_ = DragMode::Move;
    return;
  }

  const int idx = HitKey(x, y, isTouch);
  if (idx >= 0) {
    dragMode_ = DragMode::Key;
    pressedKey_ = idx;
    InvalidateRect(hwnd_, nullptr, FALSE);
    const KeyDef& kd = keys_[idx].def;
    if (kd.repeatable) {
      ExecuteKey(kd);
      SetTimer(hwnd_, kTimerRepeat, 400, nullptr);
    } else {
      ShowPreviewForKey(idx);
      if (!kd.alternates.empty()) SetTimer(hwnd_, kTimerLongPress, 420, nullptr);
    }
  }
}

void KeyboardWindow::HandleAltMove(POINT screenPt) {
  if (!altHwnd_ || !IsWindowVisible(altHwnd_)) return;
  POINT pt = screenPt;
  ScreenToClient(altHwnd_, &pt);
  const float x = pt.x * 96.0f / static_cast<float>(dpi_);
  const float y = pt.y * 96.0f / static_cast<float>(dpi_);
  int hit = HitAlternate(x, y);
  if (hit < 0 && !altCells_.empty()) {
    // Allow sliding horizontally below/above the bar to keep selection responsive.
    if (x < altCells_.front().left) hit = 0;
    else if (x >= altCells_.back().right) hit = static_cast<int>(altCells_.size()) - 1;
    else {
      for (size_t i = 0; i < altCells_.size(); ++i)
        if (x >= altCells_[i].left && x < altCells_[i].right) hit = static_cast<int>(i);
    }
  }
  if (hit != hoverAlt_) {
    hoverAlt_ = hit;
    InvalidateRect(altHwnd_, nullptr, FALSE);
  }
}

void KeyboardWindow::HandleAltRelease(POINT screenPt) {
  HandleAltMove(screenPt);
  if (hoverAlt_ >= 0 && hoverAlt_ < static_cast<int>(altItems_.size())) {
    SendUnicodeString(altItems_[hoverAlt_]);
  }
  HideAlternates();
}

void KeyboardWindow::OnMove(POINT screenPt, bool isTouch, UINT32 pointerId) {
  if (pointerActive_) {
    if (pointerIsTouch_ != isTouch || (isTouch && pointerId != activePointerId_)) return;
    if (dragMode_ == DragMode::Move) {
      int nx = dragStartRect_.left + (screenPt.x - dragStartScreen_.x);
      int ny = dragStartRect_.top + (screenPt.y - dragStartScreen_.y);
      const int w = dragStartRect_.right - dragStartRect_.left;
      const int h = dragStartRect_.bottom - dragStartRect_.top;
      ClampToMonitorWorkArea(&nx, &ny, w, h, {nx + w / 2, ny + h / 2});
      SetWindowPos(hwnd_, nullptr, nx, ny, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
      return;
    }
    if (dragMode_ == DragMode::Resize) {
      const int dx = (resizeEdge_ & kEdgeLeft) ? (dragStartScreen_.x - screenPt.x)
                                               : ((resizeEdge_ & kEdgeRight) ? (screenPt.x - dragStartScreen_.x) : 0);
      const int dy = (resizeEdge_ & kEdgeTop) ? (dragStartScreen_.y - screenPt.y)
                                              : ((resizeEdge_ & kEdgeBottom) ? (screenPt.y - dragStartScreen_.y) : 0);
      const float baseW = std::max(1.0f, kBaseWidthDip * dpi_ / 96.0f);
      const int deltaPct = static_cast<int>(std::lround(((std::abs(dx) >= std::abs(dy) ? dx : dy * 2)) * 100.0f / baseW));
      const int newScale = std::clamp(resizeStartScale_ + deltaPct, 70, 150);
      if (newScale != settings_.touchKeyboardScale) {
        settings_.touchKeyboardScale = newScale;
        RebuildLayout();
        const int w = static_cast<int>(std::ceil(widthDip_ * dpi_ / 96.0f));
        const int h = static_cast<int>(std::ceil(heightDip_ * dpi_ / 96.0f));
        int x = (resizeEdge_ & kEdgeLeft) ? (dragStartRect_.right - w) : dragStartRect_.left;
        int y = (resizeEdge_ & kEdgeTop) ? (dragStartRect_.bottom - h) : dragStartRect_.top;
        ClampToMonitorWorkArea(&x, &y, w, h, {x + w / 2, y + h / 2});
        SetWindowPos(hwnd_, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(hwnd_, nullptr, FALSE);
      }
      return;
    }
    if (altOpenedForPress_) {
      HandleAltMove(screenPt);
      return;
    }
    return;
  }

  // Hover feedback (mouse only)
  POINT pt = screenPt;
  ScreenToClient(hwnd_, &pt);
  const float x = pt.x * 96.0f / static_cast<float>(dpi_);
  const float y = pt.y * 96.0f / static_cast<float>(dpi_);
  const ToolbarBtn tb = HitToolbar(x, y);
  const int k = tb == ToolbarBtn::None ? HitKey(x, y, false) : -1;
  if (tb != hoverToolbar_ || k != hoverKey_) {
    hoverToolbar_ = tb;
    hoverKey_ = k;
    InvalidateRect(hwnd_, nullptr, FALSE);
  }
}

void KeyboardWindow::OnRelease(POINT screenPt, bool isTouch, UINT32 pointerId) {
  if (!pointerActive_) return;
  if (pointerIsTouch_ != isTouch || (isTouch && pointerId != activePointerId_)) return;

  KillTimer(hwnd_, kTimerRepeat);
  KillTimer(hwnd_, kTimerLongPress);

  // Snapshot and clear state BEFORE ReleaseCapture(), because ReleaseCapture() synchronously
  // dispatches WM_CAPTURECHANGED -> OnCancelPointer().
  const DragMode mode = dragMode_;
  const int pressed = pressedKey_;
  const ToolbarBtn tb = pressedToolbar_;
  const bool altOpen = altOpenedForPress_;

  pointerActive_ = false;
  dragMode_ = DragMode::None;
  pressedKey_ = -1;
  pressedToolbar_ = ToolbarBtn::None;
  HidePreview();

  if (!isTouch && GetCapture() == hwnd_) ReleaseCapture();

  if (mode == DragMode::Move || mode == DragMode::Resize) {
    RECT rc;
    GetWindowRect(hwnd_, &rc);
    settings_.keyboardX = rc.left;
    settings_.keyboardY = rc.top;
    SaveGeometryAndSettings();
    return;
  }

  if (altOpen) {
    HandleAltRelease(screenPt);
    InvalidateRect(hwnd_, nullptr, FALSE);
    return;
  }

  POINT pt = screenPt;
  ScreenToClient(hwnd_, &pt);
  const float x = pt.x * 96.0f / static_cast<float>(dpi_);
  const float y = pt.y * 96.0f / static_cast<float>(dpi_);

  if (tb != ToolbarBtn::None && HitToolbar(x, y) == tb) {
    ExecuteToolbar(tb);
  } else if (pressed >= 0 && pressed < static_cast<int>(keys_.size())) {
    const KeyDef& kd = keys_[pressed].def;
    if (!kd.repeatable && HitKey(x, y, true) == pressed) {
      ExecuteKey(kd);
    }
  }
  InvalidateRect(hwnd_, nullptr, FALSE);
}

void KeyboardWindow::OnCancelPointer() {
  if (hwnd_) {
    KillTimer(hwnd_, kTimerRepeat);
    KillTimer(hwnd_, kTimerLongPress);
    if (GetCapture() == hwnd_) ReleaseCapture();
  }
  pointerActive_ = false;
  dragMode_ = DragMode::None;
  pressedKey_ = -1;
  pressedToolbar_ = ToolbarBtn::None;
  HidePreview();
  HideAlternates();
  if (hwnd_ && IsWindowVisible(hwnd_)) InvalidateRect(hwnd_, nullptr, FALSE);
}

void KeyboardWindow::HandleFabPress(POINT screenPt, bool isTouch, UINT32 pointerId) {
  if (pointerActive_) return;
  pointerActive_ = true;
  pointerIsTouch_ = isTouch;
  activePointerId_ = pointerId;
  dragMode_ = DragMode::FabMove;
  dragStartScreen_ = screenPt;
  GetWindowRect(fabHwnd_, &dragStartRect_);
  fabMoved_ = false;
  if (!isTouch) SetCapture(fabHwnd_);
}

void KeyboardWindow::HandleFabMove(POINT screenPt, bool isTouch, UINT32 pointerId) {
  if (!pointerActive_ || dragMode_ != DragMode::FabMove) return;
  if (pointerIsTouch_ != isTouch || (isTouch && pointerId != activePointerId_)) return;
  const int dx = screenPt.x - dragStartScreen_.x;
  const int dy = screenPt.y - dragStartScreen_.y;
  if (std::abs(dx) > 5 || std::abs(dy) > 5) fabMoved_ = true;
  if (!fabMoved_) return;
  int nx = dragStartRect_.left + dx;
  int ny = dragStartRect_.top + dy;
  const int w = dragStartRect_.right - dragStartRect_.left;
  const int h = dragStartRect_.bottom - dragStartRect_.top;
  ClampToMonitorWorkArea(&nx, &ny, w, h, {nx + w / 2, ny + h / 2});
  SetWindowPos(fabHwnd_, nullptr, nx, ny, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void KeyboardWindow::HandleFabRelease(POINT screenPt, bool isTouch, UINT32 pointerId) {
  if (!pointerActive_ || dragMode_ != DragMode::FabMove) return;
  if (pointerIsTouch_ != isTouch || (isTouch && pointerId != activePointerId_)) return;
  const bool moved = fabMoved_;
  pointerActive_ = false;
  dragMode_ = DragMode::None;
  fabMoved_ = false;
  if (!isTouch && GetCapture() == fabHwnd_) ReleaseCapture();

  if (!moved) {
    ShowKeyboard();
    return;
  }
  RECT rc;
  GetWindowRect(fabHwnd_, &rc);
  MONITORINFO mi = {sizeof(mi), {}, {}, 0};
  GetMonitorInfoW(MonitorFromWindow(fabHwnd_, MONITOR_DEFAULTTONEAREST), &mi);
  const int midX = (mi.rcWork.left + mi.rcWork.right) / 2;
  const int cx = (rc.left + rc.right) / 2;
  const int w = rc.right - rc.left;
  const int h = rc.bottom - rc.top;
  const int margin = MulDiv(10, static_cast<int>(fabDpi_), 96);
  settings_.fabEdge = (cx < midX) ? 0 : 1;
  settings_.fabY = std::clamp<int>(rc.top, mi.rcWork.top + margin, mi.rcWork.bottom - h - margin);
  const int snapX = settings_.fabEdge == 0 ? (mi.rcWork.left + margin) : (mi.rcWork.right - w - margin);
  SetWindowPos(fabHwnd_, nullptr, snapX, settings_.fabY, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  SaveGeometryAndSettings();
  (void)screenPt;
}

void KeyboardWindow::SendVirtualKey(WORD vk, bool forceShift, bool forceCtrl) {
  const bool needShift = forceShift || ((shiftOnce_ || shiftLocked_) && vk != VK_SHIFT);
  std::vector<INPUT> in;
  if (forceCtrl) PushKeyEvent(in, VK_CONTROL, false);
  if (needShift) PushKeyEvent(in, VK_SHIFT, false);
  PushKeyEvent(in, vk, false);
  PushKeyEvent(in, vk, true);
  if (needShift) PushKeyEvent(in, VK_SHIFT, true);
  if (forceCtrl) PushKeyEvent(in, VK_CONTROL, true);
  SendInput(static_cast<UINT>(in.size()), in.data(), sizeof(INPUT));

  if (shiftOnce_ && !shiftLocked_ && vk != VK_SHIFT) {
    shiftOnce_ = false;
    RebuildLayout();
    InvalidateRect(hwnd_, nullptr, FALSE);
  }
}

void KeyboardWindow::SendUnicodeString(const std::wstring& s) {
  if (s.empty()) return;
  std::vector<INPUT> in;
  in.reserve(s.size() * 2);
  for (wchar_t ch : s) {
    INPUT down = {};
    down.type = INPUT_KEYBOARD;
    down.ki.wScan = ch;
    down.ki.dwFlags = KEYEVENTF_UNICODE;
    in.push_back(down);
    INPUT up = down;
    up.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
    in.push_back(up);
  }
  SendInput(static_cast<UINT>(in.size()), in.data(), sizeof(INPUT));
}

void KeyboardWindow::ExecuteKey(const KeyDef& k) {
  switch (k.action) {
    case KeyAction::VirtualKey:
      SendVirtualKey(k.vk, k.forceShift, k.forceCtrl);
      break;
    case KeyAction::UnicodeText:
      SendUnicodeString(k.primary);
      break;
    case KeyAction::Shift: {
      const ULONGLONG now = GetTickCount64();
      if (shiftLocked_) {
        shiftLocked_ = false;
        shiftOnce_ = false;
      } else if (shiftOnce_ && now - lastShiftTapMs_ < 450) {
        shiftLocked_ = true;
        shiftOnce_ = false;
      } else {
        shiftOnce_ = !shiftOnce_;
      }
      lastShiftTapMs_ = now;
      RebuildLayout();
      InvalidateRect(hwnd_, nullptr, FALSE);
      break;
    }
    case KeyAction::ToggleSymbols:
      symbolsLayer_ = !symbolsLayer_;
      RebuildLayout();
      InvalidateRect(hwnd_, nullptr, FALSE);
      break;
    case KeyAction::ToggleChinese:
      ExecuteToolbar(ToolbarBtn::Mode);
      break;
    case KeyAction::ToggleWidth:
      ExecuteToolbar(ToolbarBtn::Width);
      break;
    case KeyAction::OpenSymMenu:
      if (!imeChinese_) {
        SendVirtualKey(VK_SHIFT, false, false);
        imeChinese_ = true;
      }
      SendVirtualKey(VK_OEM_3, false, false);
      break;
    case KeyAction::ToggleExpand:
      ExecuteToolbar(ToolbarBtn::Expand);
      break;
    case KeyAction::OpenSettings:
      ExecuteToolbar(ToolbarBtn::Settings);
      break;
    case KeyAction::MinimizeFab:
      ExecuteToolbar(ToolbarBtn::MinimizeFab);
      break;
    case KeyAction::Close:
      ExecuteToolbar(ToolbarBtn::Close);
      break;
  }
}

void KeyboardWindow::ExecuteToolbar(ToolbarBtn btn) {
  switch (btn) {
    case ToolbarBtn::None: break;
    case ToolbarBtn::Mode:
      SendVirtualKey(VK_SHIFT, false, false);
      imeChinese_ = !imeChinese_;
      shiftOnce_ = shiftLocked_ = false;
      RebuildLayout();
      InvalidateRect(hwnd_, nullptr, FALSE);
      break;
    case ToolbarBtn::Width:
      SendVirtualKey(VK_SPACE, true, false);
      imeFullWidth_ = !imeFullWidth_;
      RebuildLayout();
      InvalidateRect(hwnd_, nullptr, FALSE);
      break;
    case ToolbarBtn::Expand: {
      RECT before;
      GetWindowRect(hwnd_, &before);
      settings_.touchKeyboardExpanded = !settings_.touchKeyboardExpanded;
      RebuildLayout();
      const int w = static_cast<int>(std::ceil(widthDip_ * dpi_ / 96.0f));
      const int h = static_cast<int>(std::ceil(heightDip_ * dpi_ / 96.0f));
      // Grow/shrink upwards from bottom edge so finger position stays stable.
      int x = before.left;
      int y = before.bottom - h;
      ClampToMonitorWorkArea(&x, &y, w, h, {x + w / 2, y + h / 2});
      SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);
      settings_.keyboardX = x;
      settings_.keyboardY = y;
      SaveGeometryAndSettings();
      InvalidateRect(hwnd_, nullptr, FALSE);
      break;
    }
    case ToolbarBtn::Settings:
      OpenSettingsApp();
      break;
    case ToolbarBtn::MinimizeFab:
      settings_.touchKeyboardFab = true;
      SaveGeometryAndSettings();
      HideKeyboard();
      break;
    case ToolbarBtn::Close:
      HideKeyboard();
      break;
  }
}

void KeyboardWindow::OpenSettingsApp() {
  if (HWND w = FindWindowW(L"ZhuinSettings", nullptr)) {
    if (IsIconic(w)) ShowWindow(w, SW_RESTORE);
    SetForegroundWindow(w);
    return;
  }
  const std::wstring dir = ExeDirectory();
  if (dir.empty()) return;
  const std::wstring exe = dir + L"\\zhuin_settings.exe";
  if (GetFileAttributesW(exe.c_str()) != INVALID_FILE_ATTRIBUTES) {
    ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  }
}

void KeyboardWindow::SaveGeometryAndSettings() {
  ZhuinSettings latest = LoadSettings();
  latest.touchKeyboardExpanded = settings_.touchKeyboardExpanded;
  latest.touchKeyboardScale = settings_.touchKeyboardScale;
  latest.touchKeyboardFab = settings_.touchKeyboardFab;
  latest.keyboardX = settings_.keyboardX;
  latest.keyboardY = settings_.keyboardY;
  latest.fabEdge = settings_.fabEdge;
  latest.fabY = settings_.fabY;
  SaveSettings(latest);
  settingsStamp_ = FileStamp(SettingsPath());
}

LRESULT CALLBACK KeyboardWindow::HostProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* self = reinterpret_cast<KeyboardWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (self) {
    if (msg == MsgTouchKeyboardCmd()) {
      self->HandleCommand(wp);
      return 0;
    }
    if (msg == MsgTouchKeyboardSync()) {
      self->HandleSyncState(wp, lp);
      return 0;
    }
    if (msg == WM_TIMER) {
      if (wp == kTimerSettings) {
        self->ReloadSettings(false);
        return 0;
      }
      if (wp == kTimerAutoHide) {
        KillTimer(hwnd, kTimerAutoHide);
        if (self->settings_.touchKeyboardAuto && !self->imeHasFocus_) self->HideKeyboard();
        return 0;
      }
    }
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK KeyboardWindow::KeyboardProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* self = reinterpret_cast<KeyboardWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT:
      if (self) {
        self->PaintKeyboard();
        return 0;
      }
      break;
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case 0x0320:  // WM_DWMCOLORIZATIONCOLORCHANGED
      if (self) {
        self->themeValid_ = false;
        self->backdropMainValid_ = self->backdropPreviewValid_ = self->backdropAltValid_ = self->backdropFabValid_ = false;
        self->UpdateAllBackdrops();
        if (IsWindowVisible(hwnd)) InvalidateRect(hwnd, nullptr, FALSE);
      }
      break;
    case WM_DPICHANGED:
      if (self) {
        self->dpi_ = HIWORD(wp);
        self->RebuildLayout();
        const RECT* suggested = reinterpret_cast<const RECT*>(lp);
        const int w = static_cast<int>(std::ceil(self->widthDip_ * self->dpi_ / 96.0f));
        const int h = static_cast<int>(std::ceil(self->heightDip_ * self->dpi_ / 96.0f));
        SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
      }
      break;
    case WM_SETCURSOR:
      if (self && LOWORD(lp) == HTCLIENT) {
        POINT pt;
        GetCursorPos(&pt);
        ScreenToClient(hwnd, &pt);
        const float x = pt.x * 96.0f / static_cast<float>(self->dpi_);
        const float y = pt.y * 96.0f / static_cast<float>(self->dpi_);
        const int edge = self->HitResizeEdge(x, y);
        LPCWSTR cur = IDC_ARROW;
        if ((edge == (kEdgeLeft | kEdgeTop)) || (edge == (kEdgeRight | kEdgeBottom))) cur = IDC_SIZENWSE;
        else if ((edge == (kEdgeRight | kEdgeTop)) || (edge == (kEdgeLeft | kEdgeBottom))) cur = IDC_SIZENESW;
        else if (edge == kEdgeLeft || edge == kEdgeRight) cur = IDC_SIZEWE;
        else if (edge == kEdgeTop || edge == kEdgeBottom) cur = IDC_SIZENS;
        else if (self->HitToolbar(x, y) != ToolbarBtn::None || self->HitKey(x, y, false) >= 0) cur = IDC_HAND;
        SetCursor(LoadCursorW(nullptr, cur));
        return TRUE;
      }
      break;
    case WM_POINTERDOWN:
      if (self) {
        POINT pt = {static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
        const UINT32 pid = GET_POINTERID_WPARAM(wp);
        QueryPointerScreenPoint(pid, &pt);
        self->OnPress(pt, true, pid);
        return 0;
      }
      break;
    case WM_POINTERUPDATE:
      if (self) {
        POINT pt = {static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
        const UINT32 pid = GET_POINTERID_WPARAM(wp);
        QueryPointerScreenPoint(pid, &pt);
        self->OnMove(pt, true, pid);
        return 0;
      }
      break;
    case WM_POINTERUP:
      if (self) {
        POINT pt = {static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
        const UINT32 pid = GET_POINTERID_WPARAM(wp);
        QueryPointerScreenPoint(pid, &pt);
        self->OnRelease(pt, true, pid);
        return 0;
      }
      break;
    case WM_POINTERCAPTURECHANGED:
      if (self && self->pointerIsTouch_) self->OnCancelPointer();
      return 0;
    case WM_LBUTTONDOWN:
      if (self) {
        POINT pt = {static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
        ClientToScreen(hwnd, &pt);
        self->OnPress(pt, false, 0);
        return 0;
      }
      break;
    case WM_MOUSEMOVE:
      if (self) {
        POINT pt = {static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
        ClientToScreen(hwnd, &pt);
        self->OnMove(pt, false, 0);
        if (!self->mouseTracked_) {
          TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, hwnd, 0};
          if (TrackMouseEvent(&tme)) self->mouseTracked_ = true;
        }
        return 0;
      }
      break;
    case WM_LBUTTONUP:
      if (self) {
        POINT pt = {static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
        ClientToScreen(hwnd, &pt);
        self->OnRelease(pt, false, 0);
        return 0;
      }
      break;
    case WM_MOUSELEAVE:
      if (self) {
        self->mouseTracked_ = false;
        if (self->hoverKey_ != -1 || self->hoverToolbar_ != ToolbarBtn::None) {
          self->hoverKey_ = -1;
          self->hoverToolbar_ = ToolbarBtn::None;
          InvalidateRect(hwnd, nullptr, FALSE);
        }
      }
      return 0;
    case WM_CAPTURECHANGED:
      if (self && self->pointerActive_ && !self->pointerIsTouch_) self->OnCancelPointer();
      return 0;
    case WM_TIMER:
      if (self && wp == kTimerRepeat) {
        if (self->pressedKey_ >= 0 && self->pressedKey_ < static_cast<int>(self->keys_.size()) &&
            self->keys_[self->pressedKey_].def.repeatable) {
          SetTimer(hwnd, kTimerRepeat, 55, nullptr);
          self->ExecuteKey(self->keys_[self->pressedKey_].def);
        } else {
          KillTimer(hwnd, kTimerRepeat);
        }
        return 0;
      }
      if (self && wp == kTimerLongPress) {
        KillTimer(hwnd, kTimerLongPress);
        if (self->pressedKey_ >= 0 && self->pressedKey_ < static_cast<int>(self->keys_.size())) {
          self->ShowAlternatesForKey(self->pressedKey_);
        }
        return 0;
      }
      break;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK KeyboardWindow::PreviewProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* self = reinterpret_cast<KeyboardWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT:
      if (self) {
        self->PaintPreview();
        return 0;
      }
      break;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK KeyboardWindow::AlternatesProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* self = reinterpret_cast<KeyboardWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT:
      if (self) {
        self->PaintAlternates();
        return 0;
      }
      break;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK KeyboardWindow::FabProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* self = reinterpret_cast<KeyboardWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT:
      if (self) {
        self->PaintFab();
        return 0;
      }
      break;
    case WM_POINTERDOWN:
      if (self) {
        POINT pt = {static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
        const UINT32 pid = GET_POINTERID_WPARAM(wp);
        QueryPointerScreenPoint(pid, &pt);
        self->HandleFabPress(pt, true, pid);
        return 0;
      }
      break;
    case WM_POINTERUPDATE:
      if (self) {
        POINT pt = {static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
        const UINT32 pid = GET_POINTERID_WPARAM(wp);
        QueryPointerScreenPoint(pid, &pt);
        self->HandleFabMove(pt, true, pid);
        return 0;
      }
      break;
    case WM_POINTERUP:
      if (self) {
        POINT pt = {static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
        const UINT32 pid = GET_POINTERID_WPARAM(wp);
        QueryPointerScreenPoint(pid, &pt);
        self->HandleFabRelease(pt, true, pid);
        return 0;
      }
      break;
    case WM_POINTERCAPTURECHANGED:
      if (self && self->dragMode_ == DragMode::FabMove && self->pointerIsTouch_) {
        self->pointerActive_ = false;
        self->dragMode_ = DragMode::None;
        self->fabMoved_ = false;
      }
      return 0;
    case WM_LBUTTONDOWN:
      if (self) {
        POINT pt = {static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
        ClientToScreen(hwnd, &pt);
        self->HandleFabPress(pt, false, 0);
        return 0;
      }
      break;
    case WM_MOUSEMOVE:
      if (self) {
        POINT pt = {static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
        ClientToScreen(hwnd, &pt);
        self->HandleFabMove(pt, false, 0);
        return 0;
      }
      break;
    case WM_LBUTTONUP:
      if (self) {
        POINT pt = {static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
        ClientToScreen(hwnd, &pt);
        self->HandleFabRelease(pt, false, 0);
        return 0;
      }
      break;
    case WM_CAPTURECHANGED:
      if (self && self->dragMode_ == DragMode::FabMove && !self->pointerIsTouch_) {
        self->pointerActive_ = false;
        self->dragMode_ = DragMode::None;
      }
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}
