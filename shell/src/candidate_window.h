#pragma once
#include <windows.h>
#include <functional>
#include <string>
#include <utility>
#include <vector>
#include "theme.h"

struct ID2D1Factory;
struct ID2D1HwndRenderTarget;
struct ID2D1RenderTarget;
struct ID2D1SolidColorBrush;
struct IDWriteFactory;
struct IDWriteTextFormat;

// What the candidate window shows (one page).
struct CandidateList {
  std::vector<std::pair<std::wstring, std::wstring>> rows;  // (select key label, text); label " " = none
  std::vector<unsigned> infos;  // per row: kind (low byte) | flags, see zhuin.h
  int selected = 0;             // highlighted row, -1 for none
  int page = 0, pages = 0;
  int gridCols = 0;             // > 0: expanded grid with this many columns
  std::wstring title;           // menu title (symbol category, actions, associated phrases)
  std::wstring reading;         // Bopomofo of the word being replaced
};

// Build the sample candidate page shown in the Settings and Tour previews.
inline CandidateList SampleCandidateList(const std::wstring& selectKeys, bool emojiUnnumbered) {
  auto label = [&](size_t idx) -> std::wstring {
    if (idx < selectKeys.size()) return std::wstring(1, selectKeys[idx]);
    return std::to_wstring(idx + 1);
  };
  CandidateList l;
  if (emojiUnnumbered)
    l.rows = {{label(0), L"這個"}, {label(1), L"這各"}, {label(2), L"個"}, {label(3), L"各"},
              {L" ", L"😀"},       {L" ", L"👍"},       {label(4), L"iPhone"}};
  else
    l.rows = {{label(0), L"這個"}, {label(1), L"這各"}, {label(2), L"個"}, {label(3), L"各"},
              {label(4), L"😀"},   {label(5), L"👍"},   {label(6), L"iPhone"}};
  l.infos = {1 | 0x100, 1, 2 | 0x200, 2, 3, 3, 4};
  l.selected = 0;
  l.page = 0;
  l.pages = 3;
  l.reading = L"ㄓㄜˋ ㄍㄜˋ";
  return l;
}

// A small non-activating popup listing labelled candidates near the caret.
//
// Drawn with Direct2D + DirectWrite: colour emoji, automatic font fallback for characters the
// UI font lacks, no flicker, and sizes in device-independent pixels scaled to the DPI of the
// monitor that holds the caret. Follows the Windows light/dark app theme, the accent colour
// and high-contrast mode, or one of a few palettes; rounded corners, a shadow and (Windows 11
// any build) a translucent acrylic background. Vertical list, horizontal row (emoji on a second
// row) or an expanded grid; separators and spacing between kinds of candidates, the reading as
// a tag, marks on the user's own and learned words, page dots, and an enlarged glyph next to the
// candidate under the mouse. Opening, paging and the highlight are animated unless Windows or
// the settings turn animations off. Falls back to a plain GDI list if Direct2D is unavailable.
class CandidateWindow {
 public:
  enum class Theme { Auto, Light, Dark };
  struct Style {
    bool horizontal = false;
    bool showReading = true;
    bool groups = true;
    bool markers = true;
    bool zoom = true;
    Theme theme = Theme::Auto;
    int density = 0;                // 0 standard, 1 compact, 2 roomy
    int palette = 0;                // 0 Windows, 1 paper, 2 deep sea, 3 vivid
    COLORREF accent = CLR_INVALID;  // a chosen accent colour; CLR_INVALID = the Windows / palette accent
    int accentShade = 0;            // -50 darker .. 50 lighter (percent)
    bool acrylic = true;            // translucent background where Windows supports it
    int opacity = 80;               // background opacity over the acrylic, percent
    bool animations = true;
    std::wstring font = L"Microsoft JhengHei UI";         // candidates
    std::wstring readingFont = L"Microsoft JhengHei UI";  // the Bopomofo tag
  };

  CandidateWindow() = default;
  ~CandidateWindow();
  CandidateWindow(const CandidateWindow&) = delete;
  CandidateWindow& operator=(const CandidateWindow&) = delete;

  void SetFontSize(int pt);
  void SetStyle(const Style& s);
  // Called with the 0-based row of the current page when the user clicks a row.
  void SetOnPick(std::function<void(int)> fn) { onPick_ = std::move(fn); }
  // Called with +1 / -1 for the next / previous page (mouse wheel, page arrows, page dots).
  void SetOnPage(std::function<void(int)> fn) { onPage_ = std::move(fn); }
  // Called with the 0-based row when the user right-clicks a row.
  void SetOnMenu(std::function<void(int)> fn) { onMenu_ = std::move(fn); }
  // Called when the user clicks the page number (expand into a grid / back).
  void SetOnExpand(std::function<void()> fn) { onExpand_ = std::move(fn); }
  // `anchor` is the composition rectangle in screen coordinates.
  void Show(const RECT& anchor, const CandidateList& list);
  void Hide();
  // Immersive programs (Start search, Store apps) draw in a band above ordinary topmost windows;
  // a popup appears there only when it is owned by the program's window (as in Microsoft's
  // sample IME). nullptr: no owner, as for desktop programs.
  void SetOwner(HWND owner);
  // A one-line message under the caret for a moment (e.g. a word was added), then hidden;
  // with timed = false it stays until the next Show / Hide (e.g. naming the selection).
  void ShowNotice(const RECT& anchor, const std::wstring& text, bool timed = true);

  // Draw a sample page into another render target at (x, y) DIPs, e.g. the settings preview.
  // Returns the size it takes in DIPs (call with rt == nullptr to measure only).
  void DrawSample(ID2D1RenderTarget* rt, const CandidateList& list, float x, float y, float* w, float* h);

  // The accent colour the window uses now (for the composition underline).
  static COLORREF SystemAccent();
  // A palette other than the Windows look (1 paper, 2 deep sea, 3 vivid): its colours. False for 0.
  using PresetColors = ThemePresetColors;
  static bool Preset(int palette, PresetColors* out);

#ifdef ZHUIN_PREVIEW
  // Draw one page into a PNG at the given DPI (used by the preview tool in CI).
  bool RenderToPng(const wchar_t* path, const CandidateList& list, int hover, unsigned dpi);
  // The enlarged glyph shown for `text` while the mouse is over it.
  bool RenderZoomToPng(const wchar_t* path, const std::wstring& text, unsigned dpi);
#endif

 private:
  using Palette = ThemePalette;
  struct RectF {
    float left = 0, top = 0, right = 0, bottom = 0;
    bool Contains(float x, float y) const { return x >= left && x < right && y >= top && y < bottom; }
    bool Empty() const { return right <= left || bottom <= top; }
  };
  struct Line {
    float x1, y1, x2, y2;
  };
  enum FooterPart { kNone = 0, kPrev = -1, kNext = 1, kPageNumber = 2, kDot = 100 };  // kDot + page index

  bool EnsureWindow();
  bool EnsureFactories();
  bool EnsureFormats();
  void ReleaseFormats();
  void ReleaseTarget();
  void ReleaseZoomTarget();
  void InvalidatePalette() { paletteValid_ = false; }
  void SetContent(const CandidateList& list);
  float MeasureDip(const std::wstring& s, IDWriteTextFormat* fmt) const;
  void LayoutDip();  // computes the geometry below from the content and style
  const Palette& CurrentPalette() const;
  void Draw(ID2D1RenderTarget* rt, const Palette& p, bool embedded = false);
  void DrawZoom(ID2D1RenderTarget* rt, const Palette& p, float w, float h, bool embedded = false);
  void PaintWindow();
  void PaintZoom();
  void UpdateZoom();
  unsigned DpiAt(POINT pt) const;
  int CellAt(int xPx, int yPx) const;
  int FooterAt(int xPx, int yPx) const;  // a FooterPart
  bool UsingD2D() const { return !factoriesFailed_ && d2d_ && textFmt_; }
  std::wstring HeaderText() const;
  bool IsFirstChoice(size_t i) const;    // the best candidate (drawn bold)
  bool Animate() const;                  // animations on (setting and Windows)
  bool WantBackdrop() const;             // acrylic: setting, Windows 11, not high contrast, Direct2D
  void ApplyBackdrop(HWND w);
  RectF HighlightRect() const;           // the selection, where it is drawn now (animated)
  void StartAnimation();
  void Tick();                           // one animation frame
  static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
  static LRESULT CALLBACK ZoomProc(HWND, UINT, WPARAM, LPARAM);

  // GDI fallback (no Direct2D): a plain list.
  void ShowGdi(const RECT& anchor);
  void PaintGdi(HDC dc);
  void SwitchToGdi();  // Direct2D cannot draw in this program: show the list again with GDI

  HWND hwnd_ = nullptr;
  HWND zoom_ = nullptr;
  HWND owner_ = nullptr;
  static constexpr UINT_PTR kNoticeTimer = 0x5A4E;  // SetOwner: applied when the windows exist
  static constexpr UINT_PTR kAnimTimer = 0x5A4F;
  int fontPt_ = 14;
  Style style_;
  bool dwmCorners_ = false;   // Windows 11 draws rounded corners and the border
  bool backdrop_ = false;     // the acrylic backdrop is on (transparent client area)
  bool zoomBackdrop_ = false;

  // content
  std::vector<std::wstring> keys_, texts_;
  std::vector<unsigned> infos_;
  std::wstring title_, reading_, pageText_;
  int selected_ = 0;
  int hover_ = -1;
  int hoverPart_ = kNone;
  int wheelAccum_ = 0;  // partial wheel deltas (touchpads send small steps)
  int page_ = 0;
  int pages_ = 0;
  int gridCols_ = 0;

  // geometry, in DIPs (1/96 inch)
  std::vector<RectF> cells_;
  std::vector<float> textW_, markW_;
  std::vector<Line> separators_;
  std::vector<RectF> dots_;  // page dots
  RectF header_, prev_, pageBox_, next_, body_;
  float labelW_ = 16, tagW_ = 0, headerTagW_ = 0, widthDip_ = 100, heightDip_ = 100;
  float stickyWidth_ = 0;  // the window does not shrink while it stays open (paging)
  int stickyMode_ = -1;    // layout the sticky width belongs to
  unsigned dpi_ = 96;
  bool mouseTracked_ = false;
  mutable bool paletteValid_ = false;
  mutable Palette palette_ = {};
  bool backdropStateValid_ = false, lastBackdropWant_ = false, lastBackdropDark_ = false;
  COLORREF lastBackdropBg_ = 0;
  bool zoomBackdropStateValid_ = false, lastZoomBackdropWant_ = false, lastZoomBackdropDark_ = false;
  COLORREF lastZoomBackdropBg_ = 0;
  UINT32 rtW_ = 0, rtH_ = 0, zoomRtW_ = 0, zoomRtH_ = 0;
  unsigned rtDpi_ = 0, zoomRtDpi_ = 0;

  // animation (start times in milliseconds; 0 = not running)
  double openStart_ = 0, hlStart_ = 0, pageStart_ = 0, zoomStart_ = 0;
  RectF hlFrom_;          // where the highlight moves from
  int pageDir_ = 0;       // +1 the new page slides in from the right, -1 from the left
  POINT winPos_ = {}, winFrom_ = {};    // the window's final and starting positions (pixels)
  POINT zoomPos_ = {}, zoomFrom_ = {};
  SIZE winSize_ = {}, zoomSize_ = {};
  float contentAlpha_ = 1, contentShift_ = 0;  // this frame: fade and horizontal shift of the cells

  // Direct2D / DirectWrite
  bool factoriesFailed_ = false;  // no Direct2D in this program: GDI from now on
  bool softwareTarget_ = false;   // the default (GPU) target failed here: software rendering
  int lostTargets_ = 0;           // frames in a row that lost their target
  RECT anchor_ = {};              // of the last Show
  ID2D1Factory* d2d_ = nullptr;
  IDWriteFactory* dwrite_ = nullptr;
  IDWriteTextFormat* textFmt_ = nullptr;
  IDWriteTextFormat* boldFmt_ = nullptr;
  IDWriteTextFormat* labelFmt_ = nullptr;
  IDWriteTextFormat* smallFmt_ = nullptr;
  IDWriteTextFormat* readingFmt_ = nullptr;
  IDWriteTextFormat* zoomFmt_ = nullptr;
  ID2D1HwndRenderTarget* rt_ = nullptr;
  ID2D1SolidColorBrush* brush_ = nullptr;
  ID2D1HwndRenderTarget* zoomRt_ = nullptr;
  ID2D1SolidColorBrush* zoomBrush_ = nullptr;
  bool rtAlpha_ = false, zoomRtAlpha_ = false;  // the targets were made for a transparent client area
  std::wstring zoomText_;
  float zoomW_ = 0, zoomH_ = 0;

  // GDI fallback
  HFONT gdiFont_ = nullptr;
  int gdiRowH_ = 24;

  std::function<void(int)> onPick_;
  std::function<void(int)> onPage_;
  std::function<void(int)> onMenu_;
  std::function<void()> onExpand_;
};
