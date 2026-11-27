#include "candidate_window.h"
#include "globals.h"
#include "trace.h"

#include <d2d1.h>
#include <dwrite.h>

#include <algorithm>
#include <cmath>
#include <iterator>

#ifdef ZHUIN_PREVIEW
#include <ole2.h>
#include <wincodec.h>
#endif

namespace {
const wchar_t kClass[] = L"ZhuinCandidateWindow";
const wchar_t kZoomClass[] = L"ZhuinCandidateZoom";
bool g_classRegistered = false;
const wchar_t kLabelFont[] = L"Segoe UI";  // select keys and page numbers: even-width digits
const wchar_t kUserTag[] = L"自訂";        // mark on the user's own words

// Layout constants, in DIPs.
constexpr float kPad = 4;     // around the cells
constexpr float kInset = 12;  // cell edge -> label (clear of the selection bar)
constexpr float kGap = 6;     // label -> candidate
constexpr float kRight = 14;  // candidate -> cell edge (vertical list)
constexpr float kRightH = 8;  // candidate -> cell edge (horizontal row, grid)
constexpr float kRadius = 5;  // highlight corners

// Animations, in milliseconds.
constexpr double kOpenMs = 170, kHighlightMs = 130, kPageMs = 190, kZoomMs = 130;

// Kinds and flags of candidates (zhuin_session_candidate_info).
constexpr unsigned kKindMask = 0xff;
constexpr unsigned kKindEmoji = 3;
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

// DwmSetWindowAttribute / DwmExtendFrameIntoClientArea, loaded on demand (fail on systems without them).
HRESULT DwmSetAttr(HWND hwnd, DWORD attr, const void* value, DWORD size) {
  using Fn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
  static Fn fn = Proc<Fn>(SystemLib(L"dwmapi.dll"), "DwmSetWindowAttribute");
  return fn ? fn(hwnd, attr, value, size) : E_NOTIMPL;
}
struct Margins {
  int left, right, top, bottom;
};
HRESULT DwmExtend(HWND hwnd, const Margins& m) {
  using Fn = HRESULT(WINAPI*)(HWND, const Margins*);
  static Fn fn = Proc<Fn>(SystemLib(L"dwmapi.dll"), "DwmExtendFrameIntoClientArea");
  return fn ? fn(hwnd, &m) : E_NOTIMPL;
}
// Acrylic blur behind a window (user32 SetWindowCompositionAttribute, WCA_ACCENT_POLICY). Unlike the
// DWM system backdrop, it is drawn while the window is inactive: the candidate window never is.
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
bool SetAccent(HWND hwnd, int state, DWORD color) {
  using Fn = BOOL(WINAPI*)(HWND, CompositionData*);
  static Fn fn = Proc<Fn>(GetModuleHandleW(L"user32.dll"), "SetWindowCompositionAttribute");
  if (!fn) return false;
  AccentPolicy a = {state, 0, color, 0};
  CompositionData d = {19 /*WCA_ACCENT_POLICY*/, &a, sizeof(a)};
  return fn(hwnd, &d) != FALSE;
}
constexpr int kAccentDisabled = 0, kAccentAcrylic = 4;  // ACCENT_DISABLED, ACCENT_ENABLE_ACRYLICBLURBEHIND
constexpr DWORD kDwmDarkMode = 20;          // DWMWA_USE_IMMERSIVE_DARK_MODE
constexpr DWORD kDwmCornerPreference = 33;  // DWMWA_WINDOW_CORNER_PREFERENCE (Windows 11)
constexpr DWORD kDwmBorderColor = 34;       // DWMWA_BORDER_COLOR (Windows 11)
constexpr DWORD kDwmBackdrop = 38;          // DWMWA_SYSTEMBACKDROP_TYPE (Windows 11 22H2)
constexpr int kDwmRound = 2;                // DWMWCP_ROUND
constexpr int kBackdropNone = 1;  // DWMSBT_NONE: no system backdrop (the accent blur is used instead)

DWORD WindowsBuild() {
  static DWORD build = [] {
    OSVERSIONINFOW os = {sizeof(os), 0, 0, 0, 0, {}};
    using Fn = LONG(WINAPI*)(OSVERSIONINFOW*);
    auto fn = Proc<Fn>(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    return fn && fn(&os) == 0 ? os.dwBuildNumber : 0ul;
  }();
  return build;
}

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

double NowMs() {
  static LARGE_INTEGER freq = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return f;
  }();
  LARGE_INTEGER c;
  QueryPerformanceCounter(&c);
  return static_cast<double>(c.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart);
}
// 0..1 since `start` (0 = not running: done).
float Progress(double start, double ms) {
  if (start <= 0) return 1;
  return static_cast<float>(std::clamp((NowMs() - start) / ms, 0.0, 1.0));
}
float EaseOut(float t) { return 1 - (1 - t) * (1 - t) * (1 - t); }
int Lerp(int a, int b, float t) { return a + static_cast<int>(std::lround((b - a) * t)); }

// The palettes besides the Windows look: background, text, secondary text, border, accent.
struct PresetDef {
  COLORREF bg, text, label, border, accent;
  bool dark;
};
const PresetDef kPresets[] = {
    {RGB(250, 250, 250), RGB(26, 26, 26), RGB(118, 118, 118), RGB(222, 222, 222), RGB(0, 103, 192), false},  // (Windows)
    {RGB(247, 241, 230), RGB(47, 38, 25), RGB(140, 124, 99), RGB(214, 200, 174), RGB(160, 86, 28), false},   // paper
    {RGB(16, 37, 54), RGB(226, 238, 248), RGB(134, 163, 188), RGB(38, 71, 100), RGB(60, 207, 198), true},     // deep sea
    {RGB(255, 255, 255), RGB(20, 20, 20), RGB(111, 111, 111), RGB(224, 224, 224), RGB(214, 51, 108), false},  // vivid
};

bool HighContrastOn() {
  HIGHCONTRASTW hc = {sizeof(hc), 0, nullptr};
  return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON);
}
}  // namespace

bool CandidateWindow::Preset(int palette, PresetColors* out) {
  if (palette <= 0 || palette >= static_cast<int>(std::size(kPresets))) return false;
  const auto& p = kPresets[palette];
  *out = {p.bg, p.text, p.label, p.border, p.accent, p.dark};
  return true;
}

COLORREF CandidateWindow::SystemAccent() {
  // AccentColor is ABGR, i.e. a COLORREF in the low 24 bits. Default: Windows blue #0067C0.
  return UserDword(L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", 0xFFC06700) & 0x00FFFFFF;
}

CandidateWindow::~CandidateWindow() {
  ReleaseTarget();
  ReleaseZoomTarget();
  ReleaseFormats();
  Release(dwrite_);
  Release(d2d_);
  if (zoom_ && IsWindow(zoom_)) DestroyWindow(zoom_);
  if (hwnd_ && IsWindow(hwnd_)) DestroyWindow(hwnd_);
  if (gdiFont_) DeleteObject(gdiFont_);
}

void CandidateWindow::ReleaseTarget() {
  Release(brush_);
  Release(rt_);
  rtW_ = rtH_ = 0;
  rtDpi_ = 0;
}

void CandidateWindow::ReleaseZoomTarget() {
  Release(zoomBrush_);
  Release(zoomRt_);
  zoomRtW_ = zoomRtH_ = 0;
  zoomRtDpi_ = 0;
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

void CandidateWindow::SetStyle(const Style& s) {
  const bool fonts = s.font != style_.font || s.readingFont != style_.readingFont;
  style_ = s;
  paletteValid_ = false;
  if (fonts) {
    ReleaseFormats();
    if (gdiFont_) {
      DeleteObject(gdiFont_);
      gdiFont_ = nullptr;
    }
  }
}

void CandidateWindow::ReleaseFormats() {
  Release(textFmt_);
  Release(boldFmt_);
  Release(labelFmt_);
  Release(smallFmt_);
  Release(readingFmt_);
  Release(zoomFmt_);
}

bool CandidateWindow::EnsureWindow() {
  if (hwnd_ && IsWindow(hwnd_)) return true;
  if (hwnd_) {
    ReleaseTarget();
    hwnd_ = nullptr;
    backdropStateValid_ = false;
  }
  if (zoom_ && !IsWindow(zoom_)) {
    ReleaseZoomTarget();
    zoom_ = nullptr;
    zoomBackdropStateValid_ = false;
  }
  if (!g_classRegistered) {
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    // Windows 11 draws a shadow that follows the rounded corners (see ApplyBackdrop); earlier
    // versions get the classic square drop shadow.
    wc.style = WindowsBuild() >= 22000 ? 0 : CS_DROPSHADOW;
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
  if (!zoom_) {
    zoom_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT, kZoomClass, L"",
                            WS_POPUP, 0, 0, 10, 10, owner_, nullptr, g_hInst, this);
    if (zoom_) {
      SetWindowLongPtrW(zoom_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
      DwmSetAttr(zoom_, kDwmCornerPreference, &kDwmRound, sizeof(kDwmRound));
    }
  }
  return true;
}

bool CandidateWindow::EnsureFactories() {
  if (d2d_ && dwrite_) return true;
  if (factoriesFailed_) return false;
  using D2DCreate = HRESULT(WINAPI*)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS*, void**);
  using DWCreate = HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
  static D2DCreate d2create = Proc<D2DCreate>(SystemLib(L"d2d1.dll"), "D2D1CreateFactory");
  static DWCreate dwcreate = Proc<DWCreate>(SystemLib(L"dwrite.dll"), "DWriteCreateFactory");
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
  const wchar_t* font = style_.font.empty() ? L"Microsoft JhengHei UI" : style_.font.c_str();
  const wchar_t* reading = style_.readingFont.empty() ? font : style_.readingFont.c_str();
  constexpr auto lead = DWRITE_TEXT_ALIGNMENT_LEADING, center = DWRITE_TEXT_ALIGNMENT_CENTER;
  if (!make(font, size, DWRITE_FONT_WEIGHT_NORMAL, lead, &textFmt_) ||
      !make(font, size, DWRITE_FONT_WEIGHT_SEMI_BOLD, lead, &boldFmt_) ||
      !make(kLabelFont, size * 0.74f, DWRITE_FONT_WEIGHT_NORMAL, center, &labelFmt_) ||
      !make(font, size * 0.75f, DWRITE_FONT_WEIGHT_NORMAL, center, &smallFmt_) ||
      !make(reading, size * 0.8f, DWRITE_FONT_WEIGHT_NORMAL, center, &readingFmt_) ||
      !make(font, size * 2.4f, DWRITE_FONT_WEIGHT_NORMAL, center, &zoomFmt_)) {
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
  page_ = list.page;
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

bool CandidateWindow::IsFirstChoice(size_t i) const {
  if (i != 0 || page_ != 0 || !title_.empty() || gridCols_ > 0 || i >= infos_.size() || Blank(keys_[i])) return false;
  const unsigned kind = infos_[i] & kKindMask;
  return kind == 1 || kind == 2;  // a word or a character
}

bool CandidateWindow::Animate() const {
  BOOL on = TRUE;
  SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
  return style_.animations && on;
}

bool CandidateWindow::WantBackdrop() const {
  return style_.acrylic && dwmCorners_ && !HighContrastOn();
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
  const float rowFactor = style_.density == 1 ? 1.5f : style_.density == 2 ? 2.05f : 1.75f;
  const float rowH = std::round(f * rowFactor);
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
  tagW_ = style_.markers ? MeasureDip(kUserTag, smallFmt_) + 12 : 0;
  textW_.assign(n, 0);
  markW_.assign(n, 0);
  for (size_t i = 0; i < n; ++i) {
    textW_[i] = MeasureDip(texts_[i], IsFirstChoice(i) ? boldFmt_ : textFmt_);
    if (style_.markers && (infos_[i] & kUserWord)) markW_[i] = tagW_ + 6;
    else if (style_.markers && (infos_[i] & kLearned)) markW_[i] = 12;
  }
  cells_.assign(n, RectF{});
  separators_.clear();
  dots_.clear();
  const std::wstring head = HeaderText();
  const bool readingTag = title_.empty() && !head.empty();
  headerTagW_ = readingTag ? MeasureDip(head, readingFmt_) + 18 : 0;
  const float aw = std::round(smallH * 1.25f);  // a page arrow button
  // Only ordinary candidates (no menu title) can be expanded into a grid: they get a chevron.
  const bool expandable = title_.empty();
  const float pageTextW = pageText_.empty() ? 0 : MeasureDip(pageText_, labelFmt_) + (expandable ? 20 : 8);
  const auto kind = [this](size_t i) { return infos_[i] & kKindMask; };
  const auto emoji = [&](size_t i) { return kind(i) == kKindEmoji; };
  // Emoji that take no select key (and words around them) are laid out apart: in a strip under
  // the words (vertical list) or on a second row (horizontal row).
  size_t emojiCount = 0, keyedEmoji = 0;
  for (size_t i = 0; i < n; ++i)
    if (emoji(i)) {
      ++emojiCount;
      if (!Blank(keys_[i])) ++keyedEmoji;
    }
  const bool apart = !grid && title_.empty() && emojiCount > 0 && emojiCount < n;
  const bool strip = apart && !horizontal && emojiCount >= 2 && keyedEmoji == 0;
  const bool secondRow = apart && horizontal && keyedEmoji == 0;  // (numbered emoji keep their place)
  const float groupGap = style_.groups ? 6.0f : 0.0f;
  const auto cellW = [&](size_t i, bool compact, float right) {
    if (compact) return std::max(rowH, textW_[i] + 16);  // no select key: just the glyph
    return kInset + labelW_ + kGap + textW_[i] + markW_[i] + right;
  };

  header_ = prev_ = pageBox_ = next_ = body_ = RectF{};
  if (horizontal) {
    float x = kPad;
    const float top = kPad;
    if (!head.empty()) {
      const float hw = readingTag ? MeasureDip(head, readingFmt_) + 26 : MeasureDip(head, smallFmt_) + 16;
      header_ = {x, top, x + hw, top + rowH};
      x += hw;
    }
    const float rowLeft = x;
    int prev = -1;
    for (size_t i = 0; i < n; ++i) {
      if (secondRow && emoji(i)) continue;
      if (style_.groups && prev >= 0 && kind(i) && kind(prev) && kind(i) != kind(prev)) {
        separators_.push_back({x + 4, top + rowH * 0.25f, x + 4, top + rowH * 0.75f});
        x += 8;
      }
      const float w = cellW(i, Blank(keys_[i]), kRightH);
      cells_[i] = {x, top, x + w, top + rowH};
      x += w;
      prev = static_cast<int>(i);
    }
    if (!pageText_.empty()) {
      prev_ = {x + 4, top, x + 4 + aw, top + rowH};
      pageBox_ = {prev_.right, top, prev_.right + pageTextW, top + rowH};
      next_ = {pageBox_.right, top, pageBox_.right + aw, top + rowH};
      x = next_.right;
    }
    float right = x, bottom = top + rowH;
    if (secondRow) {  // emoji under the words
      const float y = bottom + 3;
      float ex = rowLeft;
      for (size_t i = 0; i < n; ++i) {
        if (!emoji(i)) continue;
        const float w = cellW(i, Blank(keys_[i]), kRightH);
        cells_[i] = {ex, y, ex + w, y + rowH};
        ex += w;
      }
      right = std::max(right, ex);
      separators_.push_back({rowLeft + 6, bottom + 1.5f, right - 6, bottom + 1.5f});
      bottom = y + rowH;
    }
    body_ = {rowLeft, top, right, bottom};
    widthDip_ = std::ceil(right + kPad);
    heightDip_ = std::ceil(bottom + kPad);
    return;
  }

  // Vertical list or grid: header row, cells, footer row.
  const float headerH = head.empty() ? 0 : readingTag ? smallH + 4 : smallH;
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
    float stripW = 12;
    for (size_t i = 0; i < n; ++i) {
      if (strip && emoji(i)) stripW += cellW(i, true, 0) + 2;
      else textCol = std::max(textCol, textW_[i] + markW_[i]);
    }
    contentW = std::max(kInset + labelW_ + kGap + textCol + kRight, stripW);
  }
  const float footerH = pageText_.empty() ? 0 : smallH + 6;
  const bool dots = !pageText_.empty() && pages_ > 1 && pages_ <= 12;
  float w = kPad + contentW + kPad;
  if (!head.empty()) w = std::max(w, (readingTag ? MeasureDip(head, readingFmt_) + 40 : MeasureDip(head, smallFmt_) + 32));
  if (!pageText_.empty()) w = std::max(w, pageTextW + 2 * aw + 2 * kPad + (dots ? 12.0f * static_cast<float>(pages_) + 20 : 16));
  widthDip_ = std::ceil(std::max(w, stickyWidth_));
  const float W = widthDip_;
  float bottom = top;
  if (grid) {
    const size_t rows = (n + static_cast<size_t>(gridCols_) - 1) / static_cast<size_t>(gridCols_);
    bottom = top + rowH * static_cast<float>(rows);
  } else {
    float y = top;
    int prev = -1;
    bool stripDone = false;
    for (size_t i = 0; i < n; ++i) {
      if (strip && emoji(i)) {
        if (stripDone) continue;
        if (prev >= 0 && style_.groups) {
          y += groupGap / 2;
          separators_.push_back({kPad + 10, y, W - kPad - 10, y});
          y += groupGap / 2;
        }
        float x = kPad + 6;
        for (size_t j = i; j < n; ++j) {
          if (!emoji(j)) continue;
          const float cw = cellW(j, true, 0);
          cells_[j] = {x, y, x + cw, y + rowH};
          x += cw + 2;
        }
        y += rowH;
        stripDone = true;
        prev = static_cast<int>(i);
        continue;
      }
      if (style_.groups && prev >= 0 && kind(i) && kind(prev) && kind(i) != kind(prev)) {
        y += groupGap / 2;
        separators_.push_back({kPad + 10, y, W - kPad - 10, y});
        y += groupGap / 2;
      }
      cells_[i] = {kPad, y, W - kPad, y + rowH};
      y += rowH;
      prev = static_cast<int>(i);
    }
    bottom = y;
  }
  if (!head.empty()) header_ = {kPad, kPad, W - kPad, kPad + headerH};
  body_ = {kPad, top, W - kPad, bottom};
  const float ft = bottom + 2;
  if (!pageText_.empty()) {
    prev_ = {kPad, ft + 2, kPad + aw, ft + footerH - 1};
    next_ = {W - kPad - aw, ft + 2, W - kPad, ft + footerH - 1};
    if (dots) {
      pageBox_ = {next_.left - pageTextW, ft + 2, next_.left, ft + footerH - 1};
      const float dw = 12, total = dw * static_cast<float>(pages_);
      float dx = std::round((prev_.right + pageBox_.left - total) / 2);
      for (int i = 0; i < pages_; ++i, dx += dw) dots_.push_back({dx, ft + 2, dx + dw, ft + footerH - 1});
    } else {
      pageBox_ = {(W - pageTextW) / 2, ft + 2, (W + pageTextW) / 2, ft + footerH - 1};
    }
  }
  heightDip_ = std::ceil(ft + footerH + kPad);
}

const CandidateWindow::Palette& CandidateWindow::CurrentPalette() const {
  if (paletteValid_) return palette_;
  if (HighContrastOn()) {
    COLORREF hl = GetSysColor(COLOR_HIGHLIGHT), text = GetSysColor(COLOR_WINDOWTEXT);
    palette_ = {GetSysColor(COLOR_WINDOW), text, text, text, hl, GetSysColor(COLOR_HIGHLIGHTTEXT), hl, hl, 0.35f, 1.0f, true,
                text, text, false};
    paletteValid_ = true;
    return palette_;
  }
  PresetDef pr = kPresets[0];
  if (style_.palette > 0 && style_.palette < static_cast<int>(std::size(kPresets))) {
    pr = kPresets[style_.palette];
  } else {
    const bool dark = style_.theme == Theme::Dark ||
                      (style_.theme == Theme::Auto &&
                       UserDword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", 1) == 0);
    if (dark) pr = {RGB(43, 43, 43), RGB(242, 242, 242), RGB(160, 160, 160), RGB(68, 68, 68), 0, true};
    pr.accent = SystemAccent();
  }
  COLORREF accent = style_.accent != CLR_INVALID ? style_.accent : pr.accent;
  if (style_.accentShade != 0) {  // lighter or darker, as chosen in the settings
    const float k = std::min(std::abs(style_.accentShade), 100) / 100.0f;
    accent = Mix(accent, style_.accentShade > 0 ? RGB(255, 255, 255) : RGB(0, 0, 0), k);
  }
  if (pr.dark) accent = Mix(accent, RGB(255, 255, 255), style_.palette > 0 ? 0.1f : 0.35f);  // lighter reads better on dark
  palette_ = {pr.bg, pr.text, pr.label, pr.border, accent, pr.text, pr.text, accent,
              pr.dark ? 0.08f : 0.05f, pr.dark ? 0.26f : 0.15f, false,
              Mix(pr.text, pr.bg, 0.55f), Mix(pr.border, pr.bg, 0.35f), pr.dark};
  paletteValid_ = true;
  return palette_;
}

CandidateWindow::RectF CandidateWindow::HighlightRect() const {
  if (selected_ < 0 || selected_ >= static_cast<int>(cells_.size())) return {};
  RectF to = cells_[selected_];
  to.top += 1;
  to.bottom -= 1;
  const float t = Progress(hlStart_, kHighlightMs);
  if (t >= 1 || hlFrom_.Empty()) return to;
  const float e = EaseOut(t);
  auto lerp = [e](float a, float b) { return a + (b - a) * e; };
  return {lerp(hlFrom_.left, to.left), lerp(hlFrom_.top, to.top), lerp(hlFrom_.right, to.right), lerp(hlFrom_.bottom, to.bottom)};
}

void CandidateWindow::Draw(ID2D1RenderTarget* rt, const Palette& p, bool embedded) {
  ID2D1SolidColorBrush* brush = nullptr;
  bool ownBrush = false;
  if (rt == rt_) {
    if (!brush_ && FAILED(rt->CreateSolidColorBrush(ColorF(p.text), &brush_))) return;
    brush = brush_;
  } else {
    if (FAILED(rt->CreateSolidColorBrush(ColorF(p.text), &brush))) return;
    ownBrush = true;
  }
  const float W = widthDip_, H = heightDip_;
  const bool horizontal = style_.horizontal && gridCols_ == 0;
  if (embedded) {  // inside another window: a rounded panel like the Windows 11 popup
    const auto box = D2D1::RoundedRect(ToD2D(0.5f, 0.5f, W - 0.5f, H - 0.5f), 8, 8);
    brush->SetColor(ColorF(p.bg));
    rt->FillRoundedRectangle(box, brush);
    brush->SetColor(ColorF(p.border));
    rt->DrawRoundedRectangle(box, brush, 1.0f);
  } else if (backdrop_) {  // acrylic shows through
    rt->Clear(ColorF(p.bg, std::clamp(style_.opacity, 30, 100) / 100.0f));
  } else {
    rt->Clear(ColorF(p.bg));
    if (!dwmCorners_ || p.highContrast) {
      brush->SetColor(ColorF(p.border));
      rt->DrawRectangle(ToD2D(0.5f, 0.5f, W - 0.5f, H - 0.5f), brush, 1.0f);
    }
  }
  const std::wstring head = HeaderText();
  if (!head.empty()) {
    if (title_.empty() && !p.highContrast) {  // the reading, as a tag
      const float tw = headerTagW_;
      const float ph = std::min(header_.bottom - header_.top - 6, fontPt_ * 96.0f / 72.0f * 1.35f);
      const float cy = (header_.top + header_.bottom) / 2 + (horizontal ? 0 : 1);
      const float left = horizontal ? header_.left + 4 : header_.left + 6;
      const auto tag = ToD2D(left, cy - ph / 2, left + tw, cy + ph / 2);
      brush->SetColor(ColorF(p.bar, p.dark ? 0.22f : 0.12f));
      rt->FillRoundedRectangle(D2D1::RoundedRect(tag, ph / 2, ph / 2), brush);
      brush->SetColor(ColorF(p.bar));
      rt->DrawText(head.c_str(), static_cast<UINT32>(head.size()), readingFmt_, tag, brush, kColorFont);
    } else {
      brush->SetColor(ColorF(p.label));
      rt->DrawText(head.c_str(), static_cast<UINT32>(head.size()), p.highContrast && title_.empty() ? readingFmt_ : smallFmt_,
                   ToD2D(header_.left, header_.top, header_.right, header_.bottom), brush, kColorFont);
    }
  }

  // The cells, faded and shifted while a new page slides in.
  const float a = contentAlpha_;
  D2D1_MATRIX_3X2_F base;
  rt->GetTransform(&base);
  if (contentShift_ != 0) {
    rt->PushAxisAlignedClip(ToD2D(body_.left - 2, body_.top - 2, body_.right + 2, body_.bottom + 2), D2D1_ANTIALIAS_MODE_ALIASED);
    rt->SetTransform(D2D1::Matrix3x2F::Translation(contentShift_, 0) * base);
  }
  brush->SetColor(ColorF(p.line, a));
  for (const Line& l : separators_) rt->DrawLine(D2D1::Point2F(l.x1, l.y1), D2D1::Point2F(l.x2, l.y2), brush, 1.0f);

  // Hover, then the selection (which may be moving from the previous row).
  if (hover_ >= 0 && hover_ < static_cast<int>(cells_.size()) && hover_ != selected_) {
    const RectF& c = cells_[hover_];
    brush->SetColor(ColorF(p.hover, p.hoverAlpha * a));
    rt->FillRoundedRectangle(D2D1::RoundedRect(ToD2D(c.left, c.top + 1, c.right, c.bottom - 1), kRadius, kRadius), brush);
  }
  const RectF hl = HighlightRect();
  if (!hl.Empty()) {
    brush->SetColor(ColorF(p.sel, p.selAlpha * a));
    rt->FillRoundedRectangle(D2D1::RoundedRect(ToD2D(hl.left, hl.top, hl.right, hl.bottom), kRadius, kRadius), brush);
    if (!p.highContrast) {
      const bool under = horizontal || (selected_ < static_cast<int>(keys_.size()) && Blank(keys_[selected_]) &&
                                        (infos_[selected_] & kKindMask) == kKindEmoji && cells_[selected_].left > kPad + 1);
      brush->SetColor(ColorF(p.bar, a));
      if (under) {  // a short bar under the candidate
        const float cx = (hl.left + hl.right) / 2, half = std::min(8.0f, (hl.right - hl.left) * 0.25f);
        rt->FillRoundedRectangle(D2D1::RoundedRect(ToD2D(cx - half, hl.bottom - 3, cx + half, hl.bottom - 0.5f), 1.5f, 1.5f), brush);
      } else {  // a short bar at the left edge
        const float h = std::min(8.0f, (hl.bottom - hl.top) * 0.25f), cy = (hl.top + hl.bottom) / 2;
        rt->FillRoundedRectangle(D2D1::RoundedRect(ToD2D(hl.left + 0.5f, cy - h, hl.left + 3.5f, cy + h), 1.5f, 1.5f), brush);
      }
    }
  }

  for (size_t i = 0; i < cells_.size(); ++i) {
    const RectF& c = cells_[i];
    const bool sel = static_cast<int>(i) == selected_;
    const bool keyed = !Blank(keys_[i]);
    float textLeft;
    if (keyed || gridCols_ > 0 || (!horizontal && c.left <= kPad + 0.5f)) {  // a select key column
      const float labelLeft = c.left + kInset;
      if (keyed) {
        brush->SetColor(ColorF(sel && p.highContrast ? p.selText : p.muted, a));
        rt->DrawText(keys_[i].c_str(), static_cast<UINT32>(keys_[i].size()), labelFmt_,
                     ToD2D(labelLeft, c.top, labelLeft + labelW_, c.bottom), brush);
      }
      textLeft = labelLeft + labelW_ + kGap;
    } else {  // just the glyph, centred
      textLeft = c.left + std::max(0.0f, (c.right - c.left - textW_[i]) / 2);
    }
    brush->SetColor(ColorF(sel ? p.selText : p.text, a));
    rt->DrawText(texts_[i].c_str(), static_cast<UINT32>(texts_[i].size()), IsFirstChoice(i) ? boldFmt_ : textFmt_,
                 ToD2D(textLeft, c.top, c.right - 2, c.bottom), brush,
                 static_cast<D2D1_DRAW_TEXT_OPTIONS>(kColorFont | D2D1_DRAW_TEXT_OPTIONS_CLIP));
    if (markW_[i] > 0) {
      const float mx = textLeft + textW_[i] + 6, cy = (c.top + c.bottom) / 2;
      if (infos_[i] & kUserWord) {  // a small outlined "自訂" tag
        const float th = std::min(18.0f, (c.bottom - c.top) * 0.56f);
        const auto tag = ToD2D(mx, cy - th / 2, mx + tagW_, cy + th / 2);
        brush->SetColor(ColorF(p.highContrast ? p.text : p.bar, 0.6f * a));
        rt->DrawRoundedRectangle(D2D1::RoundedRect(ToD2D(tag.left + 0.5f, tag.top + 0.5f, tag.right - 0.5f, tag.bottom - 0.5f),
                                                   th / 2, th / 2),
                                 brush, 1.0f);
        brush->SetColor(ColorF(p.highContrast ? p.text : p.bar, a));
        rt->DrawText(kUserTag, 2, smallFmt_, tag, brush);
      } else {  // a dot with a soft ring: picked before
        brush->SetColor(ColorF(p.bar, 0.2f * a));
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(mx + 4, cy), 4.5f, 4.5f), brush);
        brush->SetColor(ColorF(p.bar, a));
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(mx + 4, cy), 2.5f, 2.5f), brush);
      }
    }
  }
  if (contentShift_ != 0) {
    rt->SetTransform(base);
    rt->PopAxisAlignedClip();
  }

  if (!pageText_.empty()) {
    if (!horizontal) {  // a faint line over the footer
      brush->SetColor(ColorF(p.line));
      rt->DrawLine(D2D1::Point2F(kPad + 8, prev_.top - 2), D2D1::Point2F(W - kPad - 8, prev_.top - 2), brush, 1.0f);
    }
    // Page number, then a small chevron: down = expand into a grid, up = back to the list.
    const RectF& b = pageBox_;
    const bool expandable = title_.empty();
    if (expandable && hoverPart_ == kPageNumber) {
      brush->SetColor(ColorF(p.hover, p.hoverAlpha * 2));
      rt->FillRoundedRectangle(D2D1::RoundedRect(ToD2D(b.left, b.top, b.right, b.bottom), kRadius, kRadius), brush);
    }
    brush->SetColor(ColorF(p.muted));
    rt->DrawText(pageText_.c_str(), static_cast<UINT32>(pageText_.size()), labelFmt_,
                 ToD2D(b.left, b.top, b.right - (expandable ? 14 : 0), b.bottom), brush);
    if (expandable) {
      const float cx = b.right - 9, cy = (b.top + b.bottom) / 2, h = 2.5f, up = gridCols_ > 0 ? -1.0f : 1.0f;
      brush->SetColor(ColorF(p.text));
      rt->DrawLine(D2D1::Point2F(cx - h * 1.4f, cy - h * up), D2D1::Point2F(cx, cy + h * up), brush, 1.4f);
      rt->DrawLine(D2D1::Point2F(cx, cy + h * up), D2D1::Point2F(cx + h * 1.4f, cy - h * up), brush, 1.4f);
    }
    // Page dots: the current page is a short bar; a click jumps to the page.
    for (size_t i = 0; i < dots_.size(); ++i) {
      const RectF& d = dots_[i];
      const float cx = (d.left + d.right) / 2, cy = (d.top + d.bottom) / 2;
      if (static_cast<int>(i) == page_) {
        brush->SetColor(ColorF(p.bar));
        rt->FillRoundedRectangle(D2D1::RoundedRect(ToD2D(cx - 5, cy - 2.5f, cx + 5, cy + 2.5f), 2.5f, 2.5f), brush);
      } else {
        const bool hot = hoverPart_ == kDot + static_cast<int>(i);
        brush->SetColor(ColorF(hot ? p.text : p.muted, hot ? 0.8f : 0.45f));
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 2.5f, 2.5f), brush);
      }
    }
    // Clickable page arrows (only when there is more than one page).
    if (pages_ > 1) {
      const RectF* box[2] = {&prev_, &next_};
      for (int k = 0; k < 2; ++k) {
        const RectF& r = *box[k];
        if (hoverPart_ == (k == 0 ? kPrev : kNext)) {
          brush->SetColor(ColorF(p.hover, p.hoverAlpha * 2));
          rt->FillRoundedRectangle(D2D1::RoundedRect(ToD2D(r.left, r.top, r.right, r.bottom), kRadius, kRadius), brush);
        }
        const float ax = (r.left + r.right) / 2, ay = (r.top + r.bottom) / 2;
        const float ah = std::min(5.0f, (r.bottom - r.top) * 0.2f), d = (k == 0 ? -1.0f : 1.0f) * ah * 0.6f;
        brush->SetColor(ColorF(p.text));
        rt->DrawLine(D2D1::Point2F(ax - d, ay - ah), D2D1::Point2F(ax + d, ay), brush, 1.6f);
        rt->DrawLine(D2D1::Point2F(ax + d, ay), D2D1::Point2F(ax - d, ay + ah), brush, 1.6f);
      }
    }
  }
  if (ownBrush) brush->Release();
}

void CandidateWindow::DrawZoom(ID2D1RenderTarget* rt, const Palette& p, float w, float h, bool embedded) {
  if (!embedded && zoomBackdrop_) rt->Clear(ColorF(p.bg, std::clamp(style_.opacity, 30, 100) / 100.0f));
  else rt->Clear(ColorF(p.bg));
  ID2D1SolidColorBrush* brush = nullptr;
  bool ownBrush = false;
  if (rt == zoomRt_) {
    if (!zoomBrush_ && FAILED(rt->CreateSolidColorBrush(ColorF(p.text), &zoomBrush_))) return;
    brush = zoomBrush_;
  } else {
    if (FAILED(rt->CreateSolidColorBrush(ColorF(p.text), &brush))) return;
    ownBrush = true;
  }
  if (!dwmCorners_ || p.highContrast) {
    brush->SetColor(ColorF(p.border));
    rt->DrawRectangle(ToD2D(0.5f, 0.5f, w - 0.5f, h - 0.5f), brush, 1.0f);
  }
  brush->SetColor(ColorF(p.text));
  rt->DrawText(zoomText_.c_str(), static_cast<UINT32>(zoomText_.size()), zoomFmt_, ToD2D(0, 0, w, h), brush, kColorFont);
  if (ownBrush) brush->Release();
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

// Acrylic (Windows 11): a blur of what is behind, under a transparent client area tinted by the
// palette's background drawn with the chosen opacity. Elsewhere a solid background; on Windows 11
// the DWM still draws the shadow around the rounded corners.
void CandidateWindow::ApplyBackdrop(HWND w) {
  if (!w || !dwmCorners_) return;
  const bool want = WantBackdrop();
  const Palette& p = CurrentPalette();
  const bool isMain = (w == hwnd_);
  bool& valid = isMain ? backdropStateValid_ : zoomBackdropStateValid_;
  bool& lastWant = isMain ? lastBackdropWant_ : lastZoomBackdropWant_;
  bool& lastDark = isMain ? lastBackdropDark_ : lastZoomBackdropDark_;
  COLORREF& lastBg = isMain ? lastBackdropBg_ : lastZoomBackdropBg_;
  if (valid && lastWant == want && lastDark == p.dark && lastBg == p.bg) return;
  valid = true;
  lastWant = want;
  lastDark = p.dark;
  lastBg = p.bg;
  const BOOL dark = p.dark ? TRUE : FALSE;
  DwmSetAttr(w, kDwmDarkMode, &dark, sizeof(dark));
  DwmSetAttr(w, kDwmBackdrop, &kBackdropNone, sizeof(kBackdropNone));
  bool on = false;
  if (want) {
    // The tint is drawn by the window itself (Draw): the accent's own is almost transparent.
    on = SUCCEEDED(DwmExtend(w, {-1, -1, -1, -1})) && SetAccent(w, kAccentAcrylic, (0x01u << 24) | (p.bg & 0xFFFFFF));
  }
  if (!on) {
    SetAccent(w, kAccentDisabled, 0);
    DwmExtend(w, {0, 0, 0, 1});  // keeps the DWM shadow
  }
  if (isMain) {
    backdrop_ = on;
    if (rt_ && rtAlpha_ != on) ReleaseTarget();  // the target's alpha mode depends on it
  } else {
    zoomBackdrop_ = on;
    if (zoomRt_ && zoomRtAlpha_ != on) ReleaseZoomTarget();
  }
}

void CandidateWindow::StartAnimation() {
  if (hwnd_) SetTimer(hwnd_, kAnimTimer, 10, nullptr);
}

void CandidateWindow::Tick() {
  bool active = false;
  bool needPaint = false;
  if (openStart_ > 0) {
    const float t = Progress(static_cast<double>(openStart_), kOpenMs);
    const float e = EaseOut(t);
    SetWindowPos(hwnd_, nullptr, Lerp(winFrom_.x, winPos_.x, e), Lerp(winFrom_.y, winPos_.y, e), 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    needPaint = true;
    if (t >= 1) openStart_ = 0;
    else active = true;
  }
  if (hlStart_ > 0) {
    needPaint = true;
    if (Progress(static_cast<double>(hlStart_), kHighlightMs) >= 1) hlStart_ = 0;
    else active = true;
  }
  if (pageStart_ > 0) {
    needPaint = true;
    if (Progress(static_cast<double>(pageStart_), kPageMs) >= 1) pageStart_ = 0;
    else active = true;
  }
  if (zoomStart_ > 0 && zoom_) {
    const float t = Progress(static_cast<double>(zoomStart_), kZoomMs);
    const float e = EaseOut(t);
    SetWindowPos(zoom_, nullptr, Lerp(zoomFrom_.x, zoomPos_.x, e), Lerp(zoomFrom_.y, zoomPos_.y, e), 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (t >= 1) zoomStart_ = 0;
    else active = true;
  }
  if (needPaint && hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
  if (!active && hwnd_) KillTimer(hwnd_, kAnimTimer);
}

void CandidateWindow::Show(const RECT& anchor, const CandidateList& list) {
  if (list.rows.empty() || !EnsureWindow()) {
    Trace(L"window: no window (rows=%zu error=%lu)", list.rows.size(), GetLastError());
    Hide();
    return;
  }
  const bool wasVisible = IsWindowVisible(hwnd_) != FALSE;
  if (!wasVisible) paletteValid_ = false;  // refresh system theme/accent on fresh popup
  // What was shown, to animate the change.
  const RectF oldHl = wasVisible && UsingD2D() ? HighlightRect() : RectF{};
  const int oldSel = selected_, oldPage = page_, oldGrid = gridCols_;
  const std::wstring oldTitle = title_, oldReading = reading_;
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
  bool above = false;
  // Keep the window on the monitor that holds the caret.
  MONITORINFO mi = {sizeof(mi), {}, {}, 0};
  if (GetMonitorInfoW(MonitorFromPoint(POINT{anchor.left, anchor.bottom}, MONITOR_DEFAULTTONEAREST), &mi)) {
    if (x + w > mi.rcWork.right) x = mi.rcWork.right - w;
    if (x < mi.rcWork.left) x = mi.rcWork.left;
    if (y + h > mi.rcWork.bottom) {
      y = anchor.top - h - MulDiv(2, static_cast<int>(dpi_), 96);  // flip above the caret
      above = true;
    }
    if (y < mi.rcWork.top) y = mi.rcWork.top;
  }
  ApplyBackdrop(hwnd_);
  if (dwmCorners_) {
    COLORREF border = CurrentPalette().border;
    DwmSetAttr(hwnd_, kDwmBorderColor, &border, sizeof(border));
    if (zoom_) DwmSetAttr(zoom_, kDwmBorderColor, &border, sizeof(border));
  }

  // Animations: the window slides in when it opens; a new page slides in; the highlight moves.
  const bool sameList = wasVisible && oldTitle == title_ && oldReading == reading_ && oldGrid == gridCols_;
  if (!Animate()) {
    openStart_ = hlStart_ = pageStart_ = 0;
  } else if (!wasVisible) {
    const int off = MulDiv(8, static_cast<int>(dpi_), 96);
    winFrom_ = {x, above ? y + off : y - off};
    openStart_ = NowMs();
    hlStart_ = pageStart_ = 0;
  } else if (sameList && page_ != oldPage && pages_ > 1) {
    pageDir_ = page_ == (oldPage + 1) % pages_ ? 1 : page_ == (oldPage + pages_ - 1) % pages_ ? -1 : (page_ > oldPage ? 1 : -1);
    pageStart_ = NowMs();
    hlStart_ = 0;
  } else if (sameList && selected_ != oldSel && oldSel >= 0 && selected_ >= 0 && !oldHl.Empty()) {
    hlFrom_ = oldHl;
    hlStart_ = NowMs();
  }
  winPos_ = {x, y};
  winSize_ = {w, h};
  POINT at = winPos_;
  if (openStart_ > 0) {  // (re)shown while opening: carry on from where it is now
    const float e = EaseOut(Progress(static_cast<double>(openStart_), kOpenMs));
    at = {Lerp(winFrom_.x, x, e), Lerp(winFrom_.y, y, e)};
  }
  SetWindowPos(hwnd_, HWND_TOPMOST, at.x, at.y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  Trace(L"window %p shown at %d,%d %dx%d visible=%d owner=%p", static_cast<void*>(hwnd_), x, y, w, h, IsWindowVisible(hwnd_) ? 1 : 0,
        static_cast<void*>(GetWindow(hwnd_, GW_OWNER)));
  if (rt_) {
    if (rtDpi_ != dpi_) {
      rt_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
      rtDpi_ = dpi_;
    }
    const UINT32 uw = static_cast<UINT32>(w), uh = static_cast<UINT32>(h);
    if (rtW_ != uw || rtH_ != uh) {
      rt_->Resize(D2D1::SizeU(uw, uh));
      rtW_ = uw;
      rtH_ = uh;
    }
  }
  if (openStart_ > 0 || hlStart_ > 0 || pageStart_ > 0) StartAnimation();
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
  if (hwnd_) {
    KillTimer(hwnd_, kNoticeTimer);
    KillTimer(hwnd_, kAnimTimer);
  }
  openStart_ = hlStart_ = pageStart_ = zoomStart_ = 0;
  stickyWidth_ = 0;
  hover_ = -1;
  hoverPart_ = kNone;
  mouseTracked_ = false;
  if (zoom_) ShowWindow(zoom_, SW_HIDE);
  if (hwnd_) ShowWindow(hwnd_, SW_HIDE);
}

void CandidateWindow::UpdateZoom() {
  if (!zoom_) return;
  const bool want = style_.zoom && UsingD2D() && hover_ >= 0 && hover_ < static_cast<int>(texts_.size()) &&
                    (infos_[hover_] & kKindMask) != 0 && texts_[hover_].size() <= 8;
  if (!want) {
    zoomStart_ = 0;
    ShowWindow(zoom_, SW_HIDE);
    return;
  }
  const bool wasVisible = IsWindowVisible(zoom_) != FALSE;
  zoomText_ = texts_[hover_];
  const float f = fontPt_ * 96.0f / 72.0f * 2.4f;
  zoomW_ = std::ceil(std::max(MeasureDip(zoomText_, zoomFmt_), f) + 28);
  zoomH_ = std::ceil(f * 1.4f + 14);
  const int w = static_cast<int>(std::ceil(zoomW_ * dpi_ / 96.0f));
  const int h = static_cast<int>(std::ceil(zoomH_ * dpi_ / 96.0f));
  // Next to the candidate under the mouse (the window's final place, even while it slides in).
  const RECT wr = {winPos_.x, winPos_.y, winPos_.x + winSize_.cx, winPos_.y + winSize_.cy};
  const int gap = MulDiv(8, static_cast<int>(dpi_), 96);
  const RectF& c = cells_[hover_];
  const auto px = [this](float dip) { return static_cast<int>(std::lround(dip * dpi_ / 96.0f)); };
  const bool row = style_.horizontal && gridCols_ == 0;
  int x, y;
  if (row) {  // a row: below the candidate, centred on it
    x = wr.left + px((c.left + c.right) / 2) - w / 2;
    y = wr.bottom + gap;
  } else {  // beside the window, centred on the candidate's row
    x = wr.right + gap;
    y = wr.top + px((c.top + c.bottom) / 2) - h / 2;
  }
  MONITORINFO mi = {sizeof(mi), {}, {}, 0};
  if (GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi)) {
    if (x + w > mi.rcWork.right) x = row ? mi.rcWork.right - w : wr.left - gap - w;
    if (x < mi.rcWork.left) x = mi.rcWork.left;
    if (y + h > mi.rcWork.bottom) y = row ? wr.top - gap - h : mi.rcWork.bottom - h;
    if (y < mi.rcWork.top) y = mi.rcWork.top;
  }
  ApplyBackdrop(zoom_);
  zoomPos_ = {x, y};
  zoomSize_ = {w, h};
  POINT at = zoomPos_;
  if (wasVisible && Animate()) {  // glide from where it is to the new candidate
    RECT cur;
    GetWindowRect(zoom_, &cur);
    zoomFrom_ = {cur.left, cur.top};
    zoomStart_ = NowMs();
    at = zoomFrom_;
    StartAnimation();
  } else {
    zoomStart_ = 0;
  }
  SetWindowPos(zoom_, HWND_TOPMOST, at.x, at.y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  if (zoomRt_) {
    if (zoomRtDpi_ != dpi_) {
      zoomRt_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
      zoomRtDpi_ = dpi_;
    }
    const UINT32 uw = static_cast<UINT32>(w), uh = static_cast<UINT32>(h);
    if (zoomRtW_ != uw || zoomRtH_ != uh) {
      zoomRt_->Resize(D2D1::SizeU(uw, uh));
      zoomRtW_ = uw;
      zoomRtH_ = uh;
    }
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
          D2D1_RENDER_TARGET_TYPE_DEFAULT,
          D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, backdrop_ ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE),
          static_cast<float>(dpi_), static_cast<float>(dpi_));
      if (FAILED(d2d_->CreateHwndRenderTarget(props, D2D1::HwndRenderTargetProperties(hwnd_, size), &rt_))) rt_ = nullptr;
      rtAlpha_ = backdrop_;
      rtW_ = size.width;
      rtH_ = size.height;
      rtDpi_ = dpi_;
      // ClearType needs an opaque background.
      if (rt_) rt_->SetTextAntialiasMode(backdrop_ ? D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE : D2D1_TEXT_ANTIALIAS_MODE_DEFAULT);
    }
    if (rt_) {
      // This frame of the animations: the cells fade in as the window opens or a page slides in.
      const float open = EaseOut(Progress(static_cast<double>(openStart_), kOpenMs));
      const float page = EaseOut(Progress(static_cast<double>(pageStart_), kPageMs));
      contentAlpha_ = (openStart_ > 0 ? 0.25f + 0.75f * open : 1.0f) * (pageStart_ > 0 ? 0.3f + 0.7f * page : 1.0f);
      contentShift_ = pageStart_ > 0 ? pageDir_ * 16.0f * (1 - page) : 0.0f;
      rt_->BeginDraw();
      Draw(rt_, CurrentPalette());
      if (rt_->EndDraw() == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) {
        ReleaseTarget();
        InvalidateRect(hwnd_, nullptr, FALSE);  // draw again with a new target
      }
      contentAlpha_ = 1;
      contentShift_ = 0;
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
          D2D1_RENDER_TARGET_TYPE_DEFAULT,
          D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, zoomBackdrop_ ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE),
          static_cast<float>(dpi_), static_cast<float>(dpi_));
      const auto size = D2D1::SizeU(static_cast<UINT32>(rc.right), static_cast<UINT32>(rc.bottom));
      if (FAILED(d2d_->CreateHwndRenderTarget(props, D2D1::HwndRenderTargetProperties(zoom_, size), &zoomRt_)))
        zoomRt_ = nullptr;
      zoomRtAlpha_ = zoomBackdrop_;
      zoomRtW_ = size.width;
      zoomRtH_ = size.height;
      zoomRtDpi_ = dpi_;
      if (zoomRt_)
        zoomRt_->SetTextAntialiasMode(zoomBackdrop_ ? D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE : D2D1_TEXT_ANTIALIAS_MODE_DEFAULT);
    }
    if (zoomRt_) {
      zoomRt_->BeginDraw();
      DrawZoom(zoomRt_, CurrentPalette(), zoomW_, zoomH_);
      if (zoomRt_->EndDraw() == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) ReleaseZoomTarget();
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
  for (size_t i = 0; i < dots_.size(); ++i)
    if (dots_[i].Contains(x, y)) return kDot + static_cast<int>(i);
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
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                           style_.font.empty() ? L"Microsoft JhengHei UI" : style_.font.c_str());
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
    if (y < mi.rcWork.top) y = mi.rcWork.top;
  }
  SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  Trace(L"window %p shown at %d,%d %dx%d visible=%d owner=%p", static_cast<void*>(hwnd_), x, y, w, h, IsWindowVisible(hwnd_) ? 1 : 0,
        static_cast<void*>(GetWindow(hwnd_, GW_OWNER)));
  InvalidateRect(hwnd_, nullptr, FALSE);
}

void CandidateWindow::PaintGdi(HDC target) {
  if (!gdiFont_) {
    const int dpi = dpi_ ? static_cast<int>(dpi_) : 96;
    gdiFont_ = CreateFontW(-MulDiv(fontPt_, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                           style_.font.empty() ? L"Microsoft JhengHei UI" : style_.font.c_str());
    gdiRowH_ = MulDiv(fontPt_, dpi, 72) * 2 + 2;
  }
  RECT client;
  GetClientRect(hwnd_, &client);
  // Draw into a memory bitmap first, then copy: no flicker.
  HDC dc = CreateCompatibleDC(target);
  HBITMAP bmp = CreateCompatibleBitmap(target, client.right, client.bottom);
  HGDIOBJ oldBmp = SelectObject(dc, bmp);
  const Palette& p = CurrentPalette();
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
    case WM_NCDESTROY:
      if (self) {
        self->ReleaseZoomTarget();
        self->zoom_ = nullptr;
        self->zoomBackdropStateValid_ = false;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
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
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case 0x0320:  // WM_DWMCOLORIZATIONCOLORCHANGED
      if (self) {
        self->InvalidatePalette();
        self->backdropStateValid_ = false;
        self->zoomBackdropStateValid_ = false;
        if (IsWindowVisible(hwnd)) InvalidateRect(hwnd, nullptr, FALSE);
      }
      break;
    case WM_NCDESTROY:
      if (self) {
        self->ReleaseTarget();
        self->hwnd_ = nullptr;
        self->mouseTracked_ = false;
        self->backdropStateValid_ = false;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
      }
      break;
    case WM_TIMER:
      if (wp == kNoticeTimer && self) {
        self->Hide();  // the notice has been shown long enough
        return 0;
      }
      if (wp == kAnimTimer && self) {
        self->Tick();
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
        if (!self->mouseTracked_) {
          TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, hwnd, 0};
          if (TrackMouseEvent(&tme)) self->mouseTracked_ = true;
        }
      }
      return 0;
    case WM_MOUSELEAVE:
      if (self) {
        self->mouseTracked_ = false;
        if (self->hover_ != -1 || self->hoverPart_ != kNone) {
          self->hover_ = -1;
          self->hoverPart_ = kNone;
          InvalidateRect(hwnd, nullptr, FALSE);
          self->UpdateZoom();
        }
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
        } else if (part >= kDot && self->onPage_) {
          // A page dot: step to that page (each step shows the list again with the new page).
          const int target = part - kDot;
          for (int guard = 0; guard < self->pages_ && self->page_ != target && IsWindowVisible(hwnd); ++guard)
            self->onPage_(target > self->page_ ? 1 : -1);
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
  const float f = fontPt_ * 96.0f / 72.0f * 2.4f;
  zoomW_ = std::ceil(std::max(MeasureDip(zoomText_, zoomFmt_), f) + 28);
  zoomH_ = std::ceil(f * 1.4f + 14);
  const Palette p = CurrentPalette();
  return WritePng(d2d_, path, static_cast<UINT>(std::ceil(zoomW_ * dpi / 96.0f)),
                  static_cast<UINT>(std::ceil(zoomH_ * dpi / 96.0f)), dpi,
                  [&](ID2D1RenderTarget* rt) { DrawZoom(rt, p, zoomW_, zoomH_, true); });
}
#endif
