#include "tour_ui.h"

#include <d2d1.h>
#include <dwrite.h>

#include <algorithm>
#include <cmath>
#include <cwctype>

#include "candidate_window.h"

namespace {
const wchar_t kFont[] = L"Microsoft JhengHei UI";

constexpr float kHeroTitleSize = 22, kBrandSize = 16, kBodySize = 14.5f, kSmallSize = 12.5f, kHeaderSize = 14.5f;
constexpr float kKeySize = 12.0f, kIconSize = 16, kIconBigSize = 22;
constexpr float kRadius = 10, kCardRadius = 8, kToggleW = 40, kToggleH = 20;
constexpr double kStepMs = 240, kRailMs = 200, kToggleMs = 160, kBadgeMs = 300;

template <class T>
void Release(T*& p) {
  if (p) {
    p->Release();
    p = nullptr;
  }
}

HMODULE SystemLib(const wchar_t* name) { return LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32); }

D2D1_COLOR_F Color(COLORREF c, float a = 1.0f) {
  return D2D1::ColorF(GetRValue(c) / 255.0f, GetGValue(c) / 255.0f, GetBValue(c) / 255.0f, a);
}

COLORREF Mix(COLORREF a, COLORREF b, float t) {
  auto m = [t](int x, int y) { return static_cast<BYTE>(x + (y - x) * t + 0.5f); };
  return RGB(m(GetRValue(a), GetRValue(b)), m(GetGValue(a), GetGValue(b)), m(GetBValue(a), GetBValue(b)));
}

DWORD UserDword(const wchar_t* key, const wchar_t* name, DWORD fallback) {
  DWORD v = 0, size = sizeof(v);
  if (RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS) return v;
  return fallback;
}

bool HighContrast() {
  HIGHCONTRASTW hc = {sizeof(hc), 0, nullptr};
  return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON);
}

float WindowsTextScale() {
  const DWORD v = UserDword(L"Software\\Microsoft\\Accessibility", L"TextScaleFactor", 100);
  return std::clamp(static_cast<float>(v), 100.0f, 175.0f) / 100.0f;
}

D2D1_RECT_F R(const TourUI::Rect& r) { return D2D1::RectF(r.left, r.top, r.right, r.bottom); }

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

float Progress(double start, double ms) {
  if (start <= 0) return 1.0f;
  return static_cast<float>(std::clamp((NowMs() - start) / ms, 0.0, 1.0));
}

float EaseOut(float t) { return 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t); }

CandidateList SampleList(const ZhuinSettings& s) {
  auto label = [&](size_t idx) -> std::wstring {
    if (idx < s.selectKeys.size()) return std::wstring(1, s.selectKeys[idx]);
    return std::to_wstring(idx + 1);
  };
  CandidateList l;
  if (s.emojiUnnumbered)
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

}  // namespace

struct TourUI::Palette {
  COLORREF bg, railBg, card, cardBorder, text, sub, accent, onAccent;
  COLORREF control, controlBorder, hover;
  COLORREF success, successBg, warn, warnBg;
  COLORREF keyBg, keyBorder, keyShadow;
  float bgA, railA, cardA, cardBorderA, controlA, controlBorderA;
  float hoverAlpha, selectAlpha;
  bool dark, highContrast;
};

TourUI::TourUI() : sample_(std::make_unique<CandidateWindow>()) { s_ = LoadSettings(); }

TourUI::~TourUI() {
  ReleaseFormats();
  Release(dwrite_);
}

void TourUI::ReleaseFormats() {
  Release(heroTitleFmt_);
  Release(brandFmt_);
  Release(bodyFmt_);
  Release(bodyBoldFmt_);
  Release(smallFmt_);
  Release(smallBoldFmt_);
  Release(headerFmt_);
  Release(keyFmt_);
  Release(iconFmt_);
  Release(iconBigFmt_);
  Release(iconSmallFmt_);
  Release(wrapFmt_);
  Release(wrapSmallFmt_);
}

bool TourUI::Init() {
  using DWCreate = HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
  auto create = reinterpret_cast<DWCreate>(reinterpret_cast<void*>(GetProcAddress(SystemLib(L"dwrite.dll"), "DWriteCreateFactory")));
  if (!create || FAILED(create(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dwrite_))))
    return false;
  iconFont_ = L"Segoe MDL2 Assets";
  IDWriteFontCollection* fonts = nullptr;
  if (SUCCEEDED(dwrite_->GetSystemFontCollection(&fonts, FALSE))) {
    UINT32 index = 0;
    BOOL exists = FALSE;
    if (SUCCEEDED(fonts->FindFamilyName(L"Segoe Fluent Icons", &index, &exists)) && exists) iconFont_ = L"Segoe Fluent Icons";
    fonts->Release();
  }
  ts_ = WindowsTextScale();
  if (!CreateFormats()) return false;
  BuildSteps();
  completed_.assign(steps_.size(), false);
  textGoal_.assign(steps_.size(), false);
  keyGoal_.assign(steps_.size(), false);
  Layout();
  return true;
}

bool TourUI::CreateFormats() {
  ReleaseFormats();
  auto make = [this](const wchar_t* family, float size, DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT align,
                     IDWriteTextFormat** out) {
    if (FAILED(dwrite_->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                         size * ts_, L"zh-TW", out)))
      return false;
    (*out)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    (*out)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    (*out)->SetTextAlignment(align);
    return true;
  };
  const auto L = DWRITE_TEXT_ALIGNMENT_LEADING, C = DWRITE_TEXT_ALIGNMENT_CENTER;
  return make(kFont, kHeroTitleSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, L, &heroTitleFmt_) &&
         make(kFont, kBrandSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, L, &brandFmt_) &&
         make(kFont, kBodySize, DWRITE_FONT_WEIGHT_NORMAL, L, &bodyFmt_) &&
         make(kFont, kBodySize, DWRITE_FONT_WEIGHT_SEMI_BOLD, L, &bodyBoldFmt_) &&
         make(kFont, kSmallSize, DWRITE_FONT_WEIGHT_NORMAL, L, &smallFmt_) &&
         make(kFont, kSmallSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, L, &smallBoldFmt_) &&
         make(kFont, kHeaderSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, L, &headerFmt_) &&
         make(kFont, kKeySize, DWRITE_FONT_WEIGHT_SEMI_BOLD, C, &keyFmt_) &&
         make(iconFont_.c_str(), kIconSize, DWRITE_FONT_WEIGHT_NORMAL, C, &iconFmt_) &&
         make(iconFont_.c_str(), kIconBigSize, DWRITE_FONT_WEIGHT_NORMAL, C, &iconBigFmt_) &&
         make(iconFont_.c_str(), 12, DWRITE_FONT_WEIGHT_NORMAL, C, &iconSmallFmt_) &&
         make(kFont, kBodySize - 0.5f, DWRITE_FONT_WEIGHT_NORMAL, L, &wrapFmt_) &&
         SUCCEEDED(wrapFmt_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP)) &&
         SUCCEEDED(wrapFmt_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR)) &&
         SUCCEEDED(wrapFmt_->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, (kBodySize - 0.5f) * ts_ * 1.55f,
                                            (kBodySize - 0.5f) * ts_ * 1.22f)) &&
         make(kFont, kSmallSize, DWRITE_FONT_WEIGHT_NORMAL, L, &wrapSmallFmt_) &&
         SUCCEEDED(wrapSmallFmt_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP)) &&
         SUCCEEDED(wrapSmallFmt_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR)) &&
         SUCCEEDED(wrapSmallFmt_->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, kSmallSize * ts_ * 1.52f,
                                                 kSmallSize * ts_ * 1.20f));
}

void TourUI::ReloadSettings() {
  s_ = LoadSettings();
  sysThemeValid_ = false;
  Layout();
}

void TourUI::EnsureSystemTheme() const {
  if (sysThemeValid_) return;
  sysHighContrast_ = HighContrast();
  sysDark_ = UserDword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", 1) == 0;
  sysAccent_ = UserDword(L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", 0xFFC06700) & 0x00FFFFFF;
  sysThemeValid_ = true;
}

void TourUI::SetVersion(std::wstring version) {
  // InstalledVersion() returns "版本 0.17.0" or "開發版（...）"; keep a compact badge for the rail.
  if (version.rfind(L"版本 ", 0) == 0) version = L"v" + version.substr(3);
  else if (version.find(L"開發版") != std::wstring::npos) version = L"開發版";
  version_ = std::move(version);
}

void TourUI::SetSize(float wDip, float hDip) {
  w_ = wDip;
  h_ = hDip;
  Layout();
  ClampScroll();
}

bool TourUI::RefreshTextScale() {
  const float t = WindowsTextScale();
  if (t == ts_ || !dwrite_) return false;
  ts_ = t;
  CreateFormats();
  Layout();
  ClampScroll();
  return true;
}

void TourUI::SetStep(int step) {
  if (step < 0 || step >= StepCount()) return;
  if (step != step_ && AnimationsOn()) {
    railFrom_ = RailHighlightTop();
    railStart_ = stepStart_ = NowMs();
  }
  step_ = step;
  scroll_ = 0;
  hoverItem_ = -1;
  hoverSwatch_ = -1;
  choiceItem_ = -1;
  practiceText_.clear();
  textViaFill_ = false;
  if (!steps_[step].hasPractice) MarkCompleted(step);  // preview & summary steps count once viewed  // preview & summary steps count once viewed
  Layout();
}

bool TourUI::SetImeActive(bool active) {
  if (imeActive_ == active) return false;
  imeActive_ = active;
  if (active) MarkCompleted(0);
  return true;
}

void TourUI::SetDefaultDone(bool done) {
  defaultDone_ = done;
  if (done) MarkCompleted(0);
}

void TourUI::SetPracticeFocused(bool focused) { practiceFocused_ = focused; }

void TourUI::MarkCompleted(int step) {
  if (step < 0 || step >= static_cast<int>(completed_.size())) return;
  // Practice steps are earned only by doing the step's task (typed text + key combination);
  // flipping a setting or switching the IME on is not enough.
  if (steps_[step].hasPractice && !(textGoal_[step] && keyGoal_[step])) return;
  if (!completed_[step]) {
    completed_[step] = true;
    if (AnimationsOn()) {
      badgeStep_ = step;
      badgeStart_ = NowMs();
    }
  }
}

void TourUI::CheckGoals() {
  if (textGoal_[step_] && keyGoal_[step_]) MarkCompleted(step_);
}

bool TourUI::CanAdvance() const {
  if (step_ < 0 || step_ >= StepCount()) return false;
  return !steps_[step_].hasPractice || completed_[step_];
}

int TourUI::MaxReachableStep() const {
  // Steps can be revisited freely, but never jumped past a practice step that is not done yet.
  for (int i = 0; i < StepCount(); ++i)
    if (steps_[i].hasPractice && !completed_[i]) return i;
  return StepCount() - 1;
}

bool TourUI::OnCombo(Combo c) {
  if (c == Combo::None || step_ < 0 || step_ >= StepCount() || keyGoal_[step_]) return false;
  const auto& want = steps_[step_].goalCombos;
  if (std::find(want.begin(), want.end(), c) == want.end()) return false;
  keyGoal_[step_] = true;
  CheckGoals();
  return true;
}

int TourUI::CompletedCount() const {
  int n = 0;
  for (bool b : completed_)
    if (b) ++n;
  return n;
}

void TourUI::OnPracticeTextChanged(const std::wstring& text) {
  practiceText_ = text;
  if (step_ < 0 || step_ >= StepCount()) return;
  const StepDef& st = steps_[step_];
  if (textViaFill_) {
    // The sample put in by the fill button does not count; once the user edits it away, typing counts again.
    if (!st.practiceSample.empty() && text.find(st.practiceSample) != std::wstring::npos) return;
    textViaFill_ = false;
  }
  if (textGoal_[step_] || text.empty()) return;
  std::wstring hay = text;
  if (st.goalIgnoreCase)
    for (wchar_t& ch : hay) ch = static_cast<wchar_t>(std::towlower(ch));
  for (std::wstring needle : st.goalTexts) {
    if (st.goalIgnoreCase)
      for (wchar_t& ch : needle) ch = static_cast<wchar_t>(std::towlower(ch));
    if (!needle.empty() && hay.find(needle) != std::wstring::npos) {
      textGoal_[step_] = true;
      CheckGoals();
      return;
    }
  }
}

std::wstring TourUI::PracticeResetText() const {
  if (step_ < 0 || step_ >= StepCount()) return {};
  return steps_[step_].practiceSample;
}

std::wstring TourUI::PracticePlaceholder() const {
  if (step_ < 0 || step_ >= StepCount()) return {};
  return steps_[step_].practicePlaceholder;
}

bool TourUI::HasPractice() const { return step_ >= 0 && step_ < StepCount() && steps_[step_].hasPractice; }

bool TourUI::PracticeRect(Rect* out) const {
  if (!HasPractice()) return false;
  Rect r = practiceBox_;
  r.top -= scroll_;
  r.bottom -= scroll_;
  // Clip cleanly inside the viewport above the bottom footer so RichEdit never overlaps it.
  r.top = std::max(r.top, 4.0f);
  r.bottom = std::min(r.bottom, h_ - footerH_ - 4.0f);
  if (r.bottom - r.top < 22.0f) return false;
  *out = r;
  return true;
}

int TourUI::EffectivePalette() const {
  if (s_.uiPalette == 0) return s_.palette;
  return s_.uiPalette - 1;
}

COLORREF TourUI::EffectiveAccent() const {
  if (s_.uiAccent == 0) return s_.accent == 7 ? s_.accentCustom : kAccentChoices[std::clamp(s_.accent, 0, 6)];
  if (s_.uiAccent == 1) return CLR_INVALID;
  if (s_.uiAccent == 8) return s_.uiAccentCustom;
  return kAccentChoices[std::clamp(s_.uiAccent - 1, 0, 6)];
}

int TourUI::EffectiveShade() const { return s_.uiAccent == 0 ? s_.accentShade : s_.uiAccentShade; }

bool TourUI::UsesPreset() const {
  EnsureSystemTheme();
  CandidateWindow::PresetColors pr;
  return !(s_.theme == 0 && sysHighContrast_) && CandidateWindow::Preset(EffectivePalette(), &pr);
}

bool TourUI::Dark() const {
  EnsureSystemTheme();
  if (sysHighContrast_ && s_.theme == 0) return false;
  CandidateWindow::PresetColors pr;
  if (CandidateWindow::Preset(EffectivePalette(), &pr)) return pr.dark;
  if (s_.theme == 1) return false;
  if (s_.theme == 2) return true;
  return sysDark_;
}

bool TourUI::AnimationsOn() const {
  BOOL on = TRUE;
  SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
  return animate_ && s_.animations && on;
}

bool TourUI::Animating() const {
  return Progress(stepStart_, kStepMs) < 1.0f || Progress(railStart_, kRailMs) < 1.0f ||
         Progress(toggleStart_, kToggleMs) < 1.0f || Progress(badgeStart_, kBadgeMs) < 1.0f;
}

float TourUI::RailHighlightTop() const {
  const float target = railTop_ + railItemH_ * static_cast<float>(step_);
  const float e = EaseOut(Progress(railStart_, kRailMs));
  return railFrom_ + (target - railFrom_) * e;
}

TourUI::Palette TourUI::Colors() const {
  EnsureSystemTheme();
  const COLORREF white = RGB(255, 255, 255), black = RGB(0, 0, 0);
  auto onAccent = [&](COLORREF a) {
    const float l = 0.299f * GetRValue(a) + 0.587f * GetGValue(a) + 0.114f * GetBValue(a);
    return l > 150 ? black : white;
  };
  if (s_.theme == 0 && sysHighContrast_) {
    const COLORREF win = GetSysColor(COLOR_WINDOW), text = GetSysColor(COLOR_WINDOWTEXT), hl = GetSysColor(COLOR_HIGHLIGHT);
    return {win, win, win, text, text, text, hl, GetSysColor(COLOR_HIGHLIGHTTEXT),
            win, text, hl, hl, win, hl, win, win, text, text,
            1, 1, 1, 1, 1, 1, 0.3f, 0.5f, false, true};
  }
  const COLORREF chosen = EffectiveAccent();
  CandidateWindow::PresetColors pr;
  if (CandidateWindow::Preset(EffectivePalette(), &pr)) {
    COLORREF accent = ShadeColor(chosen != CLR_INVALID ? chosen : pr.accent, EffectiveShade());
    if (pr.dark && chosen != CLR_INVALID) accent = Mix(accent, white, 0.30f);
    const COLORREF card = pr.dark ? Mix(pr.bg, white, 0.055f) : Mix(pr.bg, white, 0.62f);
    const COLORREF rail = pr.dark ? Mix(pr.bg, black, 0.16f) : Mix(pr.bg, pr.text, 0.045f);
    return {Mix(pr.bg, pr.text, pr.dark ? 0.0f : 0.02f),
            rail,
            card,
            Mix(pr.bg, pr.text, pr.dark ? 0.15f : 0.11f),
            pr.text,
            pr.label,
            accent,
            onAccent(accent),
            pr.dark ? Mix(pr.bg, white, 0.10f) : Mix(pr.bg, white, 0.82f),
            Mix(pr.bg, pr.text, pr.dark ? 0.24f : 0.20f),
            pr.text,
            pr.dark ? RGB(108, 203, 95) : RGB(15, 123, 15),
            pr.dark ? RGB(28, 56, 30) : RGB(223, 246, 221),
            pr.dark ? RGB(252, 225, 0) : RGB(157, 93, 0),
            pr.dark ? RGB(67, 53, 25) : RGB(255, 244, 206),
            pr.dark ? Mix(pr.bg, white, 0.12f) : white,
            Mix(pr.bg, pr.text, pr.dark ? 0.26f : 0.22f),
            Mix(pr.bg, pr.text, pr.dark ? 0.36f : 0.30f),
            1, 1, 1, 1, 1, 1, pr.dark ? 0.06f : 0.045f, pr.dark ? 0.11f : 0.08f, pr.dark, false};
  }
  const COLORREF system = sysAccent_;
  const COLORREF accent = ShadeColor(chosen != CLR_INVALID ? chosen : system, EffectiveShade());
  if (Dark()) {
    const COLORREF a = Mix(accent, white, 0.32f);
    Palette p = {RGB(28, 28, 30),  RGB(22, 22, 24),   RGB(42, 42, 45),   RGB(60, 60, 65),
                 white,            RGB(194, 194, 200), a,                onAccent(a),
                 RGB(54, 54, 58),  RGB(78, 78, 84),   white,
                 RGB(108, 203, 95), RGB(30, 58, 32),  RGB(252, 211, 77), RGB(68, 52, 22),
                 RGB(58, 58, 63),  RGB(86, 86, 94),   RGB(18, 18, 20),
                 1, 1, 1, 1, 1, 1, 0.06f, 0.09f, true, false};
    if (mica_) {
      p.bgA = 0.0f;
      p.railBg = black, p.railA = 0.18f;
      p.card = white, p.cardA = 0.055f;
      p.cardBorder = white, p.cardBorderA = 0.09f;
      p.control = white, p.controlA = 0.07f;
      p.controlBorder = white, p.controlBorderA = 0.12f;
    }
    return p;
  }
  Palette p = {RGB(245, 246, 249), RGB(237, 239, 244), RGB(255, 255, 255), RGB(226, 229, 235),
               RGB(26, 28, 32),    RGB(94, 100, 110),  accent,             onAccent(accent),
               RGB(252, 252, 253), RGB(204, 208, 216), black,
               RGB(15, 123, 15),   RGB(223, 246, 221), RGB(157, 93, 0),    RGB(255, 244, 206),
               RGB(252, 252, 254), RGB(204, 209, 218), RGB(178, 185, 196),
               1, 1, 1, 1, 1, 1, 0.045f, 0.07f, false, false};
  if (mica_) {
    p.bgA = 0.0f;
    p.railBg = black, p.railA = 0.032f;
    p.card = white, p.cardA = 0.74f;
    p.cardBorder = black, p.cardBorderA = 0.075f;
    p.control = white, p.controlA = 0.78f;
    p.controlBorder = black, p.controlBorderA = 0.13f;
  }
  return p;
}

void TourUI::EditColors(COLORREF* bg, COLORREF* text) const {
  EnsureSystemTheme();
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

COLORREF TourUI::SwatchColor(const Item& it, int code) const {
  EnsureSystemTheme();
  const COLORREF system = sysAccent_;
  if (code == kSwatchWindows) return system;
  if (code == kSwatchCustom) return it.customGet ? it.customGet(s_) : system;
  return kAccentChoices[std::clamp(code, 0, 6)];
}

std::wstring TourUI::SwatchName(int code) const {
  static const wchar_t* const names[] = {L"", L"藍", L"青", L"綠", L"橙", L"紅", L"紫"};
  if (code == kSwatchWindows) return L"跟隨 Windows";
  if (code == kSwatchCustom) return L"自訂";
  return code >= 1 && code <= 6 ? names[code] : L"";
}

int TourUI::SwatchAt(const Item& it, float x, float y) const {
  const Rect& k = it.control;
  if (y < k.top - 4 || y >= k.bottom + 4) return -1;
  const float d = k.bottom - k.top, gap = 8.0f;
  for (size_t j = 0; j < it.swatches.size(); ++j) {
    const float left = k.left + (d + gap) * static_cast<float>(j);
    if (x >= left - gap / 2 && x < left + d + gap / 2) return static_cast<int>(j);
  }
  return -1;
}

void TourUI::BuildSteps() {
  steps_.clear();
  auto header = [](std::wstring t) {
    Item it{ItemKind::Header};
    it.title = std::move(t);
    return it;
  };
  auto toggle = [](const wchar_t* t, const wchar_t* d, bool ZhuinSettings::*f) {
    Item it{ItemKind::Toggle};
    it.title = t;
    it.desc = d;
    it.flag = f;
    return it;
  };
  auto choice = [](const wchar_t* t, const wchar_t* d, std::vector<std::wstring> opts,
                   std::function<int(const ZhuinSettings&)> get, std::function<void(ZhuinSettings&, int)> set) {
    Item it{ItemKind::Choice};
    it.title = t;
    it.desc = d;
    it.options = std::move(opts);
    it.get = std::move(get);
    it.set = std::move(set);
    return it;
  };
  auto slider = [](const wchar_t* t, const wchar_t* d, int lo, int hi, int step, const wchar_t* unit,
                   std::function<int(const ZhuinSettings&)> get, std::function<void(ZhuinSettings&, int)> set) {
    Item it{ItemKind::Slider};
    it.title = t;
    it.desc = d;
    it.min = lo;
    it.max = hi;
    it.step = step;
    it.unit = unit;
    it.get = std::move(get);
    it.set = std::move(set);
    return it;
  };
  auto swatches = [](const wchar_t* t, const wchar_t* d, std::vector<int> codes,
                     std::function<int(const ZhuinSettings&)> get, std::function<void(ZhuinSettings&, int)> set,
                     std::function<COLORREF(const ZhuinSettings&)> customGet,
                     std::function<void(ZhuinSettings&, COLORREF)> customSet) {
    Item it{ItemKind::Swatches};
    it.title = t;
    it.desc = d;
    it.swatches = std::move(codes);
    it.get = std::move(get);
    it.set = std::move(set);
    it.customGet = std::move(customGet);
    it.customSet = std::move(customSet);
    return it;
  };
  auto button = [](const wchar_t* t, const wchar_t* d, const wchar_t* label, Action a, bool primary = false) {
    Item it{ItemKind::Button};
    it.title = t;
    it.desc = d;
    it.button = label;
    it.action = a;
    it.primary = primary;
    return it;
  };
  auto guide = [](const wchar_t* icon, const wchar_t* t, const wchar_t* d, std::vector<std::wstring> keys = {}) {
    Item it{ItemKind::GuideCard};
    it.icon = icon;
    it.title = t;
    it.desc = d;
    it.keycaps = std::move(keys);
    return it;
  };
  auto indexOf = [](const std::vector<std::wstring>& opts, const std::wstring& v) {
    for (size_t i = 0; i < opts.size(); ++i)
      if (opts[i] == v) return static_cast<int>(i);
    return 0;
  };
  const std::vector<std::wstring> selectKeys = {L"123456789", L"1234567890", L"asdfghjkl"};

  // Step 1: 啟用與切換
  {
    StepDef st;
    st.icon = L"\xE765";  // KeyboardClassic
    st.railTitle = L"啟用與切換";
    st.heroTitle = L"歡迎使用 Zhuin 注音輸入法";
    st.heroDesc = L"只需幾分鐘實際體驗核心功能並決定常用開關，所有變更立即生效；想直接開始打字也能隨時按「略過」。";
    st.hasPractice = true;
    st.practicePrompt = L"按 Win+空白 切換到「注音 (Zhuin)」，在下方打出「你好」（su3cl3），再單按一次 Shift 體驗中英切換；兩項都完成才能進入下一步：";
    st.practicePlaceholder = L"點這裡打出「你好」（su3cl3），再單按 Shift…";
    st.goalTexts = {L"你好"};
    st.goalTextLabel = L"打出「你好」";
    st.goalCombos = {Combo::ShiftTap, Combo::WinSpace};
    st.goalKeyLabel = L"單按 Shift 或按 Win+空白";
    st.practiceHint = L"練習框已設為私密欄位，在這裡試打不會影響你日後的學習紀錄。";
    st.shortcuts = {
        {{L"Win", L"空白"}, L"+", L"切換到 Zhuin"},
        {{L"Shift"}, L"+", L"單按切換中文／英文"},
    };
    st.items = {
        header(L"初步設定"),
        button(L"設為 Windows 預設輸入法", L"讓每個新開的程式一開始就用 Zhuin，不必每次重新切換", L"設為預設", Action::MakeDefault, true),
        toggle(L"預設為中文模式", L"開啟新視窗時直接進入中文輸入；單按 Shift 可隨時切換中英", &ZhuinSettings::startChinese),
        toggle(L"記住每個程式的中英模式", L"切過的程式下次沿用；終端機與程式編輯器（VS Code、PowerShell…）預設英文",
               &ZhuinSettings::appModes),
    };
    steps_.push_back(std::move(st));
  }

  // Step 2: 整句打字、改錯與重新轉換
  {
    StepDef st;
    st.icon = L"\xE8BD";  // Message / sentence
    st.railTitle = L"整句與重新轉換";
    st.heroTitle = L"連續打一整句，打錯隨時回頭改";
    st.heroDesc = L"不必逐字選字：用大千鍵盤一口氣打完一整句，三連語言模型＋精簡神經網路自動依最多 64 字前文選對字。";
    st.hasPractice = true;
    st.practicePrompt = L"在下方打出整句「今天天氣很好」（rup wu0 wu0 fu4cp3cl3），可用 ← → ↓ 改字；送出後把游標放在句中按 Ctrl+Alt+R 叫回重新選字：";
    st.goalTexts = {L"今天天氣很好"};
    st.goalTextLabel = L"打出「今天天氣很好」";
    st.goalCombos = {Combo::CtrlAltR};
    st.goalKeyLabel = L"按 Ctrl+Alt+R 重新轉換";
    st.practicePlaceholder = L"試打一整句，例如：今天天氣很好（聲調：3ˇ 4ˋ 6ˊ 7˙ 一聲空白）";
    st.practiceSample = L"今天天氣很好";
    st.practiceSampleLabel = L"填入重新轉換測試句";
    st.practiceHint = L"組字中按 ↑ 可直接送出注音符號（例如 su3cl3 + ↑ = ㄋㄧˇㄏㄠˇ）；已送出的字按 Ctrl+Alt+R 就能拉回重選。";
    st.shortcuts = {
        {{L"←", L"→", L"↓"}, L" ", L"移動詞組並開候選"},
        {{L"Ctrl", L"Alt", L"R"}, L"+", L"已送出的字重新轉換"},
        {{L"↑"}, L"+", L"組字中直接送注音"},
    };
    st.items = {
        header(L"智慧選字與容錯開關"),
        toggle(L"神經網路選字", L"以 10 MB 離線蒸餾神經網路結合最多 64 字前文重排整句，大幅減少手動選字",
               &ZhuinSettings::rerank),
        toggle(L"按到相鄰的鍵自動容錯", L"注音按到旁邊同類鍵也找得到（例如 ㄎㄧˇㄏㄠˇ 自動修正為「你好」）",
               &ZhuinSettings::typoAdjacent),
        toggle(L"輕聲字可用本調輸入", L"「這個」「桌子」照本調打 ㄓㄜˋ ㄍㄜˋ 也能自動選對，打輕聲仍最優先",
               &ZhuinSettings::lightTone),
        toggle(L"免打聲調輸入", L"連續打注音可省略聲調（符號級自動斷音，可補按聲調／空白限縮）；注意：與「中英混打」純小寫互不相容（僅保留 Shift＋大寫開頭英文）",
               &ZhuinSettings::toneless),
    };
    steps_.push_back(std::move(st));
  }

  // Step 3: 中英混打、數字、Emoji 與聯想詞
  {
    StepDef st;
    st.icon = L"\xE76E";  // Emoji2
    st.railTitle = L"中英、數字與聯想";
    st.heroTitle = L"不用切模式，中英、數字與 Emoji 一次打";
    st.heroDesc = L"中文模式下可直接打英文與數字，數字還能一鍵轉大寫國字；開啟聯想詞後，送出字詞自動預測下一個詞。";
    st.hasPractice = true;
    st.practicePrompt = L"不切模式直接打出「我想買iPhone」，再打「2025」按 ↓ 看中文大寫數字（打「謝謝」按 ↓ 可看 Emoji）：";
    st.goalTexts = {L"iPhone"};
    st.goalIgnoreCase = true;
    st.goalTextLabel = L"打出「iPhone」";
    st.goalCombos = {Combo::Down};
    st.goalKeyLabel = L"組字時按 ↓ 開候選";
    st.practicePlaceholder = L"試打：iPhone、release對吧、2025（再按 ↓）、謝謝…";
    st.practiceHint = L"so、go、up 等剛好是合法注音的短英文按 ↓ 可選；開啟下方「聯想詞」後，送出中文就會跳出下一詞預測。";
    st.shortcuts = {
        {{L"2025", L"↓"}, L"→", L"轉中文／大寫數字"},
        {{L"Shift", L"1–9"}, L"+", L"選取聯想詞（開啟時）"},
    };
    st.items = {
        header(L"混打與進階候選設定"),
        toggle(L"中英混打", L"中文模式下拼不成注音的字母自動轉為英文（與「免打聲調輸入」的純小寫模式互不相容；開啟免打聲調時僅保留 Shift＋大寫開頭英文）",
               &ZhuinSettings::mixedEnglish),
        toggle(L"數字鍵自動判斷", L"按第一排先顯示數字；2025、1043、3.14 等自動輸出數字，組出注音自動轉中文", &ZhuinSettings::numbers),
        toggle(L"獨立數字按空白優先輸出數字", L"單打 5、10、20 等按空白優先出數字（句中「上班」仍為中文，按 ↓ 可換一聲漢字）",
               &ZhuinSettings::numbersFirst),
        toggle(L"Emoji 候選", L"在候選清單中顯示與詞語相關的彩色 Emoji（如「謝謝」→ 🙏）", &ZhuinSettings::emoji),
        toggle(L"Emoji 不佔選字鍵", L"數字鍵 1–9 保留給文字，Emoji 排在下方用方向鍵或滑鼠選", &ZhuinSettings::emojiUnnumbered),
        toggle(L"聯想詞（下一詞預測）", L"Enter 送出後依最多 64 字前文預測下一個詞，用 Shift＋選字鍵選取",
               &ZhuinSettings::assoc),
    };
    steps_.push_back(std::move(st));
  }

  // Step 4: 標點、括號配對與全半形
  {
    StepDef st;
    st.icon = L"\xE8C1";  // Characters / punctuation
    st.railTitle = L"標點、括號與全半形";
    st.heroTitle = L"順手的中文標點、自動括號與符號表";
    st.heroDesc = L"支援華碩風格 Ctrl 快速標點、左括號自動配對並於送出後自動跳出右括號，還有內建工程符號與希臘字母表。";
    st.hasPractice = true;
    st.practicePrompt = L"按 Ctrl+, 打出全形逗號「，」；也可以試 Ctrl+[（括號清單）、直接打 ( 體驗括號配對，或按 ` 打開符號選單：";
    st.goalTexts = {L"，"};
    st.goalTextLabel = L"打出全形逗號「，」";
    st.goalCombos = {Combo::CtrlComma};
    st.goalKeyLabel = L"按 Ctrl+,";
    st.practicePlaceholder = L"試試：Ctrl+,  Ctrl+.  Ctrl+[  (括號配對)  或按 ` 鍵開符號選單…";
    st.practiceHint = L"中文模式預設「半形空白＋全形 Ctrl 標點」，打程式與日常中文兩相宜；Shift+空白 可隨時切換全／半形。";
    st.shortcuts = {
        {{L"Ctrl", L","}, L"+", L"，"},
        {{L"Ctrl", L"["}, L"+", L"「 括號清單"},
        {{L"`"}, L"+", L"符號選單"},
        {{L"Shift", L"空白"}, L"+", L"全形／半形"},
    };
    st.items = {
        header(L"標點與全半形設定"),
        toggle(L"使用中文標點（Ctrl 快速標點）", L"Ctrl+, . ' ; 輸出 ，。、；，Ctrl+[ ] 放入「」並開括號清單",
               &ZhuinSettings::chinesePunct),
        toggle(L"中文半形模式維持全形標點", L"中文半形時空白為半形，但 Ctrl 快速標點仍輸出全形中文標點",
               &ZhuinSettings::halfWidthFullPunct),
        toggle(L"中文模式預設全形", L"開啟後中文模式空白、符號與英數皆為全形（傳統注音習慣）",
               &ZhuinSettings::startFullWidth),
        toggle(L"括號自動配對", L"打「（【( 等左括號自動補右括號，輸入完按 Enter 游標自動跳到右括號後",
               &ZhuinSettings::autoPair),
        toggle(L"輸入標點時一併送出", L"按下標點鍵時把組字區的文字連同標點一起送出", &ZhuinSettings::commitOnPunct),
    };
    steps_.push_back(std::move(st));
  }

  // Step 5: 個人習慣與詞彙學習
  {
    StepDef st;
    st.icon = L"\xE8F1";  // Library / words
    st.railTitle = L"個人習慣與學習";
    st.heroTitle = L"依你的發音習慣與用字偏好微調";
    st.heroDesc = L"決定「台／臺」、簡繁與模糊音；選過的字詞會自動記住，候選字按右鍵也能一鍵加入自訂詞彙或清除單詞紀錄。";
    st.hasPractice = true;
    st.practicePrompt = L"打出「台灣」（w96j0）感受台／臺設定，組字時按 ↓ 打開候選清單，在候選字上按右鍵可看快捷選單；開啟下方模糊音後也可試打 ㄒㄧㄥ ㄨㄣˊ（新聞）：";
    st.goalTexts = {L"台灣", L"臺灣"};
    st.goalTextLabel = L"打出「台灣」";
    st.goalCombos = {Combo::Down};
    st.goalKeyLabel = L"組字時按 ↓ 開候選";
    st.practicePlaceholder = L"試打：台灣、台北，或開啟 ㄣ／ㄥ 後打 ㄒㄧㄥ ㄨㄣˊ…";
    st.practiceHint = L"「選取組字區的字加入自訂詞彙」開啟時（預設），打字未送出前按 Shift+←→ 框選再按 Enter 即可直接建詞。";
    st.shortcuts = {
        {{L"右鍵"}, L"+", L"候選字加入自訂詞／清紀錄"},
        {{L"Shift", L"←", L"→"}, L" ", L"選取組字區加自訂詞"},
    };
    st.items = {
        header(L"用字與學習習慣"),
        toggle(L"用「台」不用「臺」", L"台灣、台北、舞台一律出「台」；關閉則照辭典寫法出「臺」", &ZhuinSettings::tai),
        toggle(L"根據選字調整候選順序", L"記住你選過的字詞與詞語接續，改選過的詞在其他句子也優先", &ZhuinSettings::learn),
        toggle(L"選取組字區的字加入自訂詞彙", L"組字時按 Shift+←→ 選取字詞，按 Enter 送出並記住該讀音（預設開啟）",
               &ZhuinSettings::selectToWord),
        toggle(L"輸出簡體字", L"照常打注音、看繁體候選，送出時自動轉成簡體（工作列右鍵也能切換）",
               &ZhuinSettings::simplified),
        header(L"模糊音（分不清的音，打哪一個都找得到）"),
        toggle(L"ㄣ／ㄥ 模糊音", L"例如 ㄒㄧㄥ ㄨㄣˊ 也能選到「新聞」、ㄓㄣ 找得到「蒸」", &ZhuinSettings::fuzzyEnEng),
        toggle(L"ㄓ／ㄗ 模糊音", L"例如 ㄗˋ 也找得到「至」", &ZhuinSettings::fuzzyZhZ),
        toggle(L"ㄔ／ㄘ 模糊音", L"例如 ㄘ 也找得到「吃」", &ZhuinSettings::fuzzyChC),
        toggle(L"ㄕ／ㄙ 模糊音", L"例如 ㄙˋ 也找得到「是」", &ZhuinSettings::fuzzyShS),
    };
    steps_.push_back(std::move(st));
  }

  // Step 6: 候選字視窗外觀
  {
    StepDef st;
    st.icon = L"\xE790";  // Color / appearance
    st.railTitle = L"候選字視窗外觀";
    st.heroTitle = L"挑一個看得最順眼的候選字視窗";
    st.heroDesc = L"下方預覽會即時呈現候選視窗的實際外觀，調整排列方式、配色、輔色、字級與選字鍵，馬上找到你的最愛。";
    st.hasPractice = false;
    st.hasPreview = true;
    st.items = {
        header(L"外觀與操作設定"),
        choice(L"排列方式", L"候選字一列一個（直式），或排成一橫列（橫式）", {L"直式", L"橫式"},
               [](const ZhuinSettings& s) { return s.layout; }, [](ZhuinSettings& s, int i) { s.layout = i; }),
        choice(L"深淺色外觀", L"跟隨 Windows 系統主題，或指定淺色／深色", {L"跟隨 Windows", L"淺色", L"深色"},
               [](const ZhuinSettings& s) { return s.theme; }, [](ZhuinSettings& s, int i) { s.theme = i; }),
        choice(L"配色風格", L"跟隨系統外觀，或選一組固定質感配色", {L"跟隨外觀", L"紙本", L"深海", L"高彩度"},
               [](const ZhuinSettings& s) { return s.palette; }, [](ZhuinSettings& s, int i) { s.palette = i; }),
        swatches(L"輔色", L"反白選取條、讀音標籤、頁碼圓點與按鈕顏色",
                 {kSwatchWindows, 1, 2, 3, 4, 5, 6, kSwatchCustom},
                 [](const ZhuinSettings& s) { return s.accent; }, [](ZhuinSettings& s, int i) { s.accent = i; },
                 [](const ZhuinSettings& s) { return s.accentCustom; },
                 [](ZhuinSettings& s, COLORREF c) { s.accentCustom = c; }),
        slider(L"候選字字型大小", L"滑動調整候選字的顯示大小", 12, 28, 1, L" 點",
               [](const ZhuinSettings& s) { return s.fontSize; }, [](ZhuinSettings& s, int v) { s.fontSize = v; }),
        toggle(L"壓克力半透明背景", L"Windows 11 專屬霧面毛玻璃背景，透出後方視窗", &ZhuinSettings::acrylic),
        choice(L"選字鍵", L"選擇候選字時使用的按鍵配置", selectKeys,
               [selectKeys, indexOf](const ZhuinSettings& s) { return indexOf(selectKeys, s.selectKeys); },
               [selectKeys](ZhuinSettings& s, int i) {
                 s.selectKeys = selectKeys[i];
                 s.perPage = std::min<int>(s.perPage, static_cast<int>(s.selectKeys.size()));
               }),
    };
    steps_.push_back(std::move(st));
  }

  // Step 7: 設定程式快速導覽與完成
  {
    StepDef st;
    st.icon = L"\xE713";  // Settings
    st.railTitle = L"如何使用設定";
    st.heroTitle = L"準備完成！日後如何調整設定與查說明";
    st.heroDesc = L"你剛才調整的項目已經自動存檔生效。之後隨時可以透過下面三個方式微調任何細節、新增自訂詞或備份資料：";
    st.hasPractice = false;
    st.items = {
        guide(L"\xE90F", L"最快入口：工作列「中／英」圖示按右鍵 →「設定…」",
              L"工作列右下角左鍵可直接切中／英；右鍵選單可快速切換全形、中文標點、輸出簡體、編輯自訂詞彙，或直接打開完整設定。"),
        guide(L"\xE713", L"完整設定：開始功能表搜尋「Zhuin 設定」",
              L"內含「一般」「候選字視窗」「智慧輸入」「標點與全形」「詞彙與學習」等完整項目；「快速上手」分頁也能隨時重新開啟這個導覽。"),
        guide(L"\xE897", L"忘記快捷鍵？在設定視窗隨時按 F1 搜尋說明",
              L"內建 52 個主題，支援模糊搜尋（打「全形」「刪詞」「免打聲調」或拼錯字都找得到），不用上網查手冊。",
              {L"F1"}),
        guide(L"\xE72E", L"即時生效、一鍵備份移轉、輸入法不連網",
              L"輸入法不連線到網路，只有你同意後，更新程式才會檢查新版本；任何設定改完「下一個按鍵」立即生效。設定、自訂詞、快捷文字與學習紀錄都放在 %APPDATA%\\Zhuin，換電腦時到「詞彙與學習 → 匯出」就能完整帶走。"),
    };
    steps_.push_back(std::move(st));
  }
}

float TourUI::GoalChipWidth(const std::wstring& label) const { return Measure(L"✓ " + label, smallBoldFmt_) + 24.0f; }

float TourUI::Measure(const std::wstring& s, IDWriteTextFormat* fmt) const {
  IDWriteTextLayout* layout = nullptr;
  float w = 0;
  if (dwrite_ && SUCCEEDED(dwrite_->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), fmt, 4096, 256, &layout))) {
    DWRITE_TEXT_METRICS m = {};
    if (SUCCEEDED(layout->GetMetrics(&m))) w = m.widthIncludingTrailingWhitespace;
    layout->Release();
  }
  return w;
}

float TourUI::MeasureWrapped(const std::wstring& s, IDWriteTextFormat* fmt, float width) const {
  IDWriteTextLayout* layout = nullptr;
  float h = 0;
  if (dwrite_ &&
      SUCCEEDED(dwrite_->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), fmt, std::max(width, 60.0f), 10000, &layout))) {
    DWRITE_TEXT_METRICS m = {};
    if (SUCCEEDED(layout->GetMetrics(&m))) h = m.height;
    layout->Release();
  }
  return std::ceil(h);
}

float TourUI::ItemTextRight(const Item& it) const {
  switch (it.kind) {
    case ItemKind::Toggle:
      return it.control.left - (Measure(L"開啟", smallFmt_) + 26.0f);
    case ItemKind::Slider:
      return it.control.left - (Measure(L"100 點", smallBoldFmt_) + 26.0f);
    case ItemKind::Swatches:
      return it.control.left - (Measure(L"跟隨 Windows", smallFmt_) + 24.0f);
    default:
      return it.control.left - 18.0f;
  }
}

void TourUI::Layout() {
  if (steps_.empty() || !dwrite_) return;
  railW_ = std::round(std::clamp(w_ * 0.25f, 224.0f, 268.0f));
  railTop_ = std::round(std::min(108.0f, 88.0f * ts_));
  railItemH_ = std::round(std::clamp((h_ - railTop_ - 110.0f) / static_cast<float>(steps_.size()), 38.0f, 58.0f));
  footerH_ = std::round(64.0f * std::min(ts_, 1.2f));

  // Rail skip button
  skipRailBtn_ = {16.0f, h_ - 44.0f, railW_ - 16.0f, h_ - 14.0f};

  // Footer buttons (right side)
  const float fTop = h_ - footerH_;
  const float btnH = 36.0f * std::min(ts_, 1.2f);
  const float btnY = fTop + (footerH_ - btnH) / 2.0f;
  const float marginL = 28.0f, marginR = 28.0f;
  const float prevW = std::max(104.0f, Measure(L"← 上一步", bodyFmt_) + 32.0f);
  prevBtn_ = {railW_ + marginL, btnY, railW_ + marginL + prevW, btnY + btnH};

  const bool isLast = step_ == StepCount() - 1;
  const std::wstring nextText = isLast ? L"完成並開始使用" : L"下一步 →";
  const std::wstring secText = isLast ? L"開啟完整設定" : L"略過導覽";
  const float nextW = std::max(isLast ? 148.0f : 116.0f, Measure(nextText, bodyBoldFmt_) + 36.0f);
  const float secW = std::max(isLast ? 128.0f : 92.0f, Measure(secText, bodyFmt_) + 28.0f);
  nextBtn_ = {w_ - marginR - nextW, btnY, w_ - marginR, btnY + btnH};
  skipFooterBtn_ = {nextBtn_.left - 12.0f - secW, btnY, nextBtn_.left - 12.0f, btnY + btnH};

  // Main content column (content coordinates before scroll)
  const float left = railW_ + marginL;
  const float right = std::min(w_ - marginR, left + 760.0f);
  const float colW = std::max(320.0f, right - left);
  float y = 24.0f;

  StepDef& st = steps_[step_];

  // 1. Hero banner card
  const float heroTextW = colW - 88.0f;
  const float heroDescH = MeasureWrapped(st.heroDesc, wrapSmallFmt_, heroTextW);
  const float heroH = std::max(82.0f * ts_, 50.0f * ts_ + heroDescH + 14.0f);
  heroRect_ = {left, y, right, y + heroH};
  y += heroH + 12.0f;

  // 2. Interactive playground card (steps 0..4)
  practiceCard_ = practiceBox_ = practiceBtn1_ = practiceBtn2_ = switchImeBtn_ = {};
  if (st.hasPractice) {
    const float cardTop = y;
    float py = y + 16.0f;
    // Header row (badge + optional Switch IME button on step 0)
    if (step_ == 0) {
      const float swW = std::max(Measure(L"立即切換到 Zhuin", smallBoldFmt_), Measure(L"已啟用 Zhuin", smallBoldFmt_)) + 26.0f;
      switchImeBtn_ = {right - 16.0f - swW, py - 2.0f, right - 16.0f, py + 26.0f};
    }
    py += 30.0f;
    // Prompt text
    py += MeasureWrapped(st.practicePrompt, wrapFmt_, colW - 36.0f) + 10.0f;
    // Goal chips (text goal + key goal); wrap to two rows when the column is narrow
    goalsTop_ = py;
    if (!st.goalTexts.empty() || !st.goalCombos.empty()) {
      const float chipH = 26.0f * ts_;
      const bool twoRows = GoalChipWidth(st.goalTextLabel) + 8.0f + GoalChipWidth(st.goalKeyLabel) > colW - 36.0f;
      py += (twoRows ? chipH * 2 + 6.0f : chipH) + 10.0f;
    }
    // Keycap shortcuts row
    if (!st.shortcuts.empty()) {
      float kx = left + 18.0f;
      int rows = 1;
      for (const ShortcutTip& tip : st.shortcuts) {
        float wTip = 0;
        for (size_t i = 0; i < tip.keys.size(); ++i) {
          wTip += std::max(26.0f, Measure(tip.keys[i], keyFmt_) + 14.0f);
          if (i + 1 < tip.keys.size()) wTip += (tip.joiner == L" " ? 5.0f : 14.0f);
        }
        wTip += 8.0f + Measure(tip.label, smallFmt_) + 18.0f;
        if (kx > left + 18.0f && kx + wTip > right - 18.0f) {
          kx = left + 18.0f;
          ++rows;
        }
        kx += wTip;
      }
      py += rows * (30.0f * ts_) + 6.0f;
    }
    // Practice RichEdit box
    const float boxH = step_ == 0 ? 46.0f * ts_ : 58.0f * ts_;
    practiceBox_ = {left + 18.0f, py, right - 18.0f, py + boxH};
    py += boxH + 8.0f;

    // Action utility buttons + hint row
    const float uBtnH = 26.0f * std::min(ts_, 1.15f);
    float bx = right - 18.0f;
    const float clearW = Measure(L"清空重試", smallFmt_) + 22.0f;
    practiceBtn2_ = {bx - clearW, py, bx, py + uBtnH};
    bx = practiceBtn2_.left - 8.0f;
    if (!st.practiceSample.empty()) {
      const float fillW = Measure(st.practiceSampleLabel, smallBoldFmt_) + 22.0f;
      practiceBtn1_ = {bx - fillW, py, bx, py + uBtnH};
      bx = practiceBtn1_.left - 12.0f;
    }
    const float hintW = std::max(140.0f, bx - (left + 18.0f));
    const float hintH = MeasureWrapped(st.practiceHint, wrapSmallFmt_, hintW);
    py += std::max(uBtnH, hintH) + 12.0f;

    practiceCard_ = {left, cardTop, right, py};
    y = py + 12.0f;
  }

  // 3. Live CandidateWindow preview stage (step 5)
  previewCard_ = {};
  if (st.hasPreview) {
    CandidateWindow::Style cst = CandidateStyle(s_);
    cst.zoom = false;
    sample_->SetFontSize(s_.fontSize);
    sample_->SetStyle(cst);
    previewW_ = 0;
    previewH_ = 0;
    sample_->DrawSample(nullptr, SampleList(s_), 0, 0, &previewW_, &previewH_);
    const float avail = std::max(120.0f, colW - 36.0f);
    const float scale = previewW_ > avail && previewW_ > 0 ? avail / previewW_ : 1.0f;
    const float stageH = std::max(150.0f, previewH_ * scale + 56.0f);
    previewCard_ = {left, y, right, y + stageH};
    y += stageH + 16.0f;
  }

  // 4. Setting items / Guide cards
  for (size_t i = 0; i < st.items.size(); ++i) {
    Item& it = st.items[i];
    if (it.kind == ItemKind::Header) {
      if (i > 0) y += 10.0f;
      it.card = {left, y, right, y + 26.0f * ts_};
      y = it.card.bottom + 6.0f;
      continue;
    }
    if (it.kind == ItemKind::GuideCard) {
      const float textW = colW - 84.0f - (it.keycaps.empty() ? 0.0f : 56.0f);
      const float descH = MeasureWrapped(it.desc, wrapSmallFmt_, textW);
      const float h = std::max(74.0f * ts_, 36.0f * ts_ + descH + 22.0f);
      it.card = {left, y, right, y + h};
      y += h + 10.0f;
      continue;
    }
    // Control cards (Toggle, Choice, Slider, Swatches, Button): position control first so
    // ItemTextRight(it) gives the exact non-overlapping width for title & wrapped description.
    float ctrlW = 110.0f;
    if (it.kind == ItemKind::Toggle) {
      ctrlW = kToggleW;
    } else if (it.kind == ItemKind::Choice) {
      float mw = 90.0f;
      for (const auto& o : it.options) mw = std::max(mw, Measure(o, bodyFmt_));
      ctrlW = std::min(colW * 0.42f, mw + 48.0f);
    } else if (it.kind == ItemKind::Slider) {
      ctrlW = 150.0f;
    } else if (it.kind == ItemKind::Swatches) {
      const float d = 22.0f, gap = 8.0f;
      ctrlW = static_cast<float>(it.swatches.size()) * (d + gap) - gap;
    } else if (it.kind == ItemKind::Button) {
      float bw = Measure(it.button, bodyBoldFmt_);
      if (it.action == Action::MakeDefault) bw = std::max(bw, Measure(L"✓ 已設為預設", bodyBoldFmt_));
      ctrlW = std::max(108.0f, bw + 34.0f);
    }
    it.control.left = right - 18.0f - ctrlW;
    it.control.right = right - 18.0f;

    const float textW = std::max(120.0f, ItemTextRight(it) - (left + 18.0f));
    const float descH = it.desc.empty() ? 0.0f : MeasureWrapped(it.desc, wrapSmallFmt_, textW);
    const float cardH = std::max(58.0f * ts_, 32.0f * ts_ + descH + 20.0f);
    it.card = {left, y, right, y + cardH};
    const float cy = (it.card.top + it.card.bottom) / 2.0f;

    if (it.kind == ItemKind::Toggle) {
      it.control.top = cy - kToggleH / 2.0f;
      it.control.bottom = cy + kToggleH / 2.0f;
    } else if (it.kind == ItemKind::Choice) {
      const float ch = 32.0f * std::min(ts_, 1.15f);
      it.control.top = cy - ch / 2.0f;
      it.control.bottom = cy + ch / 2.0f;
    } else if (it.kind == ItemKind::Slider) {
      it.control.top = cy - 10.0f;
      it.control.bottom = cy + 10.0f;
    } else if (it.kind == ItemKind::Swatches) {
      const float d = 22.0f;
      it.control.top = cy - d / 2.0f;
      it.control.bottom = cy + d / 2.0f;
    } else if (it.kind == ItemKind::Button) {
      const float bh = 32.0f * std::min(ts_, 1.15f);
      it.control.top = cy - bh / 2.0f;
      it.control.bottom = cy + bh / 2.0f;
    }
    const bool nextGrouped = i + 1 < st.items.size() && st.items[i + 1].kind != ItemKind::Header &&
                             st.items[i + 1].kind != ItemKind::GuideCard;
    y += cardH + (nextGrouped ? 3.0f : 12.0f);
  }

  contentEnd_ = y + 20.0f;
}

float TourUI::ContentHeight() const { return contentEnd_; }

void TourUI::ClampScroll() {
  const float viewH = std::max(1.0f, h_ - footerH_);
  scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, ContentHeight() - viewH));
}

void TourUI::Draw(ID2D1RenderTarget* rt) {
  if (!rt || !dwrite_ || steps_.empty()) return;
  const Palette p = Colors();
  ID2D1SolidColorBrush* brush = nullptr;
  if (FAILED(rt->CreateSolidColorBrush(Color(p.text), &brush))) return;

  auto fillRound = [&](const Rect& r, float rad, COLORREF c, float a = 1.0f) {
    brush->SetColor(Color(c, a));
    rt->FillRoundedRectangle(D2D1::RoundedRect(R(r), rad, rad), brush);
  };
  auto strokeRound = [&](const Rect& r, float rad, COLORREF c, float a = 1.0f, float w = 1.0f) {
    brush->SetColor(Color(c, a));
    const float h = w / 2.0f;
    rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + h, r.top + h, r.right - h, r.bottom - h), rad, rad), brush, w);
  };
  auto text = [&](const std::wstring& s, IDWriteTextFormat* fmt, const Rect& r, COLORREF c, float a = 1.0f) {
    brush->SetColor(Color(c, a));
    rt->DrawTextW(s.c_str(), static_cast<UINT32>(s.size()), fmt, R(r), brush,
                  static_cast<D2D1_DRAW_TEXT_OPTIONS>(D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT | D2D1_DRAW_TEXT_OPTIONS_CLIP));
  };
  auto centered = [&](const std::wstring& s, IDWriteTextFormat* fmt, const Rect& r, COLORREF c, float a = 1.0f) {
    const auto old = fmt->GetTextAlignment();
    fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    text(s, fmt, r, c, a);
    fmt->SetTextAlignment(old);
  };
  auto drawKeycap = [&](float x, float y, const std::wstring& k) -> float {
    const float kw = std::max(26.0f, Measure(k, keyFmt_) + 14.0f);
    const float kh = 24.0f * std::min(ts_, 1.15f);
    // 3D bottom lip shadow
    fillRound({x, y + 2.0f, x + kw, y + kh + 2.0f}, 5.0f, p.keyShadow, p.dark ? 0.9f : 0.75f);
    // Top key face
    fillRound({x, y, x + kw, y + kh}, 5.0f, p.keyBg);
    strokeRound({x, y, x + kw, y + kh}, 5.0f, p.keyBorder, 0.9f);
    text(k, keyFmt_, {x, y - 0.5f, x + kw, y + kh}, p.text);
    return kw;
  };

  // Clear window background (premultiplied transparent must have zero RGB on Mica)
  rt->Clear(p.bgA == 0.0f ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f) : Color(p.bg, p.bgA));

  // ---- Left Sidebar (Step Rail)
  brush->SetColor(Color(p.railBg, p.railA));
  rt->FillRectangle(D2D1::RectF(0, 0, railW_, h_), brush);
  brush->SetColor(Color(p.cardBorder, p.cardBorderA));
  rt->DrawLine(D2D1::Point2F(railW_ - 0.5f, 0), D2D1::Point2F(railW_ - 0.5f, h_), brush, 1.0f);

  // Brand header
  {
    const Rect logo = {18.0f, 18.0f, 54.0f, 54.0f};
    // Subtle gradient badge
    D2D1_GRADIENT_STOP stops[2] = {
        {0.0f, Color(p.accent, 1.0f)},
        {1.0f, Color(ShadeColor(p.accent, p.dark ? -20 : -15), 1.0f)},
    };
    ID2D1GradientStopCollection* sc = nullptr;
    ID2D1LinearGradientBrush* lg = nullptr;
    if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 2, &sc)) &&
        SUCCEEDED(rt->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(logo.left, logo.top), D2D1::Point2F(logo.right, logo.bottom)),
            sc, &lg))) {
      rt->FillRoundedRectangle(D2D1::RoundedRect(R(logo), 10.0f, 10.0f), lg);
      lg->Release();
    } else {
      fillRound(logo, 10.0f, p.accent);
    }
    if (sc) sc->Release();
    centered(L"注", heroTitleFmt_, {logo.left, logo.top - 2.0f, logo.right, logo.bottom}, p.onAccent);
    text(L"Zhuin 注音", brandFmt_, {64.0f, 18.0f, railW_ - 12.0f, 38.0f}, p.text);
    const std::wstring sub = version_.empty() ? L"互動上手導覽" : L"互動上手導覽 · " + version_;
    text(sub, smallFmt_, {64.0f, 38.0f, railW_ - 12.0f, 56.0f}, p.sub);
  }

  // Sliding active step pill
  {
    const float hlY = RailHighlightTop();
    fillRound({10.0f, hlY + 4.0f, railW_ - 10.0f, hlY + railItemH_ - 4.0f}, 8.0f, p.hover, p.selectAlpha);
    fillRound({12.0f, hlY + 14.0f, 15.0f, hlY + railItemH_ - 14.0f}, 1.5f, p.accent);
  }

  // Vertical timeline connector line
  const float nodeX = 34.0f;
  for (int i = 0; i + 1 < StepCount(); ++i) {
    const float y1 = railTop_ + railItemH_ * i + railItemH_ / 2.0f + 13.0f;
    const float y2 = railTop_ + railItemH_ * (i + 1) + railItemH_ / 2.0f - 13.0f;
    if (y2 > y1) {
      const bool doneSeg = completed_[i];
      brush->SetColor(Color(doneSeg ? p.success : p.sub, doneSeg ? 0.55f : 0.25f));
      rt->DrawLine(D2D1::Point2F(nodeX, y1), D2D1::Point2F(nodeX, y2), brush, 1.5f);
    }
  }

  // Step items
  for (int i = 0; i < StepCount(); ++i) {
    const float top = railTop_ + railItemH_ * i;
    const Rect row = {10.0f, top + 4.0f, railW_ - 10.0f, top + railItemH_ - 4.0f};
    if (hoverRail_ == i && i != step_) fillRound(row, 8.0f, p.hover, p.hoverAlpha);

    const float cy = top + railItemH_ / 2.0f;
    const bool active = i == step_;
    const bool done = completed_[i];
    if (active) {
      // Soft glow ring
      brush->SetColor(Color(p.accent, 0.20f));
      rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(nodeX, cy), 15.5f, 15.5f), brush);
    }
    if (done && !active) {
      brush->SetColor(Color(p.success));
      rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(nodeX, cy), 11.5f, 11.5f), brush);
      text(L"\xE73E", iconSmallFmt_, {nodeX - 11.0f, cy - 11.0f, nodeX + 11.0f, cy + 11.0f}, RGB(255, 255, 255));
    } else if (active) {
      brush->SetColor(Color(p.accent));
      rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(nodeX, cy), 11.5f, 11.5f), brush);
      if (done && i != StepCount() - 1)
        text(L"\xE73E", iconSmallFmt_, {nodeX - 11.0f, cy - 11.0f, nodeX + 11.0f, cy + 11.0f}, p.onAccent);
      else
        centered(std::to_wstring(i + 1), smallBoldFmt_, {nodeX - 11.0f, cy - 11.0f, nodeX + 11.0f, cy + 11.0f}, p.onAccent);
    } else {
      brush->SetColor(Color(p.control, p.controlA));
      rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(nodeX, cy), 11.5f, 11.5f), brush);
      brush->SetColor(Color(p.sub, 0.45f));
      rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(nodeX, cy), 11.5f, 11.5f), brush, 1.2f);
      centered(std::to_wstring(i + 1), smallFmt_, {nodeX - 11.0f, cy - 11.0f, nodeX + 11.0f, cy + 11.0f}, p.sub);
    }

    const Rect lbl = {nodeX + 20.0f, top + 8.0f, railW_ - 16.0f, top + railItemH_ / 2.0f + 4.0f};
    text(steps_[i].railTitle, active ? bodyBoldFmt_ : bodyFmt_, lbl, active ? p.text : (done ? p.text : p.sub));
    const std::wstring stateTxt = active ? L"目前步驟" : (done ? L"已完成" : L"待體驗");
    const Rect subLbl = {nodeX + 20.0f, top + railItemH_ / 2.0f + 2.0f, railW_ - 16.0f, top + railItemH_ - 6.0f};
    text(stateTxt, smallFmt_, subLbl, active ? p.accent : (done ? p.success : p.sub), active || done ? 0.95f : 0.7f);
  }

  // Progress bar at bottom of rail
  {
    const float barY = h_ - 76.0f;
    const std::wstring progLabel = L"進度 " + std::to_wstring(step_ + 1) + L" / " + std::to_wstring(StepCount());
    text(progLabel, smallFmt_, {18.0f, barY - 22.0f, railW_ - 18.0f, barY - 4.0f}, p.sub);
    const Rect track = {18.0f, barY, railW_ - 18.0f, barY + 6.0f};
    fillRound(track, 3.0f, p.sub, 0.22f);
    const float frac = static_cast<float>(step_ + 1) / static_cast<float>(std::max(1, StepCount()));
    fillRound({track.left, track.top, track.left + (track.right - track.left) * frac, track.bottom}, 3.0f, p.accent);
  }

  // Rail skip link
  {
    if (hoverControl_ == 4) fillRound(skipRailBtn_, 6.0f, p.hover, p.hoverAlpha * 1.4f);
    centered(L"略過導覽，直接使用", smallFmt_, skipRailBtn_, p.sub);
  }

  // ---- Right Content Area (clipped above footer)
  const float viewBottom = h_ - footerH_;
  rt->PushAxisAlignedClip(D2D1::RectF(railW_, 0, w_, viewBottom), D2D1_ANTIALIAS_MODE_ALIASED);

  const float stepAnim = EaseOut(Progress(stepStart_, kStepMs));
  D2D1::Matrix3x2F base;
  rt->GetTransform(&base);
  rt->SetTransform(D2D1::Matrix3x2F::Translation(0.0f, -scroll_ + (1.0f - stepAnim) * 14.0f) * base);

  ID2D1Layer* fade = nullptr;
  if (stepAnim < 1.0f && SUCCEEDED(rt->CreateLayer(&fade))) {
    rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                        D2D1::IdentityMatrix(), stepAnim),
                  fade);
  }

  const StepDef& st = steps_[step_];

  // 1. Hero Banner Card (gradient accent tint)
  {
    fillRound(heroRect_, kRadius + 2.0f, p.card, p.cardA);
    D2D1_GRADIENT_STOP stops[2] = {
        {0.0f, Color(p.accent, p.dark ? 0.20f : 0.12f)},
        {1.0f, Color(p.accent, p.dark ? 0.05f : 0.025f)},
    };
    ID2D1GradientStopCollection* sc = nullptr;
    ID2D1LinearGradientBrush* lg = nullptr;
    if (SUCCEEDED(rt->CreateGradientStopCollection(stops, 2, &sc)) &&
        SUCCEEDED(rt->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(heroRect_.left, heroRect_.top),
                                                D2D1::Point2F(heroRect_.right, heroRect_.bottom)),
            sc, &lg))) {
      rt->FillRoundedRectangle(D2D1::RoundedRect(R(heroRect_), kRadius + 2.0f, kRadius + 2.0f), lg);
      lg->Release();
    }
    if (sc) sc->Release();
    strokeRound(heroRect_, kRadius + 2.0f, p.accent, p.dark ? 0.30f : 0.22f);

    // Icon badge
    const float ib = 46.0f;
    const Rect iconBox = {heroRect_.left + 20.0f, heroRect_.top + 20.0f, heroRect_.left + 20.0f + ib, heroRect_.top + 20.0f + ib};
    fillRound(iconBox, 12.0f, p.accent, p.dark ? 0.28f : 0.16f);
    text(st.icon, iconBigFmt_, iconBox, p.accent);

    const float tx = iconBox.right + 16.0f;
    const float tr = heroRect_.right - 20.0f;
    text(L"步驟 " + std::to_wstring(step_ + 1) + L" / " + std::to_wstring(StepCount()), smallBoldFmt_,
         {tx, heroRect_.top + 14.0f, tr, heroRect_.top + 30.0f}, p.accent);
    text(st.heroTitle, heroTitleFmt_, {tx, heroRect_.top + 30.0f, tr, heroRect_.top + 60.0f * ts_}, p.text);
    text(st.heroDesc, wrapSmallFmt_, {tx, heroRect_.top + 56.0f * ts_, tr, heroRect_.bottom - 10.0f}, p.sub);
  }

  // 2. Interactive Playground Card
  if (st.hasPractice) {
    fillRound(practiceCard_, kRadius, p.card, p.cardA);
    strokeRound(practiceCard_, kRadius, p.cardBorder, p.cardBorderA);

    const float px = practiceCard_.left + 18.0f;
    const float pr = practiceCard_.right - 18.0f;
    float py = practiceCard_.top + 16.0f;

    // Header badge "實際體驗"
    const Rect tag = {px, py, px + 76.0f * ts_, py + 24.0f};
    fillRound(tag, 12.0f, p.accent, p.dark ? 0.24f : 0.13f);
    centered(L"實際體驗", smallBoldFmt_, tag, p.accent);

    // Status pill (IME active on step 0, or Experienced checkmark)
    const bool done = completed_[step_];
    if (step_ == 0) {
      const std::wstring statusStr = imeActive_ ? L"✓ 已切換到 Zhuin" : L"尚未切換至 Zhuin（請按 Win+空白）";
      const float stW = Measure(statusStr, smallBoldFmt_) + 22.0f;
      const Rect stPill = {tag.right + 10.0f, py, std::min(switchImeBtn_.left - 10.0f, tag.right + 10.0f + stW), py + 24.0f};
      fillRound(stPill, 12.0f, imeActive_ ? p.successBg : p.warnBg);
      centered(statusStr, smallBoldFmt_, stPill, imeActive_ ? p.success : p.warn);

      // One-click switch button
      const bool hot = hoverControl_ == 7;
      fillRound(switchImeBtn_, 6.0f, imeActive_ ? p.control : p.accent, imeActive_ ? p.controlA : 1.0f);
      if (hot) fillRound(switchImeBtn_, 6.0f, imeActive_ ? p.hover : p.onAccent, imeActive_ ? p.hoverAlpha * 1.6f : 0.14f);
      if (imeActive_) strokeRound(switchImeBtn_, 6.0f, p.controlBorder, p.controlBorderA);
      centered(imeActive_ ? L"已啟用 Zhuin" : L"立即切換到 Zhuin", smallBoldFmt_, switchImeBtn_,
               imeActive_ ? p.sub : p.onAccent);
    } else {
      const int met = (textGoal_[step_] ? 1 : 0) + (keyGoal_[step_] ? 1 : 0);
      const std::wstring statusStr =
          done ? L"✓ 已完成體驗" : L"完成 " + std::to_wstring(met) + L" / 2 項任務即可繼續";
      const float stW = Measure(statusStr, smallBoldFmt_) + 22.0f;
      const Rect stPill = {pr - stW, py, pr, py + 24.0f};
      fillRound(stPill, 12.0f, done ? p.successBg : p.control, done ? 1.0f : p.controlA);
      if (!done) strokeRound(stPill, 12.0f, p.controlBorder, p.controlBorderA);
      centered(statusStr, smallBoldFmt_, stPill, done ? p.success : p.sub);
    }

    py += 30.0f;
    const float promptH = MeasureWrapped(st.practicePrompt, wrapFmt_, pr - px);
    text(st.practicePrompt, wrapFmt_, {px, py, pr, py + promptH + 4.0f}, p.text);
    py += promptH + 10.0f;

    // Goal chips: what must be typed and pressed before "Next" unlocks
    if (!st.goalTexts.empty() || !st.goalCombos.empty()) {
      const float chipH = 26.0f * ts_;
      float cx = px;
      const struct {
        const std::wstring& label;
        bool met;
      } chips[] = {{st.goalTextLabel, textGoal_[step_]}, {st.goalKeyLabel, keyGoal_[step_]}};
      for (const auto& c : chips) {
        const float cw = GoalChipWidth(c.label);
        if (cx > px && cx + cw > pr) {
          cx = px;
          py += chipH + 6.0f;
        }
        const Rect chip = {cx, py, cx + cw, py + chipH};
        if (c.met) {
          fillRound(chip, chipH / 2.0f, p.successBg);
          centered(L"✓ " + c.label, smallBoldFmt_, chip, p.success);
        } else {
          fillRound(chip, chipH / 2.0f, p.control, p.controlA);
          strokeRound(chip, chipH / 2.0f, p.accent, 0.55f);
          centered(L"○ " + c.label, smallBoldFmt_, chip, p.text);
        }
        cx += cw + 8.0f;
      }
      py += chipH + 10.0f;
    }

    // Keycaps row
    if (!st.shortcuts.empty()) {
      float kx = px;
      const float rowH = 30.0f * ts_;
      for (const ShortcutTip& tip : st.shortcuts) {
        float wTip = 0;
        for (size_t i = 0; i < tip.keys.size(); ++i) {
          wTip += std::max(26.0f, Measure(tip.keys[i], keyFmt_) + 14.0f);
          if (i + 1 < tip.keys.size()) wTip += (tip.joiner == L" " ? 5.0f : 14.0f);
        }
        const float lblW = Measure(tip.label, smallFmt_);
        wTip += 8.0f + lblW + 18.0f;
        if (kx > px && kx + wTip > pr) {
          kx = px;
          py += rowH;
        }
        for (size_t i = 0; i < tip.keys.size(); ++i) {
          kx += drawKeycap(kx, py, tip.keys[i]);
          if (i + 1 < tip.keys.size()) {
            if (tip.joiner == L" ") {
              kx += 5.0f;
            } else {
              centered(tip.joiner, smallBoldFmt_, {kx, py, kx + 14.0f, py + 24.0f}, p.sub);
              kx += 14.0f;
            }
          }
        }
        kx += 8.0f;
        text(tip.label, smallFmt_, {kx, py, kx + lblW + 4.0f, py + 24.0f}, p.sub);
        kx += lblW + 18.0f;
      }
    }

    // Practice RichEdit frame (child window sits inside this rounded frame)
    if (mica_) {
      fillRound(practiceBox_, 8.0f, p.control, p.controlA);
    } else {
      COLORREF editBg = 0, editFg = 0;
      EditColors(&editBg, &editFg);
      fillRound(practiceBox_, 8.0f, editBg);
    }
    strokeRound(practiceBox_, 8.0f, practiceFocused_ ? p.accent : p.controlBorder,
                practiceFocused_ ? 0.85f : p.controlBorderA, practiceFocused_ ? 1.5f : 1.0f);
    if (practiceFocused_) {
      // Windows 11 Fluent focus bottom accent bar
      fillRound({practiceBox_.left + 6.0f, practiceBox_.bottom - 2.5f, practiceBox_.right - 6.0f, practiceBox_.bottom},
                1.25f, p.accent);
    }

    // Utility buttons & hint below practice box
    if (!st.practiceSample.empty()) {
      const bool hot = hoverControl_ == 5;
      fillRound(practiceBtn1_, 5.0f, p.accent, p.dark ? 0.22f : 0.12f);
      if (hot) fillRound(practiceBtn1_, 5.0f, p.accent, p.dark ? 0.34f : 0.20f);
      strokeRound(practiceBtn1_, 5.0f, p.accent, 0.35f);
      centered(st.practiceSampleLabel, smallBoldFmt_, practiceBtn1_, p.accent);
    }
    {
      const bool hot = hoverControl_ == 6;
      fillRound(practiceBtn2_, 5.0f, p.control, p.controlA);
      if (hot) fillRound(practiceBtn2_, 5.0f, p.hover, p.hoverAlpha * 1.5f);
      strokeRound(practiceBtn2_, 5.0f, p.controlBorder, p.controlBorderA);
      centered(L"清空重試", smallFmt_, practiceBtn2_, p.text);
    }
    const float hintRight = !st.practiceSample.empty() ? practiceBtn1_.left - 12.0f : practiceBtn2_.left - 12.0f;
    text(st.practiceHint, wrapSmallFmt_, {px, practiceBtn2_.top + 2.0f, hintRight, practiceCard_.bottom - 8.0f}, p.sub);
  }

  // 3. Live Candidate Window Preview Stage (step 5)
  if (st.hasPreview) {
    fillRound(previewCard_, kRadius, p.card, p.cardA);
    strokeRound(previewCard_, kRadius, p.cardBorder, p.cardBorderA);

    // Subtle decorative dot grid backdrop (axis-aligned rects are much cheaper than hundreds of ellipses)
    const COLORREF dotColor = p.dark ? RGB(255, 255, 255) : RGB(0, 0, 0);
    brush->SetColor(Color(dotColor, p.dark ? 0.06f : 0.055f));
    for (float gx = previewCard_.left + 18.0f; gx < previewCard_.right - 14.0f; gx += 24.0f) {
      for (float gy = previewCard_.top + 18.0f; gy < previewCard_.bottom - 14.0f; gy += 24.0f) {
        rt->FillRectangle(D2D1::RectF(gx, gy, gx + 1.5f, gy + 1.5f), brush);
      }
    }
    const Rect lblPill = {previewCard_.left + 14.0f, previewCard_.top + 12.0f, previewCard_.left + 92.0f, previewCard_.top + 34.0f};
    fillRound(lblPill, 11.0f, p.accent, p.dark ? 0.24f : 0.13f);
    centered(L"即時預覽", smallBoldFmt_, lblPill, p.accent);

    const float pw = previewW_, ph = previewH_;
    const float avail = std::max(120.0f, (previewCard_.right - previewCard_.left) - 36.0f);
    const float scale = pw > avail && pw > 0 ? avail / pw : 1.0f;
    const float sx = std::round(previewCard_.left + ((previewCard_.right - previewCard_.left) - pw * scale) / 2.0f);
    const float sy = std::round(previewCard_.top + 38.0f + ((previewCard_.bottom - previewCard_.top - 48.0f) - ph * scale) / 2.0f);
    D2D1_MATRIX_3X2_F cur;
    rt->GetTransform(&cur);
    rt->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) * D2D1::Matrix3x2F::Translation(sx, sy) * cur);
    sample_->DrawSample(rt, SampleList(s_), 0, 0, nullptr, nullptr);
    rt->SetTransform(cur);
  }

  // 4. Items (settings & guide cards)
  for (size_t i = 0; i < st.items.size(); ++i) {
    const Item& it = st.items[i];
    if (it.kind == ItemKind::Header) {
      text(it.title, headerFmt_, it.card, p.text);
      continue;
    }
    if (it.kind == ItemKind::GuideCard) {
      fillRound(it.card, kRadius, p.card, p.cardA);
      strokeRound(it.card, kRadius, p.cardBorder, p.cardBorderA);
      const float icSz = 40.0f;
      const Rect icBox = {it.card.left + 16.0f, (it.card.top + it.card.bottom - icSz) / 2.0f,
                          it.card.left + 16.0f + icSz, (it.card.top + it.card.bottom + icSz) / 2.0f};
      fillRound(icBox, 10.0f, p.accent, p.dark ? 0.22f : 0.12f);
      text(it.icon ? it.icon : L"\xE713", iconFmt_, icBox, p.accent);

      float textRight = it.card.right - 18.0f;
      if (!it.keycaps.empty()) {
        float kx = it.card.right - 18.0f;
        for (auto rit = it.keycaps.rbegin(); rit != it.keycaps.rend(); ++rit) {
          const float kw = std::max(32.0f, Measure(*rit, keyFmt_) + 16.0f);
          kx -= kw;
          drawKeycap(kx, (it.card.top + it.card.bottom - 24.0f) / 2.0f, *rit);
          kx -= 6.0f;
        }
        textRight = kx - 8.0f;
      }
      const float tx = icBox.right + 14.0f;
      text(it.title, bodyBoldFmt_, {tx, it.card.top + 12.0f, textRight, it.card.top + 34.0f * ts_}, p.text);
      text(it.desc, wrapSmallFmt_, {tx, it.card.top + 36.0f * ts_, textRight, it.card.bottom - 10.0f}, p.sub);
      continue;
    }

    const bool hot = hoverItem_ == static_cast<int>(i);
    fillRound(it.card, kCardRadius, p.card, p.cardA);
    if (hot && (it.kind == ItemKind::Toggle || it.kind == ItemKind::Choice))
      fillRound(it.card, kCardRadius, p.hover, p.hoverAlpha);
    strokeRound(it.card, kCardRadius, p.cardBorder, p.cardBorderA);

    const float tx = it.card.left + 18.0f;
    const float tr = ItemTextRight(it);
    if (it.desc.empty()) {
      text(it.title, bodyFmt_, {tx, it.card.top, tr, it.card.bottom}, p.text);
    } else {
      text(it.title, bodyFmt_, {tx, it.card.top + 10.0f, tr, it.card.top + 32.0f * ts_}, p.text);
      text(it.desc, wrapSmallFmt_, {tx, it.card.top + 34.0f * ts_, tr, it.card.bottom - 8.0f}, p.sub);
    }

    const Rect& k = it.control;
    switch (it.kind) {
      case ItemKind::Toggle: {
        const bool on = s_.*(it.flag);
        const float lw = Measure(on ? L"開啟" : L"關閉", smallFmt_);
        text(on ? L"開啟" : L"關閉", smallFmt_, {k.left - 10.0f - lw - 4.0f, k.top - 6.0f, k.left - 10.0f, k.bottom + 6.0f},
             on ? p.text : p.sub);
        const float cy = (k.top + k.bottom) / 2.0f;
        const float move = static_cast<int>(i) == toggleItem_ ? EaseOut(Progress(toggleStart_, kToggleMs)) : 1.0f;
        if (move < 1.0f) {
          const float t = on ? move : 1.0f - move;
          fillRound(k, kToggleH / 2.0f, p.accent, t);
          strokeRound(k, kToggleH / 2.0f, p.sub, 1.0f - t);
          brush->SetColor(Color(Mix(p.sub, p.onAccent, t)));
          const float kx = (k.left + 10.0f) + ((k.right - 10.0f) - (k.left + 10.0f)) * t;
          rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, cy), 5.0f + t, 5.0f + t), brush);
        } else if (on) {
          fillRound(k, kToggleH / 2.0f, p.accent);
          brush->SetColor(Color(p.onAccent));
          rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(k.right - 10.0f, cy), hot ? 6.8f : 6.0f, hot ? 6.8f : 6.0f), brush);
        } else {
          if (hot) fillRound(k, kToggleH / 2.0f, p.hover, p.hoverAlpha);
          strokeRound(k, kToggleH / 2.0f, p.sub);
          brush->SetColor(Color(p.sub));
          rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(k.left + 10.0f, cy), hot ? 5.8f : 5.0f, hot ? 5.8f : 5.0f), brush);
        }
        break;
      }
      case ItemKind::Choice: {
        fillRound(k, 5.0f, p.control, p.controlA);
        if (hot) fillRound(k, 5.0f, p.hover, p.hoverAlpha);
        strokeRound(k, 5.0f, p.controlBorder, p.controlBorderA);
        const int sel = it.get ? it.get(s_) : 0;
        const std::wstring val = sel >= 0 && sel < static_cast<int>(it.options.size()) ? it.options[sel] : L"";
        text(val, bodyFmt_, {k.left + 12.0f, k.top, k.right - 30.0f, k.bottom}, p.text);
        text(L"\xE70D", iconSmallFmt_, {k.right - 28.0f, k.top, k.right - 6.0f, k.bottom}, p.sub);
        break;
      }
      case ItemKind::Slider: {
        const int v = it.get ? it.get(s_) : it.min;
        const float t = it.max > it.min ? std::clamp(static_cast<float>(v - it.min) / (it.max - it.min), 0.0f, 1.0f) : 0.0f;
        const float cy = (k.top + k.bottom) / 2.0f, x = k.left + (k.right - k.left) * t;
        const std::wstring label = std::to_wstring(v) + it.unit;
        smallBoldFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        text(label, smallBoldFmt_, {k.left - 80.0f, k.top - 6.0f, k.left - 14.0f, k.bottom + 6.0f}, p.text);
        smallBoldFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        fillRound({k.left, cy - 2.0f, k.right, cy + 2.0f}, 2.0f, p.sub, 0.32f);
        fillRound({k.left, cy - 2.0f, x, cy + 2.0f}, 2.0f, p.accent);
        const bool dragging = dragItem_ == static_cast<int>(i);
        brush->SetColor(Color(p.control));
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, cy), 9.5f, 9.5f), brush);
        brush->SetColor(Color(p.controlBorder, std::max(p.controlBorderA, 0.6f)));
        rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(x, cy), 9.5f, 9.5f), brush, 1.0f);
        brush->SetColor(Color(p.accent));
        const float r2 = dragging ? 4.8f : hot ? 6.5f : 5.6f;
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, cy), r2, r2), brush);
        break;
      }
      case ItemKind::Swatches: {
        const int sel = it.get ? it.get(s_) : -1;
        const float d = k.bottom - k.top, gap = 8.0f;
        for (size_t j = 0; j < it.swatches.size(); ++j) {
          const int code = it.swatches[j];
          const float cx = k.left + (d + gap) * static_cast<float>(j) + d / 2.0f, cy = (k.top + k.bottom) / 2.0f;
          const COLORREF sc = SwatchColor(it, code);
          const bool chosen = static_cast<int>(j) == sel, over = hot && hoverSwatch_ == static_cast<int>(j);
          const float r0 = d / 2.0f - (chosen ? 2.8f : over ? 0.4f : 1.4f);
          brush->SetColor(Color(sc));
          rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r0, r0), brush);
          brush->SetColor(Color(p.text, 0.16f));
          rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r0, r0), brush, 1.0f);
          const float l = 0.299f * GetRValue(sc) + 0.587f * GetGValue(sc) + 0.114f * GetBValue(sc);
          const COLORREF mark = l > 150 ? RGB(0, 0, 0) : RGB(255, 255, 255);
          if (code == kSwatchCustom) {
            brush->SetColor(Color(mark, 0.9f));
            rt->DrawLine(D2D1::Point2F(cx - 4, cy), D2D1::Point2F(cx + 4, cy), brush, 1.6f);
            rt->DrawLine(D2D1::Point2F(cx, cy - 4), D2D1::Point2F(cx, cy + 4), brush, 1.6f);
          } else if (code == kSwatchWindows) {
            brush->SetColor(Color(mark, 0.85f));
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 2.4f, 2.4f), brush);
          }
          if (chosen) {
            brush->SetColor(Color(p.text));
            rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), d / 2.0f + 0.5f, d / 2.0f + 0.5f), brush, 2.0f);
          }
        }
        if (sel >= 0 && sel < static_cast<int>(it.swatches.size())) {
          smallFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
          text(SwatchName(it.swatches[sel]), smallFmt_, {k.left - 120.0f, k.top - 4.0f, k.left - 10.0f, k.bottom + 4.0f}, p.sub);
          smallFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        }
        break;
      }
      case ItemKind::Button: {
        const bool isDefaultBtn = it.action == Action::MakeDefault && defaultDone_;
        const bool primary = it.primary && !isDefaultBtn;
        fillRound(k, 6.0f, primary ? p.accent : p.control, primary ? 1.0f : p.controlA);
        if (hot) fillRound(k, 6.0f, primary ? p.onAccent : p.hover, primary ? 0.14f : p.hoverAlpha * 1.5f);
        if (!primary) strokeRound(k, 6.0f, isDefaultBtn ? p.success : p.controlBorder, isDefaultBtn ? 0.6f : p.controlBorderA);
        centered(isDefaultBtn ? L"✓ 已設為預設" : it.button, primary ? bodyBoldFmt_ : bodyFmt_, k,
                 primary ? p.onAccent : (isDefaultBtn ? p.success : p.text));
        break;
      }
      default:
        break;
    }
  }

  rt->SetTransform(base);
  if (fade) {
    rt->PopLayer();
    fade->Release();
  }
  rt->PopAxisAlignedClip();

  // Scrollbar on right content area
  const float total = ContentHeight();
  if (total > viewBottom + 1.0f) {
    const float track = viewBottom - 20.0f;
    const float thumb = std::max(32.0f, track * viewBottom / total);
    const float ty = 10.0f + (track - thumb) * (scroll_ / (total - viewBottom));
    fillRound({w_ - 8.0f, ty, w_ - 4.0f, ty + thumb}, 2.0f, p.sub, 0.45f);
  }

  // ---- Bottom Action Footer
  brush->SetColor(Color(p.cardBorder, p.cardBorderA));
  rt->DrawLine(D2D1::Point2F(railW_, viewBottom + 0.5f), D2D1::Point2F(w_, viewBottom + 0.5f), brush, 1.0f);

  if (step_ > 0) {
    const bool hot = hoverControl_ == 1;
    fillRound(prevBtn_, 6.0f, p.control, p.controlA);
    if (hot) fillRound(prevBtn_, 6.0f, p.hover, p.hoverAlpha * 1.5f);
    strokeRound(prevBtn_, 6.0f, p.controlBorder, p.controlBorderA);
    centered(L"← 上一步", bodyFmt_, prevBtn_, p.text);
  }

  const bool isLast = step_ == StepCount() - 1;
  {
    const bool hot = hoverControl_ == 2;
    if (isLast) {
      fillRound(skipFooterBtn_, 6.0f, p.control, p.controlA);
      if (hot) fillRound(skipFooterBtn_, 6.0f, p.hover, p.hoverAlpha * 1.5f);
      strokeRound(skipFooterBtn_, 6.0f, p.controlBorder, p.controlBorderA);
      centered(L"開啟完整設定", bodyFmt_, skipFooterBtn_, p.text);
    } else {
      if (hot) fillRound(skipFooterBtn_, 6.0f, p.hover, p.hoverAlpha * 1.5f);
      centered(L"略過導覽", bodyFmt_, skipFooterBtn_, p.sub);
    }
  }
  {
    const bool can = CanAdvance();
    const bool hot = hoverControl_ == 3 && can;
    if (can) {
      fillRound(nextBtn_, 6.0f, p.accent);
      if (hot) fillRound(nextBtn_, 6.0f, p.onAccent, 0.14f);
      centered(isLast ? L"完成並開始使用" : L"下一步 →", bodyBoldFmt_, nextBtn_, p.onAccent);
    } else {
      // Locked until the step's tasks are done (Skip stays available)
      fillRound(nextBtn_, 6.0f, p.control, p.controlA);
      strokeRound(nextBtn_, 6.0f, p.controlBorder, p.controlBorderA);
      centered(isLast ? L"完成並開始使用" : L"下一步 →", bodyBoldFmt_, nextBtn_, p.sub, 0.6f);
    }
  }

  brush->Release();
}

bool TourUI::SliderAt(int index, float x) {
  auto& items = steps_[step_].items;
  if (index < 0 || index >= static_cast<int>(items.size()) || items[index].kind != ItemKind::Slider) return false;
  Item& it = items[index];
  const Rect& k = it.control;
  const float t = k.right > k.left ? std::clamp((x - k.left) / (k.right - k.left), 0.0f, 1.0f) : 0.0f;
  const int step = std::max(1, it.step);
  const int v = std::clamp(it.min + static_cast<int>(std::lround(t * (it.max - it.min) / step)) * step, it.min, it.max);
  if (!it.get || !it.set || it.get(s_) == v) return false;
  it.set(s_, v);
  const float before = it.control.top;
  Layout();
  scroll_ += steps_[step_].items[index].control.top - before;
  ClampScroll();
  return true;
}

bool TourUI::MouseDown(float x, float y) {
  MouseMove(x, y);
  if (hoverItem_ < 0 || steps_[step_].items[hoverItem_].kind != ItemKind::Slider) return false;
  dragItem_ = hoverItem_;
  SliderAt(dragItem_, x);
  return true;
}

bool TourUI::MouseMove(float x, float y) {
  if (dragItem_ >= 0) {
    return SliderAt(dragItem_, x);
  }
  int rail = -1, item = -1, swatch = -1, ctrl = 0;
  const float viewBottom = h_ - footerH_;

  if (x < railW_) {
    if (skipRailBtn_.Contains(x, y)) {
      ctrl = 4;
    } else if (y >= railTop_) {
      const int i = static_cast<int>((y - railTop_) / railItemH_);
      if (i >= 0 && i < StepCount()) rail = i;
    }
  } else if (y >= viewBottom) {
    if (step_ > 0 && prevBtn_.Contains(x, y)) ctrl = 1;
    else if (skipFooterBtn_.Contains(x, y)) ctrl = 2;
    else if (nextBtn_.Contains(x, y)) ctrl = 3;
  } else {
    const float cy = y + scroll_;
    const StepDef& st = steps_[step_];
    if (st.hasPractice) {
      if (!st.practiceSample.empty() && practiceBtn1_.Contains(x, cy)) ctrl = 5;
      else if (practiceBtn2_.Contains(x, cy)) ctrl = 6;
      else if (step_ == 0 && switchImeBtn_.Contains(x, cy)) ctrl = 7;
    }
    if (ctrl == 0) {
      for (size_t i = 0; i < st.items.size(); ++i) {
        const Item& it = st.items[i];
        if (it.kind == ItemKind::Header || it.kind == ItemKind::GuideCard) continue;
        if (it.kind == ItemKind::Slider) {
          const Rect& k = it.control;
          if (x >= k.left - 12 && x < k.right + 12 && cy >= k.top - 8 && cy < k.bottom + 8) item = static_cast<int>(i);
          continue;
        }
        if (it.kind == ItemKind::Swatches) {
          const int sw = SwatchAt(it, x, cy);
          if (sw >= 0) {
            item = static_cast<int>(i);
            swatch = sw;
          }
          continue;
        }
        if (it.kind == ItemKind::Button) {
          if (it.control.Contains(x, cy)) item = static_cast<int>(i);
        } else if (it.card.Contains(x, cy)) {
          item = static_cast<int>(i);
        }
      }
    }
  }

  if (rail == hoverRail_ && item == hoverItem_ && swatch == hoverSwatch_ && ctrl == hoverControl_) return false;
  hoverRail_ = rail;
  hoverItem_ = item;
  hoverSwatch_ = swatch;
  hoverControl_ = ctrl;
  return true;
}

bool TourUI::MouseLeave() {
  if (hoverRail_ < 0 && hoverItem_ < 0 && hoverControl_ == 0) return false;
  hoverRail_ = hoverItem_ = hoverSwatch_ = -1;
  hoverControl_ = 0;
  return true;
}

bool TourUI::Wheel(int delta) {
  const float old = scroll_;
  scroll_ -= delta / 120.0f * 56.0f * ts_;
  ClampScroll();
  return scroll_ != old;
}

TourUI::Action TourUI::PickSwatch(int index, int swatch) {
  auto& items = steps_[step_].items;
  if (index < 0 || index >= static_cast<int>(items.size())) return Action::None;
  Item& it = items[index];
  if (swatch < 0 || swatch >= static_cast<int>(it.swatches.size()) || !it.set) return Action::None;
  const bool again = it.get && it.get(s_) == swatch;
  it.set(s_, swatch);
  Layout();
  MarkCompleted(step_);
  if (it.swatches[swatch] == kSwatchCustom) {
    pickItem_ = index;
    return Action::PickColor;
  }
  return again ? Action::None : Action::Changed;
}

TourUI::Action TourUI::ActivateItem(int index) {
  auto& items = steps_[step_].items;
  if (index < 0 || index >= static_cast<int>(items.size())) return Action::None;
  Item& it = items[index];
  switch (it.kind) {
    case ItemKind::Toggle:
      s_.*(it.flag) = !(s_.*(it.flag));
      if (AnimationsOn()) {
        toggleItem_ = index;
        toggleStart_ = NowMs();
      }
      if (step_ == 4) MarkCompleted(4);
      if (step_ == 5) MarkCompleted(5);
      Layout();
      return Action::Changed;
    case ItemKind::Choice:
      choiceItem_ = index;
      return Action::Choose;
    case ItemKind::Button:
      return it.action;
    default:
      return Action::None;
  }
}

TourUI::Action TourUI::Click(float x, float y) {
  if (dragItem_ >= 0) {
    dragItem_ = -1;
    MouseMove(x, y);
    MarkCompleted(step_);
    return Action::Changed;
  }
  MouseMove(x, y);

  if (hoverControl_ == 4) return Action::Skip;
  if (hoverControl_ == 1 && step_ > 0) {
    SetStep(step_ - 1);
    return Action::None;
  }
  if (hoverControl_ == 2) return step_ == StepCount() - 1 ? Action::OpenSettings : Action::Skip;
  if (hoverControl_ == 3) {
    if (!CanAdvance()) return Action::FocusPractice;  // locked: send the user back to the task
    if (step_ == StepCount() - 1) return Action::Finish;
    SetStep(step_ + 1);
    return Action::None;
  }
  if (hoverControl_ == 5) {
    textViaFill_ = true;
    return Action::ResetPractice;
  }
  if (hoverControl_ == 6) return Action::ClearPractice;
  if (hoverControl_ == 7) return Action::SwitchToZhuin;

  if (hoverRail_ >= 0) {
    if (hoverRail_ != step_ && hoverRail_ <= MaxReachableStep()) SetStep(hoverRail_);
    return Action::None;
  }

  if (HasPractice() && x >= railW_ && y < h_ - footerH_) {
    const float cy = y + scroll_;
    if (practiceBox_.Contains(x, cy)) return Action::FocusPractice;
  }

  if (hoverItem_ >= 0) {
    if (steps_[step_].items[hoverItem_].kind == ItemKind::Swatches) return PickSwatch(hoverItem_, hoverSwatch_);
    return ActivateItem(hoverItem_);
  }
  return Action::None;
}

TourUI::Action TourUI::Key(WPARAM vk, bool /*shift*/) {
  if (vk == VK_PRIOR || vk == VK_NEXT) {
    Wheel(vk == VK_PRIOR ? 360 : -360);
    return Action::None;
  }
  if (vk == VK_LEFT && (GetKeyState(VK_MENU) < 0) && step_ > 0) {
    SetStep(step_ - 1);
    return Action::None;
  }
  if (vk == VK_RIGHT && (GetKeyState(VK_MENU) < 0) && step_ + 1 < StepCount() && CanAdvance()) {
    SetStep(step_ + 1);
    return Action::None;
  }
  return Action::None;
}

std::vector<std::wstring> TourUI::ChoiceOptions() const {
  const auto& items = steps_[step_].items;
  return choiceItem_ >= 0 && choiceItem_ < static_cast<int>(items.size()) ? items[choiceItem_].options
                                                                          : std::vector<std::wstring>();
}

int TourUI::ChoiceSelected() const {
  const auto& items = steps_[step_].items;
  return choiceItem_ >= 0 && choiceItem_ < static_cast<int>(items.size()) && items[choiceItem_].get
             ? items[choiceItem_].get(s_)
             : -1;
}

TourUI::Rect TourUI::ChoiceRect() const {
  if (choiceItem_ < 0 || choiceItem_ >= static_cast<int>(steps_[step_].items.size())) return {};
  Rect r = steps_[step_].items[choiceItem_].control;
  r.top -= scroll_;
  r.bottom -= scroll_;
  return r;
}

void TourUI::SetChoice(int index) {
  auto& items = steps_[step_].items;
  if (choiceItem_ < 0 || choiceItem_ >= static_cast<int>(items.size())) return;
  if (index < 0 || index >= static_cast<int>(items[choiceItem_].options.size())) return;
  items[choiceItem_].set(s_, index);
  MarkCompleted(step_);
  Layout();
  ClampScroll();
}

COLORREF TourUI::PickColorCurrent() const {
  const auto& items = steps_[step_].items;
  if (pickItem_ < 0 || pickItem_ >= static_cast<int>(items.size()) || !items[pickItem_].customGet)
    return RGB(0, 103, 192);
  return items[pickItem_].customGet(s_);
}

void TourUI::SetPickedColor(COLORREF c) {
  auto& items = steps_[step_].items;
  if (pickItem_ < 0 || pickItem_ >= static_cast<int>(items.size()) || !items[pickItem_].customSet) return;
  items[pickItem_].customSet(s_, c & 0xFFFFFF);
  MarkCompleted(step_);
  Layout();
}
