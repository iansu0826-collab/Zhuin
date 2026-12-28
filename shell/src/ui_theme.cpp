#include "ui_theme.h"

#include <algorithm>

#include "candidate_window.h"

void ThemedUI::EnsureSystemTheme() const {
  if (sysThemeValid_) return;
  sysHighContrast_ = IsHighContrastOn();
  sysDark_ = ReadUserDword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", 1) == 0;
  sysAccent_ = ReadUserDword(L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", 0xFFC06700) & 0x00FFFFFF;
  sysThemeValid_ = true;
}

int ThemedUI::EffectivePalette() const {
  if (s_.uiPalette == 0) return s_.palette;  // as the candidate window
  return s_.uiPalette - 1;                   // 1 Windows -> 0, 2 paper -> 1, ...
}

COLORREF ThemedUI::EffectiveAccent() const {
  if (s_.uiAccent == 0)  // as the candidate window
    return s_.accent == 7 ? s_.accentCustom : kAccentChoices[std::clamp(s_.accent, 0, 6)];
  if (s_.uiAccent == 1) return CLR_INVALID;
  if (s_.uiAccent == 8) return s_.uiAccentCustom;
  return kAccentChoices[std::clamp(s_.uiAccent - 1, 0, 6)];
}

int ThemedUI::EffectiveShade() const { return s_.uiAccent == 0 ? s_.accentShade : s_.uiAccentShade; }

COLORREF ThemedUI::SwatchColor(const std::function<COLORREF(const ZhuinSettings&)>& custom, int code) const {
  EnsureSystemTheme();
  const COLORREF system = sysAccent_;
  if (code == kSwatchWindows) return system;
  if (code == kSwatchCustom) return custom ? custom(s_) : system;
  if (code == kSwatchSame) {  // the candidate window's accent, shade included
    COLORREF c = s_.accent == 7 ? s_.accentCustom : kAccentChoices[std::clamp(s_.accent, 0, 6)];
    CandidateWindow::PresetColors pr;
    if (c == CLR_INVALID) c = CandidateWindow::Preset(s_.palette, &pr) ? pr.accent : system;
    return ShadeColor(c, s_.accentShade);
  }
  return kAccentChoices[std::clamp(code, 0, 6)];
}

std::wstring ThemedUI::SwatchName(int code) const {
  static const wchar_t* const names[] = {L"", L"藍", L"青", L"綠", L"橙", L"紅", L"紫"};
  if (code == kSwatchWindows) return L"跟隨 Windows";
  if (code == kSwatchSame) return L"和候選字視窗相同";
  if (code == kSwatchCustom) return L"自訂";
  return code >= 1 && code <= 6 ? names[code] : L"";
}

int ThemedUI::SwatchAt(const Rect& k, size_t count, float x, float y) const {
  if (y < k.top - 4 || y >= k.bottom + 4) return -1;
  const float d = k.bottom - k.top, gap = 8;
  for (size_t j = 0; j < count; ++j) {
    const float left = k.left + (d + gap) * static_cast<float>(j);
    if (x >= left - gap / 2 && x < left + d + gap / 2) return static_cast<int>(j);
  }
  return -1;
}

bool ThemedUI::AnimationsOn() const {
  BOOL on = TRUE;
  SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
  return animate_ && s_.animations && on;
}

bool ThemedUI::UsesPreset() const {
  EnsureSystemTheme();
  CandidateWindow::PresetColors pr;
  return !(s_.theme == 0 && sysHighContrast_) && CandidateWindow::Preset(EffectivePalette(), &pr);
}

bool ThemedUI::Dark() const {
  EnsureSystemTheme();
  if (sysHighContrast_ && s_.theme == 0) return false;
  CandidateWindow::PresetColors pr;
  if (CandidateWindow::Preset(EffectivePalette(), &pr)) return pr.dark;
  if (s_.theme == 1) return false;
  if (s_.theme == 2) return true;
  return sysDark_;
}
