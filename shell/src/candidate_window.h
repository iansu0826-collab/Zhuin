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

// A small non-activating popup listing labelled candidates under the caret.
//
// Drawn with Direct2D + DirectWrite: colour emoji, automatic font fallback for characters the
// UI font lacks, no flicker, and sizes in device-independent pixels scaled to the DPI of the
// monitor that holds the caret. Follows the Windows light/dark app theme, the accent colour
// and high-contrast mode; rounded corners on Windows 11. Falls back to GDI if Direct2D is
// unavailable.
class CandidateWindow {
 public:
  enum class Theme { Auto, Light, Dark };

  CandidateWindow() = default;
  ~CandidateWindow();
  CandidateWindow(const CandidateWindow&) = delete;
  CandidateWindow& operator=(const CandidateWindow&) = delete;

  void SetFontSize(int pt);
  void SetTheme(Theme t) { theme_ = t; }  // Auto follows Windows (the default)
  // Called with the 0-based row of the current page when the user clicks a row.
  void SetOnPick(std::function<void(int)> fn) { onPick_ = std::move(fn); }
  // `anchor` is the composition rectangle in screen coordinates; rows are (label, text).
  void Show(const RECT& anchor, const std::vector<std::pair<std::wstring, std::wstring>>& rows, int selected, int page,
            int pages, const std::wstring& title = std::wstring());
  void Hide();

#ifdef ZHUIN_PREVIEW
  // Draw one page into a PNG at the given DPI (used by the preview tool in CI).
  bool RenderToPng(const wchar_t* path, const std::vector<std::pair<std::wstring, std::wstring>>& rows, int selected,
                   int hover, int page, int pages, const std::wstring& title, unsigned dpi);
#endif

 private:
  struct Palette {
    COLORREF bg, text, label, border, bar, selText;
    COLORREF hover, sel;  // drawn with the alpha below over bg
    float hoverAlpha, selAlpha;
    bool highContrast;
  };

  bool EnsureWindow();
  bool EnsureFactories();
  bool EnsureFormats();
  void ReleaseFormats();
  void SetContent(const std::vector<std::pair<std::wstring, std::wstring>>& rows, int selected, int page, int pages,
                  const std::wstring& title);
  float MeasureDip(const std::wstring& s, IDWriteTextFormat* fmt) const;
  void LayoutDip();  // computes the sizes below from the content
  Palette CurrentPalette() const;
  void Draw(ID2D1RenderTarget* rt, const Palette& p);
  void PaintWindow();
  unsigned DpiAt(POINT pt) const;
  int RowAt(int yPx) const;
  static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);

  // GDI fallback (no Direct2D).
  void ShowGdi(const RECT& anchor);
  void PaintGdi(HDC dc);

  HWND hwnd_ = nullptr;
  int fontPt_ = 14;
  Theme theme_ = Theme::Auto;
  bool dwmCorners_ = false;  // Windows 11 draws rounded corners and the border

  // content
  std::vector<std::wstring> keys_, texts_;
  std::wstring title_, footer_;
  int selected_ = 0;
  int hover_ = -1;

  // layout, in DIPs (1/96 inch)
  float rowH_ = 30, labelW_ = 16, widthDip_ = 100, heightDip_ = 100, rowsTop_ = 4, titleH_ = 0, footerH_ = 0;
  float stickyWidth_ = 0;  // the window does not shrink while it stays open (paging)
  unsigned dpi_ = 96;

  // Direct2D / DirectWrite
  bool factoriesFailed_ = false;
  ID2D1Factory* d2d_ = nullptr;
  IDWriteFactory* dwrite_ = nullptr;
  IDWriteTextFormat* textFmt_ = nullptr;
  IDWriteTextFormat* labelFmt_ = nullptr;
  IDWriteTextFormat* smallFmt_ = nullptr;
  ID2D1HwndRenderTarget* rt_ = nullptr;

  // GDI fallback
  HFONT gdiFont_ = nullptr;
  int gdiRowH_ = 24;

  std::function<void(int)> onPick_;
};
