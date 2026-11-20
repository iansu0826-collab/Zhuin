#include "candidate_window.h"
#include "globals.h"

#include <d2d1.h>
#include <dwrite.h>

#include <algorithm>
#include <cmath>

#ifdef ZHUIN_PREVIEW
#include <ole2.h>
#include <wincodec.h>
#endif

namespace {
const wchar_t kClass[] = L"ZhuinCandidateWindow";
bool g_classRegistered = false;
const wchar_t kFont[] = L"Microsoft JhengHei UI";

// Layout constants, in DIPs.
constexpr float kPad = 4;     // around the rows
constexpr float kInset = 12;  // row edge -> label (clear of the selection bar)
constexpr float kGap = 6;     // label -> candidate
constexpr float kRight = 14;  // candidate -> row edge

// D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT (Windows 8.1+): colour emoji.
constexpr D2D1_DRAW_TEXT_OPTIONS kColorFont = static_cast<D2D1_DRAW_TEXT_OPTIONS>(0x4);

template <class T>
void Release(T*& p) {
  if (p) {
    p->Release();
    p = nullptr;
  }
}

HMODULE SystemLib(const wchar_t* name) { return LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32); }

template <class Fn>
Fn Proc(HMODULE m, const char* name) {
  return m ? reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(m, name))) : nullptr;
}

// DwmSetWindowAttribute, loaded on demand (fails on systems without the attribute).
HRESULT DwmSetAttr(HWND hwnd, DWORD attr, const void* value, DWORD size) {
  using Fn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
  static Fn fn = Proc<Fn>(SystemLib(L"dwmapi.dll"), "DwmSetWindowAttribute");
  return fn ? fn(hwnd, attr, value, size) : E_NOTIMPL;
}
constexpr DWORD kDwmCornerPreference = 33;  // DWMWA_WINDOW_CORNER_PREFERENCE (Windows 11)
constexpr DWORD kDwmBorderColor = 34;       // DWMWA_BORDER_COLOR (Windows 11)
constexpr int kDwmRound = 2;                // DWMWCP_ROUND

D2D1_COLOR_F ColorF(COLORREF c, float a = 1.0f) {
  return D2D1::ColorF(GetRValue(c) / 255.0f, GetGValue(c) / 255.0f, GetBValue(c) / 255.0f, a);
}

// a * (1 - t) + b * t
COLORREF Mix(COLORREF a, COLORREF b, float t) {
  auto m = [t](int x, int y) { return static_cast<BYTE>(x + (y - x) * t + 0.5f); };
  return RGB(m(GetRValue(a), GetRValue(b)), m(GetGValue(a), GetGValue(b)), m(GetBValue(a), GetBValue(b)));
}

// Over an opaque background: the colour `c` drawn with alpha `a`, for GDI.
COLORREF Blend(COLORREF bg, COLORREF c, float a) { return Mix(bg, c, a); }

DWORD UserDword(const wchar_t* key, const wchar_t* name, DWORD fallback) {
  DWORD v = 0, size = sizeof(v);
  if (RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS) return v;
  return fallback;
}
}  // namespace

CandidateWindow::~CandidateWindow() {
  Release(rt_);
  ReleaseFormats();
  Release(dwrite_);
  Release(d2d_);
  if (hwnd_) DestroyWindow(hwnd_);
  if (gdiFont_) DeleteObject(gdiFont_);
}

void CandidateWindow::SetFontSize(int pt) {
  if (pt == fontPt_) return;
  fontPt_ = pt;
  ReleaseFormats();
  if (gdiFont_) {
    DeleteObject(gdiFont_);
    gdiFont_ = nullptr;
  }
}

void CandidateWindow::ReleaseFormats() {
  Release(textFmt_);
  Release(labelFmt_);
  Release(smallFmt_);
}

bool CandidateWindow::EnsureWindow() {
  if (hwnd_) return true;
  if (!g_classRegistered) {
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DROPSHADOW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = g_hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_HAND);
    wc.lpszClassName = kClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    g_classRegistered = true;
  }
  hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kClass, L"", WS_POPUP, 0, 0, 10, 10,
                          nullptr, nullptr, g_hInst, this);
  if (!hwnd_) return false;
  SetWindowLongPtrW(hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
  // Windows 11: rounded corners with a DWM-drawn border. Earlier versions draw our own border.
  dwmCorners_ = SUCCEEDED(DwmSetAttr(hwnd_, kDwmCornerPreference, &kDwmRound, sizeof(kDwmRound)));
  return true;
}

bool CandidateWindow::EnsureFactories() {
  if (d2d_ && dwrite_) return true;
  if (factoriesFailed_) return false;
  using D2DCreate = HRESULT(WINAPI*)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS*, void**);
  using DWCreate = HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
  auto d2create = Proc<D2DCreate>(SystemLib(L"d2d1.dll"), "D2D1CreateFactory");
  auto dwcreate = Proc<DWCreate>(SystemLib(L"dwrite.dll"), "DWriteCreateFactory");
  D2D1_FACTORY_OPTIONS opts = {D2D1_DEBUG_LEVEL_NONE};
  if (!d2create || !dwcreate ||
      FAILED(d2create(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), &opts, reinterpret_cast<void**>(&d2d_))) ||
      FAILED(dwcreate(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dwrite_)))) {
    Release(d2d_);
    Release(dwrite_);
    factoriesFailed_ = true;
    return false;
  }
  return true;
}

bool CandidateWindow::EnsureFormats() {
  if (textFmt_) return true;
  const float size = fontPt_ * 96.0f / 72.0f;
  auto make = [this](float sz, DWRITE_TEXT_ALIGNMENT align, IDWriteTextFormat** out) {
    if (FAILED(dwrite_->CreateTextFormat(kFont, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                         DWRITE_FONT_STRETCH_NORMAL, sz, L"zh-TW", out)))
      return false;
    (*out)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    (*out)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    (*out)->SetTextAlignment(align);
    return true;
  };
  if (!make(size, DWRITE_TEXT_ALIGNMENT_LEADING, &textFmt_) ||
      !make(size * 0.8f, DWRITE_TEXT_ALIGNMENT_CENTER, &labelFmt_) ||
      !make(size * 0.75f, DWRITE_TEXT_ALIGNMENT_CENTER, &smallFmt_)) {
    ReleaseFormats();
    return false;
  }
  return true;
}

void CandidateWindow::SetContent(const std::vector<std::pair<std::wstring, std::wstring>>& rows, int selected, int page,
                                 int pages, const std::wstring& title) {
  keys_.clear();
  texts_.clear();
  for (const auto& r : rows) {
    keys_.push_back(r.first);
    texts_.push_back(r.second);
  }
  selected_ = selected;
  hover_ = -1;
  title_ = title;
  pages_ = pages;
  hoverArrow_ = 0;
  footer_ = pages > 1 ? std::to_wstring(page + 1) + L" / " + std::to_wstring(pages) : std::wstring();
}

float CandidateWindow::MeasureDip(const std::wstring& s, IDWriteTextFormat* fmt) const {
  IDWriteTextLayout* layout = nullptr;
  float w = 0;
  if (SUCCEEDED(dwrite_->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), fmt, 4096.0f, 256.0f, &layout))) {
    DWRITE_TEXT_METRICS m = {};
    if (SUCCEEDED(layout->GetMetrics(&m))) w = m.widthIncludingTrailingWhitespace;
    layout->Release();
  }
  return w;
}

void CandidateWindow::LayoutDip() {
  const float f = fontPt_ * 96.0f / 72.0f;
  rowH_ = std::round(f * 1.75f);
  const float smallH = std::round(f * 1.5f);
  titleH_ = title_.empty() ? 0 : smallH;
  footerH_ = footer_.empty() ? 0 : smallH;
  labelW_ = f * 0.6f;
  for (const auto& k : keys_) labelW_ = std::max(labelW_, MeasureDip(k, labelFmt_));
  float textW = f * 4;  // at least four characters wide, so short pages are not narrow
  for (const auto& t : texts_) textW = std::max(textW, MeasureDip(t, textFmt_));
  float w = kPad + kInset + labelW_ + kGap + textW + kRight + kPad;
  if (!title_.empty()) w = std::max(w, MeasureDip(title_, smallFmt_) + 32);
  if (!footer_.empty()) w = std::max(w, MeasureDip(footer_, smallFmt_) + 4 * f);  // room for both arrows
  widthDip_ = std::ceil(std::max(w, stickyWidth_));
  rowsTop_ = kPad + titleH_;
  heightDip_ = std::ceil(kPad + titleH_ + rowH_ * static_cast<float>(keys_.size()) + footerH_ + kPad);
}

CandidateWindow::Palette CandidateWindow::CurrentPalette() const {
  HIGHCONTRASTW hc = {sizeof(hc)};
  if (theme_ == Theme::Auto && SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) &&
      (hc.dwFlags & HCF_HIGHCONTRASTON)) {
    COLORREF hl = GetSysColor(COLOR_HIGHLIGHT);
    return {GetSysColor(COLOR_WINDOW), GetSysColor(COLOR_WINDOWTEXT), GetSysColor(COLOR_WINDOWTEXT),
            GetSysColor(COLOR_WINDOWTEXT), hl, GetSysColor(COLOR_HIGHLIGHTTEXT), hl, hl, 0.35f, 1.0f, true};
  }
  bool dark = theme_ == Theme::Dark ||
              (theme_ == Theme::Auto &&
               UserDword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", 1) == 0);
  // AccentColor is ABGR, i.e. a COLORREF in the low 24 bits. Default: Windows blue #0067C0.
  COLORREF accent = UserDword(L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", 0xFFC06700) & 0x00FFFFFF;
  if (dark) {
    COLORREF bar = Mix(accent, RGB(255, 255, 255), 0.35f);  // lighter accent reads better on dark
    return {RGB(43, 43, 43), RGB(242, 242, 242), RGB(160, 160, 160), RGB(68, 68, 68),
            bar, RGB(255, 255, 255), RGB(255, 255, 255), bar, 0.07f, 0.24f, false};
  }
  return {RGB(250, 250, 250), RGB(26, 26, 26), RGB(118, 118, 118), RGB(222, 222, 222),
          accent, RGB(0, 0, 0), RGB(0, 0, 0), accent, 0.05f, 0.14f, false};
}

void CandidateWindow::Draw(ID2D1RenderTarget* rt, const Palette& p) {
  rt->Clear(ColorF(p.bg));
  ID2D1SolidColorBrush* brush = nullptr;
  if (FAILED(rt->CreateSolidColorBrush(ColorF(p.text), &brush))) return;
  const float W = widthDip_, H = heightDip_;
  if (!dwmCorners_ || p.highContrast) {
    brush->SetColor(ColorF(p.border));
    rt->DrawRectangle(D2D1::RectF(0.5f, 0.5f, W - 0.5f, H - 0.5f), brush, 1.0f);
  }
  if (titleH_ > 0) {
    brush->SetColor(ColorF(p.label));
    rt->DrawText(title_.c_str(), static_cast<UINT32>(title_.size()), smallFmt_,
                 D2D1::RectF(kPad, kPad, W - kPad, kPad + titleH_), brush, kColorFont);
  }
  for (size_t i = 0; i < keys_.size(); ++i) {
    const float top = rowsTop_ + rowH_ * static_cast<float>(i);
    const D2D1_RECT_F row = D2D1::RectF(kPad, top, W - kPad, top + rowH_);
    const bool sel = static_cast<int>(i) == selected_;
    if (sel || static_cast<int>(i) == hover_) {
      brush->SetColor(ColorF(sel ? p.sel : p.hover, sel ? p.selAlpha : p.hoverAlpha));
      rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(row.left, row.top + 1, row.right, row.bottom - 1), 4, 4),
                               brush);
    }
    if (sel && !p.highContrast) {  // accent bar at the left of the selected row
      const float half = rowH_ * 0.22f, cy = (row.top + row.bottom) / 2;
      brush->SetColor(ColorF(p.bar));
      rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(row.left + 1, cy - half, row.left + 4, cy + half), 1.5f, 1.5f),
                               brush);
    }
    const float labelLeft = row.left + kInset;
    brush->SetColor(ColorF(sel && p.highContrast ? p.selText : p.label));
    rt->DrawText(keys_[i].c_str(), static_cast<UINT32>(keys_[i].size()), labelFmt_,
                 D2D1::RectF(labelLeft, row.top, labelLeft + labelW_, row.bottom), brush);
    brush->SetColor(ColorF(sel ? p.selText : p.text));
    rt->DrawText(texts_[i].c_str(), static_cast<UINT32>(texts_[i].size()), textFmt_,
                 D2D1::RectF(labelLeft + labelW_ + kGap, row.top, row.right - 2, row.bottom), brush,
                 static_cast<D2D1_DRAW_TEXT_OPTIONS>(kColorFont | D2D1_DRAW_TEXT_OPTIONS_CLIP));
  }
  if (footerH_ > 0) {
    const float top = rowsTop_ + rowH_ * static_cast<float>(keys_.size());
    brush->SetColor(ColorF(p.label));
    rt->DrawText(footer_.c_str(), static_cast<UINT32>(footer_.size()), smallFmt_,
                 D2D1::RectF(kPad, top, W - kPad, top + footerH_), brush);
    // Clickable page arrows at both ends of the footer.
    const float aw = footerH_ * 1.3f;
    const D2D1_RECT_F box[2] = {D2D1::RectF(kPad, top + 1, kPad + aw, top + footerH_ - 1),
                                D2D1::RectF(W - kPad - aw, top + 1, W - kPad, top + footerH_ - 1)};
    for (int k = 0; k < 2; ++k) {
      if (hoverArrow_ == (k == 0 ? -1 : 1)) {
        brush->SetColor(ColorF(p.hover, p.hoverAlpha * 2));
        rt->FillRoundedRectangle(D2D1::RoundedRect(box[k], 4, 4), brush);
      }
      // A chevron drawn as two strokes: < or >.
      const float cx = (box[k].left + box[k].right) / 2, cy = (box[k].top + box[k].bottom) / 2;
      const float h = footerH_ * 0.2f, d = (k == 0 ? -1.0f : 1.0f) * h * 0.55f;
      brush->SetColor(ColorF(p.text));
      rt->DrawLine(D2D1::Point2F(cx - d, cy - h), D2D1::Point2F(cx + d, cy), brush, 1.6f);
      rt->DrawLine(D2D1::Point2F(cx + d, cy), D2D1::Point2F(cx - d, cy + h), brush, 1.6f);
    }
  }
  brush->Release();
}

unsigned CandidateWindow::DpiAt(POINT pt) const {
  // The window's DPI awareness is the host thread's: unaware windows are scaled by Windows,
  // system-aware ones use the system DPI, per-monitor ones the DPI of the caret's monitor.
  using GetCtx = DPI_AWARENESS_CONTEXT(WINAPI*)(HWND);
  using GetAwareness = DPI_AWARENESS(WINAPI*)(DPI_AWARENESS_CONTEXT);
  using GetSystemDpi = UINT(WINAPI*)();
  using GetMonitorDpi = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
  static HMODULE user = GetModuleHandleW(L"user32.dll");
  static GetCtx getCtx = Proc<GetCtx>(user, "GetWindowDpiAwarenessContext");
  static GetAwareness getAwareness = Proc<GetAwareness>(user, "GetAwarenessFromDpiAwarenessContext");
  static GetSystemDpi getSystemDpi = Proc<GetSystemDpi>(user, "GetDpiForSystem");
  if (getCtx && getAwareness && hwnd_) {
    DPI_AWARENESS a = getAwareness(getCtx(hwnd_));
    if (a == DPI_AWARENESS_UNAWARE) return 96;
    if (a == DPI_AWARENESS_PER_MONITOR_AWARE) {
      static GetMonitorDpi getMonitorDpi = Proc<GetMonitorDpi>(SystemLib(L"shcore.dll"), "GetDpiForMonitor");
      UINT x = 96, y = 96;
      if (getMonitorDpi && SUCCEEDED(getMonitorDpi(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), 0 /*MDT_EFFECTIVE_DPI*/, &x, &y)))
        return y;
    }
    if (getSystemDpi) return getSystemDpi();
  }
  HDC dc = GetDC(nullptr);
  unsigned dpi = static_cast<unsigned>(GetDeviceCaps(dc, LOGPIXELSY));
  ReleaseDC(nullptr, dc);
  return dpi ? dpi : 96;
}

void CandidateWindow::Show(const RECT& anchor, const std::vector<std::pair<std::wstring, std::wstring>>& rows,
                           int selected, int page, int pages, const std::wstring& title) {
  if (rows.empty() || !EnsureWindow()) {
    Hide();
    return;
  }
  SetContent(rows, selected, page, pages, title);
  if (!IsWindowVisible(hwnd_)) stickyWidth_ = 0;
  if (!EnsureFactories() || !EnsureFormats()) {
    ShowGdi(anchor);
    return;
  }
  dpi_ = DpiAt(POINT{anchor.left, anchor.bottom});
  LayoutDip();
  stickyWidth_ = widthDip_;
  const int w = static_cast<int>(std::ceil(widthDip_ * dpi_ / 96.0f));
  const int h = static_cast<int>(std::ceil(heightDip_ * dpi_ / 96.0f));
  int x = anchor.left;
  int y = anchor.bottom + MulDiv(2, static_cast<int>(dpi_), 96);
  // Keep the window on the monitor that holds the caret.
  MONITORINFO mi = {sizeof(mi)};
  if (GetMonitorInfoW(MonitorFromPoint(POINT{anchor.left, anchor.bottom}, MONITOR_DEFAULTTONEAREST), &mi)) {
    if (x + w > mi.rcWork.right) x = mi.rcWork.right - w;
    if (x < mi.rcWork.left) x = mi.rcWork.left;
    if (y + h > mi.rcWork.bottom) y = anchor.top - h - MulDiv(2, static_cast<int>(dpi_), 96);  // flip above the caret
  }
  if (dwmCorners_) {
    COLORREF border = CurrentPalette().border;
    DwmSetAttr(hwnd_, kDwmBorderColor, &border, sizeof(border));
  }
  SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  if (rt_) {
    rt_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
    rt_->Resize(D2D1::SizeU(static_cast<UINT32>(w), static_cast<UINT32>(h)));
  }
  InvalidateRect(hwnd_, nullptr, FALSE);
}

void CandidateWindow::Hide() {
  stickyWidth_ = 0;
  if (hwnd_) ShowWindow(hwnd_, SW_HIDE);
}

void CandidateWindow::PaintWindow() {
  PAINTSTRUCT ps;
  HDC dc = BeginPaint(hwnd_, &ps);
  bool drawn = false;
  if (!factoriesFailed_ && d2d_ && textFmt_) {
    RECT rc;
    GetClientRect(hwnd_, &rc);
    const D2D1_SIZE_U size = D2D1::SizeU(static_cast<UINT32>(rc.right), static_cast<UINT32>(rc.bottom));
    if (!rt_) {
      const auto props = D2D1::RenderTargetProperties(
          D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
          static_cast<float>(dpi_), static_cast<float>(dpi_));
      if (FAILED(d2d_->CreateHwndRenderTarget(props, D2D1::HwndRenderTargetProperties(hwnd_, size), &rt_))) rt_ = nullptr;
    }
    if (rt_) {
      rt_->BeginDraw();
      Draw(rt_, CurrentPalette());
      if (rt_->EndDraw() == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) {
        Release(rt_);
        InvalidateRect(hwnd_, nullptr, FALSE);  // draw again with a new target
      }
      drawn = true;
    }
  }
  if (!drawn) PaintGdi(dc);
  EndPaint(hwnd_, &ps);
}

int CandidateWindow::RowAt(int yPx) const {
  if (keys_.empty()) return -1;
  float y;
  float top;
  float rowH;
  if (!factoriesFailed_ && d2d_ && textFmt_) {
    y = yPx * 96.0f / static_cast<float>(dpi_);
    top = rowsTop_;
    rowH = rowH_;
  } else {
    y = static_cast<float>(yPx);
    top = static_cast<float>(1 + (title_.empty() ? 0 : gdiRowH_));
    rowH = static_cast<float>(gdiRowH_);
  }
  if (y < top) return -1;
  const int row = static_cast<int>((y - top) / rowH);
  return row < static_cast<int>(keys_.size()) ? row : -1;
}

int CandidateWindow::FooterAt(int xPx, int yPx) const {
  if (footer_.empty() || !hwnd_) return 0;
  RECT rc;
  GetClientRect(hwnd_, &rc);
  float x = static_cast<float>(xPx), y = static_cast<float>(yPx), w = static_cast<float>(rc.right);
  float top, arrowW;
  if (UsingD2D()) {
    const float scale = 96.0f / static_cast<float>(dpi_);
    x *= scale;
    y *= scale;
    w *= scale;
    top = rowsTop_ + rowH_ * static_cast<float>(keys_.size());
    arrowW = footerH_ * 1.3f + kPad;
  } else {
    top = static_cast<float>(1 + gdiRowH_ * (static_cast<int>(keys_.size()) + (title_.empty() ? 0 : 1)));
    arrowW = w / 3;
  }
  if (y < top) return 0;
  if (x < arrowW) return -1;
  if (x > w - arrowW) return 1;
  return 0;
}

// ---- GDI fallback ----

void CandidateWindow::ShowGdi(const RECT& anchor) {
  HDC screen = GetDC(nullptr);
  const int dpi = GetDeviceCaps(screen, LOGPIXELSY);
  ReleaseDC(nullptr, screen);
  if (!gdiFont_) {
    gdiFont_ = CreateFontW(-MulDiv(fontPt_, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, kFont);
  }
  gdiRowH_ = MulDiv(fontPt_, dpi, 72) * 2 + 2;
  HDC dc = GetDC(hwnd_);
  HGDIOBJ old = SelectObject(dc, gdiFont_);
  int width = MulDiv(fontPt_, dpi, 72) * 5;
  auto measure = [&](const std::wstring& s) {
    SIZE sz = {};
    GetTextExtentPoint32W(dc, s.c_str(), static_cast<int>(s.size()), &sz);
    width = std::max<int>(width, sz.cx);
  };
  for (size_t i = 0; i < keys_.size(); ++i) measure(keys_[i] + L"  " + texts_[i]);
  measure(title_);
  measure(footer_);
  SelectObject(dc, old);
  ReleaseDC(hwnd_, dc);
  const int lines = static_cast<int>(keys_.size()) + (footer_.empty() ? 0 : 1) + (title_.empty() ? 0 : 1);
  const int w = width + 28, h = gdiRowH_ * lines + 2;
  int x = anchor.left, y = anchor.bottom + 2;
  MONITORINFO mi = {sizeof(mi)};
  if (GetMonitorInfoW(MonitorFromPoint(POINT{anchor.left, anchor.bottom}, MONITOR_DEFAULTTONEAREST), &mi)) {
    if (x + w > mi.rcWork.right) x = mi.rcWork.right - w;
    if (x < mi.rcWork.left) x = mi.rcWork.left;
    if (y + h > mi.rcWork.bottom) y = anchor.top - h - 2;
  }
  SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  InvalidateRect(hwnd_, nullptr, FALSE);
}

void CandidateWindow::PaintGdi(HDC target) {
  RECT client;
  GetClientRect(hwnd_, &client);
  // Draw into a memory bitmap first, then copy: no flicker.
  HDC dc = CreateCompatibleDC(target);
  HBITMAP bmp = CreateCompatibleBitmap(target, client.right, client.bottom);
  HGDIOBJ oldBmp = SelectObject(dc, bmp);
  const Palette p = CurrentPalette();
  HBRUSH bg = CreateSolidBrush(p.bg);
  FillRect(dc, &client, bg);
  DeleteObject(bg);
  HBRUSH border = CreateSolidBrush(p.border);
  FrameRect(dc, &client, border);
  DeleteObject(border);
  HGDIOBJ oldFont = SelectObject(dc, gdiFont_);
  SetBkMode(dc, TRANSPARENT);
  int top = 1;
  auto line = [&](const std::wstring& s, COLORREF color, UINT align) {
    RECT r = {8, top, client.right - 8, top + gdiRowH_};
    SetTextColor(dc, color);
    DrawTextW(dc, s.c_str(), static_cast<int>(s.size()), &r, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | align);
    top += gdiRowH_;
  };
  if (!title_.empty()) line(title_, p.label, DT_CENTER);
  for (size_t i = 0; i < keys_.size(); ++i) {
    const bool sel = static_cast<int>(i) == selected_;
    if (sel || static_cast<int>(i) == hover_) {
      RECT r = {1, top, client.right - 1, top + gdiRowH_};
      HBRUSH b = CreateSolidBrush(Blend(p.bg, sel ? p.sel : p.hover, sel ? p.selAlpha : p.hoverAlpha));
      FillRect(dc, &r, b);
      DeleteObject(b);
    }
    line(keys_[i] + L"  " + texts_[i], sel ? p.selText : p.text, DT_LEFT);
  }
  if (!footer_.empty()) line(L"‹     " + footer_ + L"     ›", p.label, DT_CENTER);
  SelectObject(dc, oldFont);
  BitBlt(target, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
  SelectObject(dc, oldBmp);
  DeleteObject(bmp);
  DeleteDC(dc);
}

LRESULT CALLBACK CandidateWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* self = reinterpret_cast<CandidateWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_PAINT:
      if (self) {
        self->PaintWindow();
        return 0;
      }
      break;
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;  // never take the focus away from the application
    case WM_MOUSEMOVE:
      if (self) {
        const int x = static_cast<short>(LOWORD(lp)), y = static_cast<short>(HIWORD(lp));
        int row = self->RowAt(y);
        int arrow = self->FooterAt(x, y);
        if (row != self->hover_ || arrow != self->hoverArrow_) {
          self->hover_ = row;
          self->hoverArrow_ = arrow;
          InvalidateRect(hwnd, nullptr, FALSE);
        }
        TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&tme);
      }
      return 0;
    case WM_MOUSELEAVE:
      if (self && (self->hover_ != -1 || self->hoverArrow_ != 0)) {
        self->hover_ = -1;
        self->hoverArrow_ = 0;
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    case WM_LBUTTONUP:
      if (self) {
        const int x = static_cast<short>(LOWORD(lp)), y = static_cast<short>(HIWORD(lp));
        int row = self->RowAt(y);
        int arrow = self->FooterAt(x, y);
        if (row >= 0 && self->onPick_) {
          self->onPick_(row);
        } else if (arrow != 0 && self->onPage_) {
          self->onPage_(arrow);
        }
      }
      return 0;
    case WM_RBUTTONDOWN:
      return 0;
    case WM_RBUTTONUP:
      if (self && self->onMenu_) {
        int row = self->RowAt(static_cast<short>(HIWORD(lp)));
        if (row >= 0) self->onMenu_(row);
      }
      return 0;  // no system context menu
    case WM_MOUSEWHEEL:
      if (self && self->onPage_ && self->pages_ > 1) {
        // Wheel down = next page. Touchpads send fractions of a notch: add them up.
        self->wheelAccum_ += GET_WHEEL_DELTA_WPARAM(wp);
        while (self->wheelAccum_ >= WHEEL_DELTA) {
          self->wheelAccum_ -= WHEEL_DELTA;
          self->onPage_(-1);
        }
        while (self->wheelAccum_ <= -WHEEL_DELTA) {
          self->wheelAccum_ += WHEEL_DELTA;
          self->onPage_(1);
        }
      }
      return 0;
    case WM_ERASEBKGND:
      return 1;  // everything is painted in WM_PAINT
    case WM_DPICHANGED:
      return 0;  // sizes are recomputed for the caret's monitor on every Show
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

#ifdef ZHUIN_PREVIEW
bool CandidateWindow::RenderToPng(const wchar_t* path, const std::vector<std::pair<std::wstring, std::wstring>>& rows,
                                  int selected, int hover, int page, int pages, const std::wstring& title, unsigned dpi) {
  if (!EnsureFactories() || !EnsureFormats()) return false;
  SetContent(rows, selected, page, pages, title);
  hover_ = hover;
  dpi_ = dpi;
  stickyWidth_ = 0;
  LayoutDip();
  const UINT w = static_cast<UINT>(std::ceil(widthDip_ * dpi / 96.0f));
  const UINT h = static_cast<UINT>(std::ceil(heightDip_ * dpi / 96.0f));
  IWICImagingFactory* wic = nullptr;
  IWICBitmap* bmp = nullptr;
  ID2D1RenderTarget* rt = nullptr;
  IWICStream* stream = nullptr;
  IWICBitmapEncoder* enc = nullptr;
  IWICBitmapFrameEncode* frame = nullptr;
  WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppPBGRA;
  bool ok =
      SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
      SUCCEEDED(wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp)) &&
      SUCCEEDED(d2d_->CreateWicBitmapRenderTarget(
          bmp,
          D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                                       D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                                       static_cast<float>(dpi), static_cast<float>(dpi)),
          &rt));
  if (ok) {
    rt->BeginDraw();
    Draw(rt, CurrentPalette());
    ok = SUCCEEDED(rt->EndDraw());
  }
  ok = ok && SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path, GENERIC_WRITE)) &&
       SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
       SUCCEEDED(enc->Initialize(stream, WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) &&
       SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(w, h)) &&
       SUCCEEDED(frame->SetPixelFormat(&fmt)) && SUCCEEDED(frame->WriteSource(bmp, nullptr)) &&
       SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit());
  Release(frame);
  Release(enc);
  Release(stream);
  Release(rt);
  Release(bmp);
  Release(wic);
  return ok;
}
#endif
