#pragma once
#include <windows.h>
#include <functional>
#include <string>
#include "settings.h"

// What the settings window and the first-run tour share: the settings being edited, the theme and
// accent they are drawn with, and the rows of accent colour swatches.
class ThemedUI {
 public:
  struct Rect {
    float left = 0, top = 0, right = 0, bottom = 0;
    bool Contains(float x, float y) const { return x >= left && x < right && y >= top && y < bottom; }
  };

  ZhuinSettings& Settings() { return s_; }
  void InvalidateTheme() { sysThemeValid_ = false; }
  void SetMica(bool on) { mica_ = on; }        // the window has a Mica backdrop: draw a transparent background
  void SetAnimate(bool on) { animate_ = on; }  // off for still pictures (the preview tool)
  bool Dark() const;                           // the theme in use (title bar, Mica tint)
  bool UsesPreset() const;                     // a fixed palette (paper, deep sea, vivid): drawn opaque, no Mica

 protected:
  // Swatches: an index of kAccentChoices, or one of these.
  static constexpr int kSwatchWindows = -1, kSwatchSame = -2, kSwatchCustom = -3;

  void EnsureSystemTheme() const;
  bool AnimationsOn() const;
  int EffectivePalette() const;      // 0 Windows, 1.. kPresets of the candidate window
  COLORREF EffectiveAccent() const;  // CLR_INVALID: the Windows / palette accent
  int EffectiveShade() const;
  COLORREF SwatchColor(const std::function<COLORREF(const ZhuinSettings&)>& custom, int code) const;
  std::wstring SwatchName(int code) const;
  // The swatch of a row of `count` in `row` at (x, y), -1 none.
  int SwatchAt(const Rect& row, size_t count, float x, float y) const;

  ZhuinSettings s_;
  bool animate_ = true;
  bool mica_ = false;
  mutable bool sysThemeValid_ = false;
  mutable bool sysDark_ = false;
  mutable bool sysHighContrast_ = false;
  mutable COLORREF sysAccent_ = RGB(0, 103, 192);
};
