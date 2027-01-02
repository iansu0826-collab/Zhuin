#pragma once
#include <windows.h>
#include <d2d1.h>
#include <functional>
#include <string>
#include <vector>
#include "settings.h"

struct IDWriteFactory;
struct IDWriteTextFormat;

// What the settings window and the first-run tour share: the settings being edited, the theme and
// accent palette they are drawn with, DirectWrite text measurement, and accent colour swatches.
class ThemedUI {
 public:
  struct Rect {
    float left = 0, top = 0, right = 0, bottom = 0;
    bool Contains(float x, float y) const { return x >= left && x < right && y >= top && y < bottom; }
  };

  // Colours with their alpha: on Mica the background is transparent and cards are translucent
  // (Windows 11 card / control fill tokens); otherwise everything is opaque.
  struct Palette {
    COLORREF bg, railBg, card, cardBorder, text, sub, accent, onAccent;
    COLORREF control, controlBorder, danger, hover;
    COLORREF success, successBg, warn, warnBg;
    COLORREF keyBg, keyBorder, keyShadow;
    float bgA, railA, cardA, cardBorderA, controlA, controlBorderA;
    float hoverAlpha, selectAlpha;
    bool dark, highContrast;
  };

  ZhuinSettings& Settings() { return s_; }
  void InvalidateTheme() { sysThemeValid_ = false; }
  void SetMica(bool on) { mica_ = on; }        // the window has a Mica backdrop: draw a transparent background
  void SetAnimate(bool on) { animate_ = on; }  // off for still pictures (the preview tool)
  bool Dark() const;                           // the theme in use (title bar, Mica tint)
  bool UsesPreset() const;                     // a fixed palette (paper, deep sea, vivid): drawn opaque, no Mica
  void EditColors(COLORREF* bg, COLORREF* text) const;

 protected:
  // Swatches: an index of kAccentChoices, or one of these.
  static constexpr int kSwatchWindows = -1, kSwatchSame = -2, kSwatchCustom = -3;

  static D2D1_COLOR_F Color(COLORREF c, float a = 1.0f) {
    return D2D1::ColorF(GetRValue(c) / 255.0f, GetGValue(c) / 255.0f, GetBValue(c) / 255.0f, a);
  }
  static D2D1_RECT_F R(const Rect& r) { return D2D1::RectF(r.left, r.top, r.right, r.bottom); }

  static bool InitDWrite(IDWriteFactory** dwrite, std::wstring* iconFont);
  static float Measure(IDWriteFactory* dwrite, const std::wstring& s, IDWriteTextFormat* fmt);
  static float MeasureWrapped(IDWriteFactory* dwrite, const std::wstring& s, IDWriteTextFormat* fmt, float width,
                              float minWidth = 50.0f);

  void EnsureSystemTheme() const;
  bool AnimationsOn() const;
  int EffectivePalette() const;      // 0 Windows, 1.. kPresets of the candidate window
  COLORREF EffectiveAccent() const;  // CLR_INVALID: the Windows / palette accent
  int EffectiveShade() const;
  Palette Colors() const;
  COLORREF SwatchColor(const std::function<COLORREF(const ZhuinSettings&)>& custom, int code) const;
  std::wstring SwatchName(int code) const;
  // The swatch of a row of `count` in `row` at (x, y), -1 none.
  int SwatchAt(const Rect& row, size_t count, float x, float y) const;
  void DrawSwatches(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, IDWriteTextFormat* iconSmallFmt,
                    IDWriteTextFormat* smallFmt, const Palette& p, const Rect& k, const std::vector<int>& swatches,
                    int sel, bool hot, int hoverSwatch, const std::function<COLORREF(const ZhuinSettings&)>& customGet,
                    float labelW) const;

  template <typename ItemVec>
  static std::vector<std::wstring> ChoiceOptionsOf(const ItemVec& items, int idx) {
    return idx >= 0 && idx < static_cast<int>(items.size()) ? items[idx].options : std::vector<std::wstring>();
  }
  template <typename ItemVec>
  int ChoiceSelectedOf(const ItemVec& items, int idx) const {
    return idx >= 0 && idx < static_cast<int>(items.size()) && items[idx].get ? items[idx].get(s_) : -1;
  }
  template <typename ItemVec>
  static Rect ChoiceRectOf(const ItemVec& items, int idx, float scroll) {
    if (idx < 0 || idx >= static_cast<int>(items.size())) return {};
    Rect r = items[idx].control;
    r.top -= scroll;
    r.bottom -= scroll;
    return r;
  }
  template <typename ItemVec>
  COLORREF PickColorCurrentOf(const ItemVec& items, int idx) const {
    if (idx < 0 || idx >= static_cast<int>(items.size()) || !items[idx].customGet) return RGB(0, 103, 192);
    return items[idx].customGet(s_);
  }
  template <typename ItemVec>
  bool SetPickedColorOf(ItemVec& items, int idx, COLORREF c) {
    if (idx < 0 || idx >= static_cast<int>(items.size()) || !items[idx].customSet) return false;
    items[idx].customSet(s_, c & 0xFFFFFF);
    return true;
  }

  ZhuinSettings s_;
  bool animate_ = true;
  bool mica_ = false;
  mutable bool sysThemeValid_ = false;
  mutable bool sysDark_ = false;
  mutable bool sysHighContrast_ = false;
  mutable COLORREF sysAccent_ = RGB(0, 103, 192);
};
