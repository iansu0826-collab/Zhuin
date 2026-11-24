#pragma once
#include <windows.h>
#include <functional>
#include <string>
#include <utility>
#include <vector>

struct ID2D1Factory;
struct ID2D1HwndRenderTarget;
struct ID2D1RenderTarget;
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

// A small non-activating popup listing labelled candidates near the caret.
//
// Drawn with Direct2D + DirectWrite: colour emoji, automatic font fallback for characters the
// UI font lacks, no flicker, and sizes in device-independent pixels scaled to the DPI of the
// monitor that holds the caret. Follows the Windows light/dark app theme, the accent colour
// and high-contrast mode; rounded corners on Windows 11. Vertical list, horizontal row or an
// expanded grid; optional separators between kinds of candidates, marks on the user's own and
// learned words, and an enlarged glyph next to the candidate under the mouse. Falls back to a
// plain GDI list if Direct2D is unavailable.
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
  };

  CandidateWindow() = default;
  ~CandidateWindow();
  CandidateWindow(const CandidateWindow&) = delete;
  CandidateWindow& operator=(const CandidateWindow&) = delete;

  void SetFontSize(int pt);
  void SetStyle(const Style& s) { style_ = s; }
  // Called with the 0-based row of the current page when the user clicks a row.
  void SetOnPick(std::function<void(int)> fn) { onPick_ = std::move(fn); }
  // Called with +1 / -1 for the next / previous page (mouse wheel, page arrows).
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

#ifdef ZHUIN_PREVIEW
  // Draw one page into a PNG at the given DPI (used by the preview tool in CI).
  bool RenderToPng(const wchar_t* path, const CandidateList& list, int hover, unsigned dpi);
  // The enlarged glyph shown for `text` while the mouse is over it.
  bool RenderZoomToPng(const wchar_t* path, const std::wstring& text, unsigned dpi);
#endif

 private:
  struct Palette {
    COLORREF bg, text, label, border, bar, selText;
    COLORREF hover, sel;  // drawn with the alpha below over bg
    float hoverAlpha, selAlpha;
    bool highContrast;
  };
  struct RectF {
    float left = 0, top = 0, right = 0, bottom = 0;
    bool Contains(float x, float y) const { return x >= left && x < right && y >= top && y < bottom; }
  };
  struct Line {
    float x1, y1, x2, y2;
  };
  enum FooterPart { kNone = 0, kPrev = -1, kNext = 1, kPageNumber = 2 };

  bool EnsureWindow();
  bool EnsureFactories();
  bool EnsureFormats();
  void ReleaseFormats();
  void SetContent(const CandidateList& list);
  float MeasureDip(const std::wstring& s, IDWriteTextFormat* fmt) const;
  void LayoutDip();  // computes the geometry below from the content and style
  Palette CurrentPalette() const;
  void Draw(ID2D1RenderTarget* rt, const Palette& p, bool embedded = false);
  void DrawZoom(ID2D1RenderTarget* rt, const Palette& p, float w, float h);
  void PaintWindow();
  void PaintZoom();
  void UpdateZoom();
  unsigned DpiAt(POINT pt) const;
  int CellAt(int xPx, int yPx) const;
  int FooterAt(int xPx, int yPx) const;  // a FooterPart
  bool UsingD2D() const { return !factoriesFailed_ && d2d_ && textFmt_; }
  std::wstring HeaderText() const;
  static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
  static LRESULT CALLBACK ZoomProc(HWND, UINT, WPARAM, LPARAM);

  // GDI fallback (no Direct2D): a plain list.
  void ShowGdi(const RECT& anchor);
  void PaintGdi(HDC dc);

  HWND hwnd_ = nullptr;
  HWND zoom_ = nullptr;
  HWND owner_ = nullptr;
  static constexpr UINT_PTR kNoticeTimer = 0x5A4E;  // SetOwner: applied when the windows exist
  int fontPt_ = 14;
  Style style_;
  bool dwmCorners_ = false;  // Windows 11 draws rounded corners and the border

  // content
  std::vector<std::wstring> keys_, texts_;
  std::vector<unsigned> infos_;
  std::wstring title_, reading_, pageText_;
  int selected_ = 0;
  int hover_ = -1;
  int hoverPart_ = kNone;
  int wheelAccum_ = 0;  // partial wheel deltas (touchpads send small steps)
  int pages_ = 0;
  int gridCols_ = 0;

  // geometry, in DIPs (1/96 inch)
  std::vector<RectF> cells_;
  std::vector<float> textW_, markW_;
  std::vector<Line> separators_;
  RectF header_, prev_, pageBox_, next_;
  float labelW_ = 16, tagW_ = 0, widthDip_ = 100, heightDip_ = 100;
  float stickyWidth_ = 0;  // the window does not shrink while it stays open (paging)
  int stickyMode_ = -1;    // layout the sticky width belongs to
  unsigned dpi_ = 96;

  // Direct2D / DirectWrite
  bool factoriesFailed_ = false;
  ID2D1Factory* d2d_ = nullptr;
  IDWriteFactory* dwrite_ = nullptr;
  IDWriteTextFormat* textFmt_ = nullptr;
  IDWriteTextFormat* labelFmt_ = nullptr;
  IDWriteTextFormat* smallFmt_ = nullptr;
  IDWriteTextFormat* zoomFmt_ = nullptr;
  ID2D1HwndRenderTarget* rt_ = nullptr;
  ID2D1HwndRenderTarget* zoomRt_ = nullptr;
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
