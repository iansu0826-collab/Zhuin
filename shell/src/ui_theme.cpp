#include "ui_theme.h"

#include <dwrite.h>

#include <algorithm>
#include <cmath>

#include "candidate_window.h"
#include "ui_util.h"

bool ThemedUI::InitDWrite(IDWriteFactory** dwrite, std::wstring* iconFont) {
  using DWCreate = HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
  auto create = reinterpret_cast<DWCreate>(reinterpret_cast<void*>(GetProcAddress(SystemLib(L"dwrite.dll"), "DWriteCreateFactory")));
  if (!create || FAILED(create(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dwrite))))
    return false;
  // Icons: Segoe Fluent Icons (Windows 11), else Segoe MDL2 Assets (Windows 10); same code points.
  *iconFont = L"Segoe MDL2 Assets";
  IDWriteFontCollection* fonts = nullptr;
  if (SUCCEEDED((*dwrite)->GetSystemFontCollection(&fonts, FALSE))) {
    UINT32 index = 0;
    BOOL exists = FALSE;
    if (SUCCEEDED(fonts->FindFamilyName(L"Segoe Fluent Icons", &index, &exists)) && exists) *iconFont = L"Segoe Fluent Icons";
    fonts->Release();
  }
  return true;
}

float ThemedUI::Measure(IDWriteFactory* dwrite, const std::wstring& s, IDWriteTextFormat* fmt) {
  IDWriteTextLayout* layout = nullptr;
  float w = 0;
  if (dwrite && SUCCEEDED(dwrite->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), fmt, 4096, 256, &layout))) {
    DWRITE_TEXT_METRICS m = {};
    if (SUCCEEDED(layout->GetMetrics(&m))) w = m.widthIncludingTrailingWhitespace;
    layout->Release();
  }
  return w;
}

float ThemedUI::MeasureWrapped(IDWriteFactory* dwrite, const std::wstring& s, IDWriteTextFormat* fmt, float width,
                               float minWidth) {
  IDWriteTextLayout* layout = nullptr;
  float h = 0;
  if (dwrite && SUCCEEDED(dwrite->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), fmt, std::max(width, minWidth),
                                                   10000, &layout))) {
    DWRITE_TEXT_METRICS m = {};
    if (SUCCEEDED(layout->GetMetrics(&m))) h = m.height;
    layout->Release();
  }
  return std::ceil(h);
}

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

ThemedUI::Palette ThemedUI::Colors() const {
  EnsureSystemTheme();
  const COLORREF white = RGB(255, 255, 255), black = RGB(0, 0, 0);
  auto onAccent = [&](COLORREF a) {
    const float l = 0.299f * GetRValue(a) + 0.587f * GetGValue(a) + 0.114f * GetBValue(a);
    return l > 150 ? black : white;
  };
  if (s_.theme == 0 && sysHighContrast_) {
    const COLORREF win = GetSysColor(COLOR_WINDOW), text = GetSysColor(COLOR_WINDOWTEXT), hl = GetSysColor(COLOR_HIGHLIGHT);
    return {win, win, win, text, text, text, hl, GetSysColor(COLOR_HIGHLIGHTTEXT),
            win, text, text, hl, hl, win, hl, win, win, text, text,
            1, 1, 1, 1, 1, 1, 0.3f, 0.5f, false, true};
  }
  const COLORREF chosen = EffectiveAccent();
  CandidateWindow::PresetColors pr;
  if (CandidateWindow::Preset(EffectivePalette(), &pr)) {  // a fixed palette, always opaque
    COLORREF accent = ShadeColor(chosen != CLR_INVALID ? chosen : pr.accent, EffectiveShade());
    if (pr.dark && chosen != CLR_INVALID) accent = MixColor(accent, white, 0.30f);
    const COLORREF card = pr.dark ? MixColor(pr.bg, white, 0.055f) : MixColor(pr.bg, white, 0.58f);
    const COLORREF rail = pr.dark ? MixColor(pr.bg, black, 0.16f) : MixColor(pr.bg, pr.text, 0.045f);
    return {MixColor(pr.bg, pr.text, pr.dark ? 0.0f : 0.025f),
            rail,
            card,
            MixColor(pr.bg, pr.text, pr.dark ? 0.14f : 0.10f),
            pr.text,
            pr.label,
            accent,
            onAccent(accent),
            pr.dark ? MixColor(pr.bg, white, 0.09f) : MixColor(pr.bg, white, 0.78f),
            MixColor(pr.bg, pr.text, pr.dark ? 0.22f : 0.18f),
            pr.dark ? RGB(255, 153, 164) : RGB(196, 43, 28),
            pr.text,
            pr.dark ? RGB(108, 203, 95) : RGB(15, 123, 15),
            pr.dark ? RGB(28, 56, 30) : RGB(223, 246, 221),
            pr.dark ? RGB(252, 225, 0) : RGB(157, 93, 0),
            pr.dark ? RGB(67, 53, 25) : RGB(255, 244, 206),
            pr.dark ? MixColor(pr.bg, white, 0.12f) : white,
            MixColor(pr.bg, pr.text, pr.dark ? 0.26f : 0.22f),
            MixColor(pr.bg, pr.text, pr.dark ? 0.36f : 0.30f),
            1, 1, 1, 1, 1, 1, pr.dark ? 0.06f : 0.045f, pr.dark ? 0.10f : 0.075f, pr.dark, false};
  }
  const COLORREF accent = ShadeColor(chosen != CLR_INVALID ? chosen : sysAccent_, EffectiveShade());
  if (Dark()) {
    const COLORREF a = MixColor(accent, white, 0.34f);
    Palette p = {RGB(32, 32, 32),   RGB(22, 22, 24),   RGB(43, 43, 43),   RGB(60, 60, 65),
                 white,             RGB(200, 200, 200), a,                onAccent(a),
                 RGB(55, 55, 55),   RGB(75, 75, 78),   RGB(255, 153, 164), white,
                 RGB(108, 203, 95), RGB(30, 58, 32),   RGB(252, 211, 77), RGB(68, 52, 22),
                 RGB(58, 58, 63),   RGB(86, 86, 94),   RGB(18, 18, 20),
                 1, 1, 1, 1, 1, 1, 0.055f, 0.085f, true, false};
    if (mica_) {  // Windows 11 dark tokens over the backdrop
      p.bgA = 0.0f;
      p.railBg = black, p.railA = 0.18f;
      p.card = white, p.cardA = 0.055f;
      p.cardBorder = black, p.cardBorderA = 0.10f;
      p.control = white, p.controlA = 0.065f;
      p.controlBorder = white, p.controlBorderA = 0.10f;
    }
    return p;
  }
  Palette p = {RGB(243, 243, 243), RGB(237, 239, 244), RGB(251, 251, 251), RGB(229, 229, 229),
               RGB(27, 27, 27),    RGB(96, 96, 96),    accent,             onAccent(accent),
               RGB(254, 254, 254), RGB(208, 208, 208), RGB(196, 43, 28),   black,
               RGB(15, 123, 15),   RGB(223, 246, 221), RGB(157, 93, 0),    RGB(255, 244, 206),
               RGB(252, 252, 254), RGB(204, 209, 218), RGB(178, 185, 196),
               1, 1, 1, 1, 1, 1, 0.045f, 0.065f, false, false};
  if (mica_) {  // Windows 11 light tokens over the backdrop
    p.bgA = 0.0f;
    p.railBg = black, p.railA = 0.032f;
    p.card = white, p.cardA = 0.72f;
    p.cardBorder = black, p.cardBorderA = 0.07f;
    p.control = white, p.controlA = 0.74f;
    p.controlBorder = black, p.controlBorderA = 0.12f;
  }
  return p;
}

void ThemedUI::EditColors(COLORREF* bg, COLORREF* text) const {
  EnsureSystemTheme();
  // Edit boxes are opaque child windows: the colour of a control over the window background.
  if (s_.theme == 0 && sysHighContrast_) {
    *bg = GetSysColor(COLOR_WINDOW);
    *text = GetSysColor(COLOR_WINDOWTEXT);
  } else if (UsesPreset()) {
    const Palette p = Colors();
    *bg = p.control;
    *text = p.text;
  } else if (Dark()) {
    *bg = RGB(45, 45, 45);
    *text = RGB(255, 255, 255);
  } else {
    *bg = RGB(253, 253, 253);
    *text = RGB(27, 27, 27);
  }
}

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

void ThemedUI::DrawSwatches(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, IDWriteTextFormat* iconSmallFmt,
                            IDWriteTextFormat* smallFmt, const Palette& p, const Rect& k,
                            const std::vector<int>& swatches, int sel, bool hot, int hoverSwatch,
                            const std::function<COLORREF(const ZhuinSettings&)>& customGet, float labelW) const {
  const float d = k.bottom - k.top, gap = 8.0f;
  for (size_t j = 0; j < swatches.size(); ++j) {
    const int code = swatches[j];
    const float cx = k.left + (d + gap) * static_cast<float>(j) + d / 2.0f, cy = (k.top + k.bottom) / 2.0f;
    const COLORREF sc = SwatchColor(customGet, code);
    const bool chosen = static_cast<int>(j) == sel, over = hot && hoverSwatch == static_cast<int>(j);
    const float r0 = d / 2.0f - (chosen ? 3.0f : over ? 0.5f : 1.5f);
    brush->SetColor(Color(sc));
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r0, r0), brush);
    brush->SetColor(Color(p.text, 0.15f));
    rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r0, r0), brush, 1.0f);
    const float l = 0.299f * GetRValue(sc) + 0.587f * GetGValue(sc) + 0.114f * GetBValue(sc);
    const COLORREF mark = l > 150 ? RGB(0, 0, 0) : RGB(255, 255, 255);
    if (code == kSwatchCustom) {  // a plus: pick any colour
      brush->SetColor(Color(mark, 0.9f));
      rt->DrawLine(D2D1::Point2F(cx - 4, cy), D2D1::Point2F(cx + 4, cy), brush, 1.6f);
      rt->DrawLine(D2D1::Point2F(cx, cy - 4), D2D1::Point2F(cx, cy + 4), brush, 1.6f);
    } else if (code == kSwatchSame) {  // the candidate window's colour: a link
      brush->SetColor(Color(mark));
      rt->DrawText(L"\xE71B", 1, iconSmallFmt, D2D1::RectF(cx - d / 2, cy - d / 2, cx + d / 2, cy + d / 2), brush,
                    static_cast<D2D1_DRAW_TEXT_OPTIONS>(D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT | D2D1_DRAW_TEXT_OPTIONS_CLIP));
    } else if (code == kSwatchWindows) {  // Windows' own accent: a small dot
      brush->SetColor(Color(mark, 0.85f));
      rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 2.5f, 2.5f), brush);
    }
    if (chosen) {  // a ring around the chosen colour
      brush->SetColor(Color(p.text));
      rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), d / 2.0f + 0.5f, d / 2.0f + 0.5f), brush, 2.0f);
    }
  }
  if (sel >= 0 && sel < static_cast<int>(swatches.size())) {
    const std::wstring name = SwatchName(swatches[sel]);
    smallFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    brush->SetColor(Color(p.sub));
    rt->DrawText(name.c_str(), static_cast<UINT32>(name.size()), smallFmt,
                  D2D1::RectF(k.left - labelW, k.top - 6, k.left - 12, k.bottom + 6), brush,
                  static_cast<D2D1_DRAW_TEXT_OPTIONS>(D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT | D2D1_DRAW_TEXT_OPTIONS_CLIP));
    smallFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
  }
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
