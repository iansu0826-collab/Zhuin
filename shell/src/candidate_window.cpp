#include "candidate_window.h"
#include "globals.h"
#include "trace.h"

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
const wchar_t kZoomClass[] = L"ZhuinCandidateZoom";
bool g_classRegistered = false;
const wchar_t kFont[] = L"Microsoft JhengHei UI";
const wchar_t kUserTag[] = L"自訂";  // mark on the user's own words

// Layout constants, in DIPs.
constexpr float kPad = 4;     // around the cells
constexpr float kInset = 12;  // cell edge -> label (clear of the selection bar)
constexpr float kGap = 6;     // label -> candidate
constexpr float kRight = 14;  // candidate -> cell edge (vertical list)
constexpr float kRightH = 8;  // candidate -> cell edge (horizontal row, grid)

// Kinds and flags of candidates (zhuin_session_candidate_info).
constexpr unsigned kKindMask = 0xff;
constexpr unsigned kUserWord = 0x100;
constexpr unsigned kLearned = 0x200;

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

DWORD UserDword(const wchar_t* key, const wchar_t* name, DWORD fallback) {
  DWORD v = 0, size = sizeof(v);
  if (RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS) return v;
  return fallback;
}

bool Blank(const std::wstring& s) { return s.empty() || s == L" "; }

D2D1_RECT_F ToD2D(float l, float t, float r, float b) { return D2D1::RectF(l, t, r, b); }
}  // namespace

CandidateWindow::~CandidateWindow() {
  Release(rt_);
  Release(zoomRt_);
  ReleaseFormats();
  Release(dwrite_);
  Release(d2d_);
  if (zoom_) DestroyWindow(zoom_);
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
  Release(zoomFmt_);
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
    wc.lpfnWndProc = ZoomProc;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kZoomClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    g_classRegistered = true;
  }
  // Owned by the program's window in immersive mode (Start search): such programs draw in a
  // band above ordinary topmost windows, and an owned window is shown with its owner.
  hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kClass, L"", WS_POPUP, 0, 0, 10, 10,
                          owner_, nullptr, g_hInst, this);
  if (!hwnd_) return false;
  SetWindowLongPtrW(hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
  // Windows 11: rounded corners with a DWM-drawn border. Earlier versions draw our own border.
  dwmCorners_ = SUCCEEDED(DwmSetAttr(hwnd_, kDwmCornerPreference, &kDwmRound, sizeof(kDwmRound)));
  // The enlarged glyph: never takes the mouse (WS_EX_TRANSPARENT) or the focus.
  zoom_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT, kZoomClass, L"",
                          WS_POPUP, 0, 0, 10, 10, owner_, nullptr, g_hInst, this);
  if (zoom_) {
    SetWindowLongPtrW(zoom_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    DwmSetAttr(zoom_, kDwmCornerPreference, &kDwmRound, sizeof(kDwmRound));
  }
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
      !make(size * 0.75f, DWRITE_TEXT_ALIGNMENT_CENTER, &smallFmt_) ||
      !make(size * 2.6f, DWRITE_TEXT_ALIGNMENT_CENTER, &zoomFmt_)) {
    ReleaseFormats();
    return false;
  }
  return true;
}

void CandidateWindow::SetContent(const CandidateList& list) {
  keys_.clear();
  texts_.clear();
  for (const auto& r : list.rows) {
    keys_.push_back(r.first);
    texts_.push_back(r.second);
  }
  infos_ = list.infos;
  infos_.resize(keys_.size(), 0);
  selected_ = list.selected;
  hover_ = -1;
  hoverPart_ = kNone;
  title_ = list.title;
  reading_ = list.reading;
  pages_ = list.pages;
  gridCols_ = list.gridCols;
  pageText_ = (list.pages > 1 || list.gridCols > 0)
                  ? std::to_wstring(list.page + 1) + L" / " + std::to_wstring(std::max(1, list.pages))
                  : std::wstring();
}

std::wstring CandidateWindow::HeaderText() const {
  if (!title_.empty()) return title_;
  return style_.showReading ? reading_ : std::wstring();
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
  const float rowH = std::round(f * 1.75f);
  const float smallH = std::round(f * 1.5f);
  const size_t n = keys_.size();
  const bool grid = gridCols_ > 0;
  const bool horizontal = style_.horizontal && !grid;
  const int mode = grid ? 2 : horizontal ? 1 : 0;
  if (mode != stickyMode_) stickyWidth_ = 0;
  stickyMode_ = mode;

  labelW_ = f * 0.6f;
  for (const auto& k : keys_)
    if (!Blank(k)) labelW_ = std::max(labelW_, MeasureDip(k, labelFmt_));
  tagW_ = style_.markers ? MeasureDip(kUserTag, smallFmt_) + 8 : 0;
  textW_.assign(n, 0);
  markW_.assign(n, 0);
  for (size_t i = 0; i < n; ++i) {
    textW_[i] = MeasureDip(texts_[i], textFmt_);
    if (style_.markers && (infos_[i] & kUserWord)) markW_[i] = tagW_ + 4;
    else if (style_.markers && (infos_[i] & kLearned)) markW_[i] = 10;
  }
  cells_.assign(n, RectF{});
  separators_.clear();
  const std::wstring head = HeaderText();
  const float aw = smallH * 1.3f;  // a page arrow button
  // Only ordinary candidates (no menu title) can be expanded into a grid: they get a chevron.
  const bool expandable = title_.empty();
  const float pageTextW = pageText_.empty() ? 0 : MeasureDip(pageText_, smallFmt_) + (expandable ? 22 : 8);
  const auto kind = [this](size_t i) { return infos_[i] & kKindMask; };
  const auto newGroup = [&](size_t i) { return style_.groups && i > 0 && kind(i) && kind(i - 1) && kind(i) != kind(i - 1); };

  header_ = prev_ = pageBox_ = next_ = RectF{};
  if (horizontal) {
    float x = kPad;
    const float top = kPad;
    if (!head.empty()) {
      const float hw = MeasureDip(head, smallFmt_) + 16;
      header_ = {x, top, x + hw, top + rowH};
      x += hw;
    }
    for (size_t i = 0; i < n; ++i) {
      if (newGroup(i)) {
        separators_.push_back({x + 3, top + rowH * 0.22f, x + 3, top + rowH * 0.78f});
        x += 6;
      }
      const float w = kInset + labelW_ + kGap + textW_[i] + markW_[i] + kRightH;
      cells_[i] = {x, top, x + w, top + rowH};
      x += w;
    }
    if (!pageText_.empty()) {
      prev_ = {x + 4, top, x + 4 + aw, top + rowH};
      pageBox_ = {prev_.right, top, prev_.right + pageTextW, top + rowH};
      next_ = {pageBox_.right, top, pageBox_.right + aw, top + rowH};
      x = next_.right;
    }
    widthDip_ = std::ceil(x + kPad);
    heightDip_ = std::ceil(top + rowH + kPad);
    return;
  }

  // Vertical list or grid: header row, cells, footer row.
  const float headerH = head.empty() ? 0 : smallH;
  const float footerH = pageText_.empty() ? 0 : smallH;
  const float top = kPad + headerH;
  float contentW;
  std::vector<float> colX;
  if (grid) {
    const size_t cols = static_cast<size_t>(gridCols_);
    std::vector<float> colW(cols, 0);
    for (size_t i = 0; i < n; ++i)
      colW[i % cols] = std::max(colW[i % cols], kInset + labelW_ + kGap + std::max(textW_[i] + markW_[i], f) + kRightH);
    float x = kPad;
    for (size_t c = 0; c < cols; ++c) {
      colX.push_back(x);
      x += colW[c];
    }
    contentW = x - kPad;
    for (size_t i = 0; i < n; ++i) {
      const size_t r = i / cols, c = i % cols;
      cells_[i] = {colX[c], top + rowH * static_cast<float>(r), colX[c] + colW[c], top + rowH * static_cast<float>(r + 1)};
    }
  } else {
    float textCol = f * 4;  // at least four characters wide, so short pages are not narrow
    for (size_t i = 0; i < n; ++i) textCol = std::max(textCol, textW_[i] + markW_[i]);
    contentW = kInset + labelW_ + kGap + textCol + kRight;
  }
  float w = kPad + contentW + kPad;
  if (!head.empty()) w = std::max(w, MeasureDip(head, smallFmt_) + 32);
  if (!pageText_.empty()) w = std::max(w, pageTextW + 2 * aw + 2 * kPad + 16);
  widthDip_ = std::ceil(std::max(w, stickyWidth_));
  const float W = widthDip_;
  if (!grid) {
    for (size_t i = 0; i < n; ++i) {
      cells_[i] = {kPad, top + rowH * static_cast<float>(i), W - kPad, top + rowH * static_cast<float>(i + 1)};
      if (newGroup(i)) separators_.push_back({kPad + kInset, cells_[i].top, W - kPad - kInset, cells_[i].top});
    }
  }
  const size_t rows = grid ? (n + static_cast<size_t>(gridCols_) - 1) / static_cast<size_t>(gridCols_) : n;
  if (!head.empty()) header_ = {kPad, kPad, W - kPad, kPad + headerH};
  const float ft = top + rowH * static_cast<float>(rows);
  if (!pageText_.empty()) {
    prev_ = {kPad, ft + 1, kPad + aw, ft + footerH - 1};
    next_ = {W - kPad - aw, ft + 1, W - kPad, ft + footerH - 1};
    pageBox_ = {(W - pageTextW) / 2, ft + 1, (W + pageTextW) / 2, ft + footerH - 1};
  }
  heightDip_ = std::ceil(ft + footerH + kPad);
}

CandidateWindow::Palette CandidateWindow::CurrentPalette() const {
  HIGHCONTRASTW hc = {sizeof(hc), 0, nullptr};
  if (style_.theme == Theme::Auto && SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) &&
      (hc.dwFlags & HCF_HIGHCONTRASTON)) {
    COLORREF hl = GetSysColor(COLOR_HIGHLIGHT);
    return {GetSysColor(COLOR_WINDOW), GetSysColor(COLOR_WINDOWTEXT), GetSysColor(COLOR_WINDOWTEXT),
            GetSysColor(COLOR_WINDOWTEXT), hl, GetSysColor(COLOR_HIGHLIGHTTEXT), hl, hl, 0.35f, 1.0f, true};
  }
  bool dark = style_.theme == Theme::Dark ||
              (style_.theme == Theme::Auto &&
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

void CandidateWindow::Draw(ID2D1RenderTarget* rt, const Palette& p, bool embedded) {
  ID2D1SolidColorBrush* brush = nullptr;
  if (FAILED(rt->CreateSolidColorBrush(ColorF(p.text), &brush))) return;
  const float W = widthDip_, H = heightDip_;
  const bool horizontal = style_.horizontal && gridCols_ == 0;
  if (embedded) {  // inside another window: a rounded panel like the Windows 11 popup
    const auto box = D2D1::RoundedRect(ToD2D(0.5f, 0.5f, W - 0.5f, H - 0.5f), 8, 8);
    brush->SetColor(ColorF(p.bg));
    rt->FillRoundedRectangle(box, brush);
    brush->SetColor(ColorF(p.border));
    rt->DrawRoundedRectangle(box, brush, 1.0f);
  } else {
    rt->Clear(ColorF(p.bg));
    if (!dwmCorners_ || p.highContrast) {
      brush->SetColor(ColorF(p.border));
      rt->DrawRectangle(ToD2D(0.5f, 0.5f, W - 0.5f, H - 0.5f), brush, 1.0f);
    }
  }
  const std::wstring head = HeaderText();
  if (!head.empty()) {
    brush->SetColor(ColorF(p.label));
    rt->DrawText(head.c_str(), static_cast<UINT32>(head.size()), smallFmt_,
                 ToD2D(header_.left, header_.top, header_.right, header_.bottom), brush, kColorFont);
  }
  brush->SetColor(ColorF(p.border));
  for (const Line& l : separators_) rt->DrawLine(D2D1::Point2F(l.x1, l.y1), D2D1::Point2F(l.x2, l.y2), brush, 1.0f);

  for (size_t i = 0; i < cells_.size(); ++i) {
    const RectF& c = cells_[i];
    const bool sel = static_cast<int>(i) == selected_;
    if (sel || static_cast<int>(i) == hover_) {
      brush->SetColor(ColorF(sel ? p.sel : p.hover, sel ? p.selAlpha : p.hoverAlpha));
      rt->FillRoundedRectangle(D2D1::RoundedRect(ToD2D(c.left, c.top + 1, c.right, c.bottom - 1), 4, 4), brush);
    }
    if (sel && !p.highContrast) {
      brush->SetColor(ColorF(p.bar));
      if (horizontal) {  // a short bar under the candidate
        const float cx = (c.left + c.right) / 2, half = std::min(10.0f, (c.right - c.left) * 0.25f);
        rt->FillRoundedRectangle(D2D1::RoundedRect(ToD2D(cx - half, c.bottom - 4, cx + half, c.bottom - 1.5f), 1.5f, 1.5f),
                                 brush);
      } else {  // a bar at the left edge
        const float h = (c.bottom - c.top) * 0.22f, cy = (c.top + c.bottom) / 2;
        rt->FillRoundedRectangle(D2D1::RoundedRect(ToD2D(c.left + 1, cy - h, c.left + 4, cy + h), 1.5f, 1.5f), brush);
      }
    }
    const float labelLeft = c.left + kInset;
    if (!Blank(keys_[i])) {
      brush->SetColor(ColorF(sel && p.highContrast ? p.selText : p.label));
      rt->DrawText(keys_[i].c_str(), static_cast<UINT32>(keys_[i].size()), labelFmt_,
                   ToD2D(labelLeft, c.top, labelLeft + labelW_, c.bottom), brush);
    }
    const float textLeft = labelLeft + labelW_ + kGap;
    brush->SetColor(ColorF(sel ? p.selText : p.text));
    rt->DrawText(texts_[i].c_str(), static_cast<UINT32>(texts_[i].size()), textFmt_,
                 ToD2D(textLeft, c.top, c.right - 2, c.bottom), brush,
                 static_cast<D2D1_DRAW_TEXT_OPTIONS>(kColorFont | D2D1_DRAW_TEXT_OPTIONS_CLIP));
    if (markW_[i] > 0) {
      const float mx = textLeft + textW_[i] + 4, cy = (c.top + c.bottom) / 2;
      if (infos_[i] & kUserWord) {  // a small "自訂" tag
        const float th = (c.bottom - c.top) * 0.5f;
        brush->SetColor(ColorF(p.bar, 0.16f));
        rt->FillRoundedRectangle(D2D1::RoundedRect(ToD2D(mx, cy - th / 2, mx + tagW_, cy + th / 2), 3, 3), brush);
        brush->SetColor(ColorF(p.highContrast ? p.text : p.bar));
        rt->DrawText(kUserTag, 2, smallFmt_, ToD2D(mx, cy - th / 2, mx + tagW_, cy + th / 2), brush);
      } else {  // a dot: picked before
        brush->SetColor(ColorF(p.bar, 0.8f));
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(mx + 3, cy), 2.5f, 2.5f), brush);
      }
    }
  }

  if (!pageText_.empty()) {
    brush->SetColor(ColorF(p.label));
    // Page number, then a small chevron: down = expand into a grid, up = back to the list.
    const RectF& b = pageBox_;
    const bool expandable = title_.empty();
    rt->DrawText(pageText_.c_str(), static_cast<UINT32>(pageText_.size()), smallFmt_,
                 ToD2D(b.left, b.top, b.right - (expandable ? 14 : 0), b.bottom), brush);
    if (expandable) {
      if (hoverPart_ == kPageNumber) {
        brush->SetColor(ColorF(p.hover, p.hoverAlpha * 2));
        rt->FillRoundedRectangle(D2D1::RoundedRect(ToD2D(b.left, b.top, b.right, b.bottom), 4, 4), brush);
      }
      const float cx = b.right - 9, cy = (b.top + b.bottom) / 2, h = 2.5f, up = gridCols_ > 0 ? -1.0f : 1.0f;
      brush->SetColor(ColorF(p.text));
      rt->DrawLine(D2D1::Point2F(cx - h * 1.4f, cy - h * up), D2D1::Point2F(cx, cy + h * up), brush, 1.4f);
      rt->DrawLine(D2D1::Point2F(cx, cy + h * up), D2D1::Point2F(cx + h * 1.4f, cy - h * up), brush, 1.4f);
    }
    // Clickable page arrows (only when there is more than one page).
    if (pages_ > 1) {
      const RectF* box[2] = {&prev_, &next_};
      for (int k = 0; k < 2; ++k) {
        const RectF& r = *box[k];
        if (hoverPart_ == (k == 0 ? kPrev : kNext)) {
          brush->SetColor(ColorF(p.hover, p.hoverAlpha * 2));
          rt->FillRoundedRectangle(D2D1::RoundedRect(ToD2D(r.left, r.top, r.right, r.bottom), 4, 4), brush);
        }
        const float ax = (r.left + r.right) / 2, ay = (r.top + r.bottom) / 2;
        const float ah = (r.bottom - r.top) * 0.2f, d = (k == 0 ? -1.0f : 1.0f) * ah * 0.55f;
        brush->SetColor(ColorF(p.text));
        rt->DrawLine(D2D1::Point2F(ax - d, ay - ah), D2D1::Point2F(ax + d, ay), brush, 1.6f);
        rt->DrawLine(D2D1::Point2F(ax + d, ay), D2D1::Point2F(ax - d, ay + ah), brush, 1.6f);
      }
    }
  }
  brush->Release();
}

void CandidateWindow::DrawZoom(ID2D1RenderTarget* rt, const Palette& p, float w, float h) {
  rt->Clear(ColorF(p.bg));
  ID2D1SolidColorBrush* brush = nullptr;
  if (FAILED(rt->CreateSolidColorBrush(ColorF(p.text), &brush))) return;
  if (!dwmCorners_ || p.highContrast) {
    brush->SetColor(ColorF(p.border));
    rt->DrawRectangle(ToD2D(0.5f, 0.5f, w - 0.5f, h - 0.5f), brush, 1.0f);
  }
  brush->SetColor(ColorF(p.text));
  rt->DrawText(zoomText_.c_str(), static_cast<UINT32>(zoomText_.size()), zoomFmt_, ToD2D(0, 0, w, h), brush,
               kColorFont);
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

void CandidateWindow::SetOwner(HWND owner) {
  if (owner) owner = GetAncestor(owner, GA_ROOT);  // an owner must be a top-level window
  owner_ = owner;  // also for windows created later (EnsureWindow)
  for (HWND w : {hwnd_, zoom_}) {
    if (w && reinterpret_cast<HWND>(GetWindowLongPtrW(w, GWLP_HWNDPARENT)) != owner)
      SetWindowLongPtrW(w, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(owner));
  }
}

void CandidateWindow::Show(const RECT& anchor, const CandidateList& list) {
  if (list.rows.empty() || !EnsureWindow()) {
    Trace(L"window: no window (rows=%zu error=%lu)", list.rows.size(), GetLastError());
    Hide();
    return;
  }
  const bool wasVisible = IsWindowVisible(hwnd_) != FALSE;
  SetContent(list);
  if (!wasVisible) stickyWidth_ = 0;
  if (!EnsureFactories() || !EnsureFormats()) {
    ShowGdi(anchor);
    return;
  }
  dpi_ = DpiAt(POINT{anchor.left, anchor.bottom});
  LayoutDip();
  if (!(style_.horizontal && gridCols_ == 0)) stickyWidth_ = widthDip_;
  const int w = static_cast<int>(std::ceil(widthDip_ * dpi_ / 96.0f));
  const int h = static_cast<int>(std::ceil(heightDip_ * dpi_ / 96.0f));
  int x = anchor.left;
  int y = anchor.bottom + MulDiv(2, static_cast<int>(dpi_), 96);
  // Keep the window on the monitor that holds the caret.
  MONITORINFO mi = {sizeof(mi), {}, {}, 0};
  if (GetMonitorInfoW(MonitorFromPoint(POINT{anchor.left, anchor.bottom}, MONITOR_DEFAULTTONEAREST), &mi)) {
    if (x + w > mi.rcWork.right) x = mi.rcWork.right - w;
    if (x < mi.rcWork.left) x = mi.rcWork.left;
    if (y + h > mi.rcWork.bottom) y = anchor.top - h - MulDiv(2, static_cast<int>(dpi_), 96);  // flip above the caret
  }
  if (dwmCorners_) {
    COLORREF border = CurrentPalette().border;
    DwmSetAttr(hwnd_, kDwmBorderColor, &border, sizeof(border));
    if (zoom_) DwmSetAttr(zoom_, kDwmBorderColor, &border, sizeof(border));
  }
  SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  Trace(L"window %p shown at %d,%d %dx%d visible=%d owner=%p", static_cast<void*>(hwnd_), x, y, w, h, IsWindowVisible(hwnd_) ? 1 : 0,
        static_cast<void*>(GetWindow(hwnd_, GW_OWNER)));
  if (rt_) {
    rt_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
    rt_->Resize(D2D1::SizeU(static_cast<UINT32>(w), static_cast<UINT32>(h)));
  }
  InvalidateRect(hwnd_, nullptr, FALSE);
  UpdateZoom();
}

void CandidateWindow::ShowNotice(const RECT& anchor, const std::wstring& text, bool timed) {
  CandidateList list;
  list.rows.push_back({L" ", text});
  list.selected = -1;
  Show(anchor, list);
  if (hwnd_) {
    if (timed) SetTimer(hwnd_, kNoticeTimer, 1600, nullptr);
    else KillTimer(hwnd_, kNoticeTimer);
  }
}

void CandidateWindow::Hide() {
  if (hwnd_) KillTimer(hwnd_, kNoticeTimer);
  stickyWidth_ = 0;
  hover_ = -1;
  if (zoom_) ShowWindow(zoom_, SW_HIDE);
  if (hwnd_) ShowWindow(hwnd_, SW_HIDE);
}

void CandidateWindow::UpdateZoom() {
  if (!zoom_) return;
  const bool want = style_.zoom && UsingD2D() && hover_ >= 0 && hover_ < static_cast<int>(texts_.size()) &&
                    (infos_[hover_] & kKindMask) != 0 && texts_[hover_].size() <= 8;
  if (!want) {
    ShowWindow(zoom_, SW_HIDE);
    return;
  }
  zoomText_ = texts_[hover_];
  const float f = fontPt_ * 96.0f / 72.0f * 2.6f;
  zoomW_ = std::ceil(std::max(MeasureDip(zoomText_, zoomFmt_), f) + 32);
  zoomH_ = std::ceil(f * 1.5f + 16);
  const int w = static_cast<int>(std::ceil(zoomW_ * dpi_ / 96.0f));
  const int h = static_cast<int>(std::ceil(zoomH_ * dpi_ / 96.0f));
  RECT wr;
  GetWindowRect(hwnd_, &wr);
  const int gap = MulDiv(6, static_cast<int>(dpi_), 96);
  const RectF& c = cells_[hover_];
  int x = wr.right + gap;
  int y = wr.top + static_cast<int>(c.top * dpi_ / 96.0f);
  if (style_.horizontal && gridCols_ == 0) {  // a row: show it below the hovered candidate
    x = wr.left + static_cast<int>(c.left * dpi_ / 96.0f);
    y = wr.bottom + gap;
  }
  MONITORINFO mi = {sizeof(mi), {}, {}, 0};
  if (GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi)) {
    if (x + w > mi.rcWork.right) x = (style_.horizontal && gridCols_ == 0) ? mi.rcWork.right - w : wr.left - gap - w;
    if (y + h > mi.rcWork.bottom) y = (style_.horizontal && gridCols_ == 0) ? wr.top - gap - h : mi.rcWork.bottom - h;
  }
  SetWindowPos(zoom_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  if (zoomRt_) {
    zoomRt_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
    zoomRt_->Resize(D2D1::SizeU(static_cast<UINT32>(w), static_cast<UINT32>(h)));
  }
  InvalidateRect(zoom_, nullptr, FALSE);
}

void CandidateWindow::PaintWindow() {
  PAINTSTRUCT ps;
  HDC dc = BeginPaint(hwnd_, &ps);
  bool drawn = false;
  if (UsingD2D()) {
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

void CandidateWindow::PaintZoom() {
  PAINTSTRUCT ps;
  BeginPaint(zoom_, &ps);
  if (UsingD2D()) {
    RECT rc;
    GetClientRect(zoom_, &rc);
    if (!zoomRt_) {
      const auto props = D2D1::RenderTargetProperties(
          D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
          static_cast<float>(dpi_), static_cast<float>(dpi_));
      const auto size = D2D1::SizeU(static_cast<UINT32>(rc.right), static_cast<UINT32>(rc.bottom));
      if (FAILED(d2d_->CreateHwndRenderTarget(props, D2D1::HwndRenderTargetProperties(zoom_, size), &zoomRt_)))
        zoomRt_ = nullptr;
    }
    if (zoomRt_) {
      zoomRt_->BeginDraw();
      DrawZoom(zoomRt_, CurrentPalette(), zoomW_, zoomH_);
      if (zoomRt_->EndDraw() == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) Release(zoomRt_);
    }
  }
  EndPaint(zoom_, &ps);
}

int CandidateWindow::CellAt(int xPx, int yPx) const {
  if (keys_.empty()) return -1;
  if (!UsingD2D()) {  // GDI: a plain list
    const int top = 1 + (HeaderText().empty() ? 0 : gdiRowH_);
    if (yPx < top) return -1;
    const int row = (yPx - top) / gdiRowH_;
    return row < static_cast<int>(keys_.size()) ? row : -1;
  }
  const float x = xPx * 96.0f / static_cast<float>(dpi_), y = yPx * 96.0f / static_cast<float>(dpi_);
  for (size_t i = 0; i < cells_.size(); ++i)
    if (cells_[i].Contains(x, y)) return static_cast<int>(i);
  return -1;
}

int CandidateWindow::FooterAt(int xPx, int yPx) const {
  if (pageText_.empty() || !hwnd_) return kNone;
  if (!UsingD2D()) {  // GDI: the last line; left third previous, right third next
    RECT rc;
    GetClientRect(hwnd_, &rc);
    const int lines = static_cast<int>(keys_.size()) + (HeaderText().empty() ? 0 : 1);
    if (yPx < 1 + gdiRowH_ * lines) return kNone;
    if (xPx < rc.right / 3) return pages_ > 1 ? kPrev : kNone;
    if (xPx > rc.right * 2 / 3) return pages_ > 1 ? kNext : kNone;
    return kPageNumber;
  }
  const float x = xPx * 96.0f / static_cast<float>(dpi_), y = yPx * 96.0f / static_cast<float>(dpi_);
  if (pages_ > 1 && prev_.Contains(x, y)) return kPrev;
  if (pages_ > 1 && next_.Contains(x, y)) return kNext;
  if (title_.empty() && pageBox_.Contains(x, y)) return kPageNumber;
  return kNone;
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
  measure(HeaderText());
  measure(L"‹     " + pageText_ + L"     ›");
  SelectObject(dc, old);
  ReleaseDC(hwnd_, dc);
  const int lines =
      static_cast<int>(keys_.size()) + (pageText_.empty() ? 0 : 1) + (HeaderText().empty() ? 0 : 1);
  const int w = width + 28, h = gdiRowH_ * lines + 2;
  int x = anchor.left, y = anchor.bottom + 2;
  MONITORINFO mi = {sizeof(mi), {}, {}, 0};
  if (GetMonitorInfoW(MonitorFromPoint(POINT{anchor.left, anchor.bottom}, MONITOR_DEFAULTTONEAREST), &mi)) {
    if (x + w > mi.rcWork.right) x = mi.rcWork.right - w;
    if (x < mi.rcWork.left) x = mi.rcWork.left;
    if (y + h > mi.rcWork.bottom) y = anchor.top - h - 2;
  }
  SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  Trace(L"window %p shown at %d,%d %dx%d visible=%d owner=%p", static_cast<void*>(hwnd_), x, y, w, h, IsWindowVisible(hwnd_) ? 1 : 0,
        static_cast<void*>(GetWindow(hwnd_, GW_OWNER)));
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
  if (!HeaderText().empty()) line(HeaderText(), p.label, DT_CENTER);
  for (size_t i = 0; i < keys_.size(); ++i) {
    const bool sel = static_cast<int>(i) == selected_;
    if (sel || static_cast<int>(i) == hover_) {
      RECT r = {1, top, client.right - 1, top + gdiRowH_};
      HBRUSH b = CreateSolidBrush(Mix(p.bg, sel ? p.sel : p.hover, sel ? p.selAlpha : p.hoverAlpha));
      FillRect(dc, &r, b);
      DeleteObject(b);
    }
    line((Blank(keys_[i]) ? L" " : keys_[i]) + L"  " + texts_[i], sel ? p.selText : p.text, DT_LEFT);
  }
  if (!pageText_.empty()) line(L"‹     " + pageText_ + L"     ›", p.label, DT_CENTER);
  SelectObject(dc, oldFont);
  BitBlt(target, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
  SelectObject(dc, oldBmp);
  DeleteObject(bmp);
  DeleteDC(dc);
}

LRESULT CALLBACK CandidateWindow::ZoomProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* self = reinterpret_cast<CandidateWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_PAINT:
      if (self) {
        self->PaintZoom();
        return 0;
      }
      break;
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
    case WM_NCHITTEST:
      return HTTRANSPARENT;
    case WM_ERASEBKGND:
      return 1;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK CandidateWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* self = reinterpret_cast<CandidateWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_TIMER:
      if (wp == kNoticeTimer && self) {
        self->Hide();  // the notice has been shown long enough
        return 0;
      }
      break;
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
        const int cell = self->CellAt(x, y), part = self->FooterAt(x, y);
        if (cell != self->hover_ || part != self->hoverPart_) {
          const bool cellChanged = cell != self->hover_;
          self->hover_ = cell;
          self->hoverPart_ = part;
          InvalidateRect(hwnd, nullptr, FALSE);
          if (cellChanged) self->UpdateZoom();
        }
        TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&tme);
      }
      return 0;
    case WM_MOUSELEAVE:
      if (self && (self->hover_ != -1 || self->hoverPart_ != kNone)) {
        self->hover_ = -1;
        self->hoverPart_ = kNone;
        InvalidateRect(hwnd, nullptr, FALSE);
        self->UpdateZoom();
      }
      return 0;
    case WM_LBUTTONUP:
      if (self) {
        const int x = static_cast<short>(LOWORD(lp)), y = static_cast<short>(HIWORD(lp));
        const int cell = self->CellAt(x, y), part = self->FooterAt(x, y);
        if (cell >= 0 && self->onPick_) {
          self->onPick_(cell);
        } else if ((part == kPrev || part == kNext) && self->onPage_) {
          self->onPage_(part);
        } else if (part == kPageNumber && self->onExpand_) {
          self->onExpand_();
        }
      }
      return 0;
    case WM_RBUTTONDOWN:
      return 0;
    case WM_RBUTTONUP:
      if (self && self->onMenu_) {
        const int cell = self->CellAt(static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp)));
        if (cell >= 0) self->onMenu_(cell);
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

void CandidateWindow::DrawSample(ID2D1RenderTarget* rt, const CandidateList& list, float x, float y, float* w,
                                 float* h) {
  if (w) *w = 0;
  if (h) *h = 0;
  if (!EnsureFactories() || !EnsureFormats()) return;
  SetContent(list);
  stickyWidth_ = 0;
  LayoutDip();
  if (w) *w = widthDip_;
  if (h) *h = heightDip_;
  if (!rt) return;
  D2D1_MATRIX_3X2_F old;
  rt->GetTransform(&old);
  rt->SetTransform(D2D1::Matrix3x2F::Translation(x, y) * old);
  Draw(rt, CurrentPalette(), true);
  rt->SetTransform(old);
}

#ifdef ZHUIN_PREVIEW
namespace {
// Draw with `draw` into a w x h PNG at `dpi`.
template <class F>
bool WritePng(ID2D1Factory* d2d, const wchar_t* path, UINT w, UINT h, unsigned dpi, F draw) {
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
      SUCCEEDED(d2d->CreateWicBitmapRenderTarget(
          bmp,
          D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                                       D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                                       static_cast<float>(dpi), static_cast<float>(dpi)),
          &rt));
  if (ok) {
    rt->BeginDraw();
    draw(rt);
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
}  // namespace

bool CandidateWindow::RenderToPng(const wchar_t* path, const CandidateList& list, int hover, unsigned dpi) {
  if (!EnsureFactories() || !EnsureFormats()) return false;
  SetContent(list);
  hover_ = hover;
  dpi_ = dpi;
  stickyWidth_ = 0;
  LayoutDip();
  const UINT w = static_cast<UINT>(std::ceil(widthDip_ * dpi / 96.0f));
  const UINT h = static_cast<UINT>(std::ceil(heightDip_ * dpi / 96.0f));
  const Palette p = CurrentPalette();
  return WritePng(d2d_, path, w, h, dpi, [&](ID2D1RenderTarget* rt) { Draw(rt, p); });
}

bool CandidateWindow::RenderZoomToPng(const wchar_t* path, const std::wstring& text, unsigned dpi) {
  if (!EnsureFactories() || !EnsureFormats()) return false;
  zoomText_ = text;
  const float f = fontPt_ * 96.0f / 72.0f * 2.6f;
  zoomW_ = std::ceil(std::max(MeasureDip(zoomText_, zoomFmt_), f) + 32);
  zoomH_ = std::ceil(f * 1.5f + 16);
  const Palette p = CurrentPalette();
  return WritePng(d2d_, path, static_cast<UINT>(std::ceil(zoomW_ * dpi / 96.0f)),
                  static_cast<UINT>(std::ceil(zoomH_ * dpi / 96.0f)), dpi,
                  [&](ID2D1RenderTarget* rt) { DrawZoom(rt, p, zoomW_, zoomH_); });
}
#endif
