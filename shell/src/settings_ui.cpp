#include "settings_ui.h"

#include <d2d1.h>
#include <dwrite.h>

#include <algorithm>
#include <cmath>

#include "candidate_window.h"
#include "help.h"

namespace {
const wchar_t kFont[] = L"Microsoft JhengHei UI";

// Text sizes at 100% (DIPs); multiplied by Windows' text size.
constexpr float kTitleSize = 30, kAppSize = 15, kBodySize = 15, kSmallSize = 13, kHeaderSize = 16, kIconSize = 17;

// Geometry, in DIPs (the rest follows the text size, see Layout).
constexpr float kMarginL = 28;  // navigation -> cards
constexpr float kMarginR = 36;
constexpr float kCardGap = 10;   // between groups of cards (cards inside a group touch)
constexpr float kRadius = 8;     // cards and groups
constexpr float kToggleW = 40, kToggleH = 20;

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

// Settings > Accessibility > Text size (100% - 225%).
float WindowsTextScale() {
  const DWORD v = UserDword(L"Software\\Microsoft\\Accessibility", L"TextScaleFactor", 100);
  return std::clamp(static_cast<float>(v), 100.0f, 225.0f) / 100.0f;
}

D2D1_RECT_F R(const SettingsUI::Rect& r) { return D2D1::RectF(r.left, r.top, r.right, r.bottom); }

// Animations: milliseconds from a high-resolution clock; progress 0..1 (1 = done or not running).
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
  if (start <= 0) return 1;
  return static_cast<float>(std::clamp((NowMs() - start) / ms, 0.0, 1.0));
}
float EaseOut(float t) { return 1 - (1 - t) * (1 - t) * (1 - t); }
constexpr double kPageMs = 230, kNavMs = 200, kToggleMs = 160;

// The sample shown in the candidate window preview.
CandidateList SampleList(const ZhuinSettings& s) {
  CandidateList l;
  if (s.emojiUnnumbered)
    l.rows = {{L"1", L"這個"}, {L"2", L"這各"}, {L"3", L"個"}, {L"4", L"各"}, {L" ", L"😀"}, {L" ", L"👍"}, {L"5", L"iPhone"}};
  else
    l.rows = {{L"1", L"這個"}, {L"2", L"這各"}, {L"3", L"個"}, {L"4", L"各"}, {L"5", L"😀"}, {L"6", L"👍"}, {L"7", L"iPhone"}};
  l.infos = {1 | 0x100, 1, 2 | 0x200, 2, 3, 3, 4};
  l.selected = 0;
  l.page = 0;
  l.pages = 3;
  l.reading = L"ㄓㄜˋ ㄍㄜˋ";
  return l;
}
}  // namespace

// Colours with their alpha: on Mica the background is transparent and cards are translucent
// (the Windows 11 card / control fill tokens); otherwise everything is opaque.
struct SettingsUI::Palette {
  COLORREF bg, card, cardBorder, text, sub, accent, onAccent, control, controlBorder, danger, hover;
  float bgA, cardA, cardBorderA, controlA, controlBorderA;
  float hoverAlpha, selectAlpha;
  bool highContrast;
};

SettingsUI::SettingsUI() : sample_(std::make_unique<CandidateWindow>()) { s_ = LoadSettings(); }

SettingsUI::~SettingsUI() {
  ReleaseFormats();
  Release(dwrite_);
}

void SettingsUI::ReleaseFormats() {
  Release(titleFmt_);
  Release(appFmt_);
  Release(bodyFmt_);
  Release(smallFmt_);
  Release(headerFmt_);
  Release(iconFmt_);
  Release(iconSmallFmt_);
  Release(wrapFmt_);
}

bool SettingsUI::Init() {
  using DWCreate = HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
  auto create = reinterpret_cast<DWCreate>(reinterpret_cast<void*>(GetProcAddress(SystemLib(L"dwrite.dll"), "DWriteCreateFactory")));
  if (!create || FAILED(create(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dwrite_))))
    return false;
  // Icons: Segoe Fluent Icons (Windows 11), else Segoe MDL2 Assets (Windows 10); same code points.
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
  BuildPages();
  Layout();
  return true;
}

bool SettingsUI::CreateFormats() {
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
  return make(kFont, kTitleSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, L, &titleFmt_) &&
         make(kFont, kAppSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, L, &appFmt_) &&
         make(kFont, kBodySize, DWRITE_FONT_WEIGHT_NORMAL, L, &bodyFmt_) &&
         make(kFont, kSmallSize, DWRITE_FONT_WEIGHT_NORMAL, L, &smallFmt_) &&
         make(kFont, kHeaderSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, L, &headerFmt_) &&
         make(iconFont_.c_str(), kIconSize, DWRITE_FONT_WEIGHT_NORMAL, C, &iconFmt_) &&
         make(iconFont_.c_str(), 12, DWRITE_FONT_WEIGHT_NORMAL, C, &iconSmallFmt_) &&
         make(kFont, kSmallSize + 1, DWRITE_FONT_WEIGHT_NORMAL, L, &wrapFmt_) &&
         SUCCEEDED(wrapFmt_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP)) &&
         SUCCEEDED(wrapFmt_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR)) &&
         SUCCEEDED(wrapFmt_->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, (kSmallSize + 1) * ts_ * 1.6f,
                                            (kSmallSize + 1) * ts_ * 1.25f));
}

float SettingsUI::MeasureWrapped(const std::wstring& s, IDWriteTextFormat* fmt, float width) const {
  IDWriteTextLayout* layout = nullptr;
  float h = 0;
  if (dwrite_ && SUCCEEDED(dwrite_->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), fmt, std::max(width, 50.0f), 10000,
                                                     &layout))) {
    DWRITE_TEXT_METRICS m = {};
    if (SUCCEEDED(layout->GetMetrics(&m))) h = m.height;
    layout->Release();
  }
  return std::ceil(h);
}

int SettingsUI::PageNamed(const wchar_t* name) const {
  for (int i = 0; i < PageCount(); ++i)
    if (pages_[i].name == name) return i;
  return 0;
}

int SettingsUI::HelpPage() const {
  for (int i = 0; i < PageCount(); ++i)
    if (pages_[i].name == L"說明") return i;
  return 0;
}

void SettingsUI::SetSearch(const std::wstring& query) {
  if (query == search_) return;
  search_ = query;
  RebuildHelpPage();
  scroll_ = 0;
  hoverItem_ = -1;
  Layout();
}

bool SettingsUI::SearchRect(Rect* box) const {
  for (const Item& it : pages_[page_].items) {
    if (it.kind != Kind::Search) continue;
    *box = it.edit1;
    box->top -= scroll_, box->bottom -= scroll_;
    return true;
  }
  return false;
}

bool SettingsUI::RefreshTextScale() {
  const float t = WindowsTextScale();
  if (t == ts_ || !dwrite_) return false;
  ts_ = t;
  CreateFormats();
  Layout();
  ClampScroll();
  return true;
}

void SettingsUI::SetTextScale(float t) {
  ts_ = t;
  CreateFormats();
  Layout();
  ClampScroll();
}

void SettingsUI::SetAboutInfo(std::wstring version, std::wstring model, std::wstring userDir) {
  version_ = std::move(version);
  model_ = std::move(model);
  userDir_ = std::move(userDir);
  BuildPages();
  Layout();
}

void SettingsUI::SetUpdate(const UpdatePrefs& prefs, const UpdateView& view) {
  upd_ = prefs;
  updView_ = view;
  choiceItem_ = -1;  // the slider comes and goes with the choices above it
  BuildPages();
  Layout();
  ClampScroll();
}

bool SettingsUI::UpdateAvailable(Version4* v) const {
  return ParseVersion(updView_.user.latest, v) && updView_.installed < *v;
}

void SettingsUI::SetWords(std::vector<UserWord> words) {
  words_ = std::move(words);
  BuildPages();
  Layout();
  ClampScroll();
}

void SettingsUI::SetLearningStats(size_t picks, size_t sentences) {
  learnedPicks_ = picks;
  learnedSentences_ = sentences;
  BuildPages();
  Layout();
}

void SettingsUI::SetWordsAndStats(std::vector<UserWord> words, size_t picks, size_t sentences) {
  words_ = std::move(words);
  learnedPicks_ = picks;
  learnedSentences_ = sentences;
  BuildPages();
  Layout();
  ClampScroll();
}

void SettingsUI::RefreshSettingsLayout() {
  sysThemeValid_ = false;
  Layout();
  ClampScroll();
}

void SettingsUI::EnsureSystemTheme() const {
  if (sysThemeValid_) return;
  sysHighContrast_ = HighContrast();
  sysDark_ = UserDword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", 1) == 0;
  sysAccent_ = UserDword(L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", 0xFFC06700) & 0x00FFFFFF;
  sysThemeValid_ = true;
}


void SettingsUI::SetSize(float wDip, float hDip) {
  w_ = wDip;
  h_ = hDip;
  Layout();
  ClampScroll();
}

int SettingsUI::PageCount() const { return static_cast<int>(pages_.size()); }

void SettingsUI::SetPage(int page) {
  if (page < 0 || page >= PageCount()) return;
  if (page != page_ && AnimationsOn()) {  // the new page slides in, the highlight glides to it
    navFrom_ = NavHighlightTop();
    navStart_ = pageStart_ = NowMs();
  }
  page_ = page;
  scroll_ = 0;
  hoverItem_ = -1;
  choiceItem_ = -1;
  Layout();
}

int SettingsUI::EffectivePalette() const {
  if (s_.uiPalette == 0) return s_.palette;  // as the candidate window
  return s_.uiPalette - 1;                   // 1 Windows -> 0, 2 paper -> 1, ...
}

COLORREF SettingsUI::EffectiveAccent() const {
  if (s_.uiAccent == 0)  // as the candidate window
    return s_.accent == 7 ? s_.accentCustom : kAccentChoices[std::clamp(s_.accent, 0, 6)];
  if (s_.uiAccent == 1) return CLR_INVALID;
  if (s_.uiAccent == 8) return s_.uiAccentCustom;
  return kAccentChoices[std::clamp(s_.uiAccent - 1, 0, 6)];
}

int SettingsUI::EffectiveShade() const { return s_.uiAccent == 0 ? s_.accentShade : s_.uiAccentShade; }

COLORREF SettingsUI::SwatchColor(const Item& it, int code) const {
  EnsureSystemTheme();
  const COLORREF system = sysAccent_;
  if (code == kSwatchWindows) return system;
  if (code == kSwatchCustom) return it.customGet ? it.customGet(s_) : system;
  if (code == kSwatchSame) {  // the candidate window's accent, shade included
    COLORREF c = s_.accent == 7 ? s_.accentCustom : kAccentChoices[std::clamp(s_.accent, 0, 6)];
    CandidateWindow::PresetColors pr;
    if (c == CLR_INVALID) c = CandidateWindow::Preset(s_.palette, &pr) ? pr.accent : system;
    return ShadeColor(c, s_.accentShade);
  }
  return kAccentChoices[std::clamp(code, 0, 6)];
}

std::wstring SettingsUI::SwatchName(int code) const {
  static const wchar_t* const names[] = {L"", L"藍", L"青", L"綠", L"橙", L"紅", L"紫"};
  if (code == kSwatchWindows) return L"跟隨 Windows";
  if (code == kSwatchSame) return L"和候選字視窗相同";
  if (code == kSwatchCustom) return L"自訂";
  return code >= 1 && code <= 6 ? names[code] : L"";
}

int SettingsUI::SwatchAt(const Item& it, float x, float y) const {
  const Rect& k = it.control;
  if (y < k.top - 4 || y >= k.bottom + 4) return -1;
  const float d = k.bottom - k.top, gap = 8;
  for (size_t j = 0; j < it.swatches.size(); ++j) {
    const float left = k.left + (d + gap) * static_cast<float>(j);
    if (x >= left - gap / 2 && x < left + d + gap / 2) return static_cast<int>(j);
  }
  return -1;
}

SettingsUI::Action SettingsUI::PickSwatch(int index, int swatch) {
  auto& items = pages_[page_].items;
  if (index < 0 || index >= static_cast<int>(items.size())) return Action::None;
  Item& it = items[index];
  if (swatch < 0 || swatch >= static_cast<int>(it.swatches.size()) || !it.set) return Action::None;
  const bool again = it.get && it.get(s_) == swatch;
  it.set(s_, swatch);
  Layout();
  if (it.swatches[swatch] == kSwatchCustom) {  // the custom colour: choose it (again)
    pickItem_ = index;
    return Action::PickColor;
  }
  return again ? Action::None : Action::Changed;
}

COLORREF SettingsUI::PickColorCurrent() const {
  const auto& items = pages_[page_].items;
  if (pickItem_ < 0 || pickItem_ >= static_cast<int>(items.size()) || !items[pickItem_].customGet) return RGB(0, 103, 192);
  return items[pickItem_].customGet(s_);
}

void SettingsUI::SetPickedColor(COLORREF c) {
  auto& items = pages_[page_].items;
  if (pickItem_ < 0 || pickItem_ >= static_cast<int>(items.size()) || !items[pickItem_].customSet) return;
  items[pickItem_].customSet(s_, c & 0xFFFFFF);
  Layout();
}

bool SettingsUI::AnimationsOn() const {
  BOOL on = TRUE;
  SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
  return animate_ && s_.animations && on;
}

bool SettingsUI::Animating() const {
  return Progress(pageStart_, kPageMs) < 1 || Progress(navStart_, kNavMs) < 1 || Progress(toggleStart_, kToggleMs) < 1;
}

float SettingsUI::NavHighlightTop() const {
  const float target = navTop_ + navItemH_ * static_cast<float>(page_);
  const float e = EaseOut(Progress(navStart_, kNavMs));
  return navFrom_ + (target - navFrom_) * e;
}

bool SettingsUI::UsesPreset() const {
  EnsureSystemTheme();
  CandidateWindow::PresetColors pr;
  return !(s_.theme == 0 && sysHighContrast_) && CandidateWindow::Preset(EffectivePalette(), &pr);
}

bool SettingsUI::Dark() const {
  EnsureSystemTheme();
  if (sysHighContrast_ && s_.theme == 0) return false;
  CandidateWindow::PresetColors pr;
  if (CandidateWindow::Preset(EffectivePalette(), &pr)) return pr.dark;
  if (s_.theme == 1) return false;
  if (s_.theme == 2) return true;
  return sysDark_;
}

SettingsUI::Palette SettingsUI::Colors() const {
  EnsureSystemTheme();
  if (s_.theme == 0 && sysHighContrast_) {
    const COLORREF win = GetSysColor(COLOR_WINDOW), text = GetSysColor(COLOR_WINDOWTEXT), hl = GetSysColor(COLOR_HIGHLIGHT);
    return {win, win, text, text, text, hl, GetSysColor(COLOR_HIGHLIGHTTEXT), win, text, text, hl,
            1, 1, 1, 1, 1, 0.3f, 0.5f, true};
  }
  const COLORREF white = RGB(255, 255, 255), black = RGB(0, 0, 0);
  const COLORREF chosen = EffectiveAccent();
  // Text on the accent: black or white, whichever reads better.
  auto onAccent = [&](COLORREF a) {
    const float l = 0.299f * GetRValue(a) + 0.587f * GetGValue(a) + 0.114f * GetBValue(a);
    return l > 150 ? black : white;
  };
  CandidateWindow::PresetColors pr;
  if (CandidateWindow::Preset(EffectivePalette(), &pr)) {  // a fixed palette, always opaque
    COLORREF accent = ShadeColor(chosen != CLR_INVALID ? chosen : pr.accent, EffectiveShade());
    if (pr.dark && chosen != CLR_INVALID) accent = Mix(accent, white, 0.3f);
    const COLORREF card = pr.dark ? Mix(pr.bg, white, 0.05f) : Mix(pr.bg, white, 0.55f);
    return {Mix(pr.bg, pr.text, pr.dark ? 0.0f : 0.025f),
            card,
            Mix(pr.bg, pr.text, pr.dark ? 0.14f : 0.10f),
            pr.text,
            pr.label,
            accent,
            onAccent(accent),
            pr.dark ? Mix(pr.bg, white, 0.09f) : Mix(pr.bg, white, 0.75f),
            Mix(pr.bg, pr.text, pr.dark ? 0.22f : 0.18f),
            pr.dark ? RGB(255, 153, 164) : RGB(196, 43, 28),
            pr.text,
            1, 1, 1, 1, 1, pr.dark ? 0.06f : 0.045f, pr.dark ? 0.10f : 0.07f, false};
  }
  const COLORREF system = sysAccent_;
  const COLORREF accent = ShadeColor(chosen != CLR_INVALID ? chosen : system, EffectiveShade());
  if (Dark()) {
    const COLORREF a = Mix(accent, white, 0.35f);
    Palette p = {RGB(32, 32, 32),   RGB(43, 43, 43),   RGB(29, 29, 29), white,
                 RGB(200, 200, 200), a,                onAccent(a),
                 RGB(55, 55, 55),   RGB(70, 70, 70),   RGB(255, 153, 164), white,
                 1, 1, 1, 1, 1, 0.05f, 0.08f, false};
    if (mica_) {  // Windows 11 dark tokens over the backdrop
      p.bgA = 0;
      p.card = white, p.cardA = 0.05f;
      p.cardBorder = black, p.cardBorderA = 0.10f;
      p.control = white, p.controlA = 0.06f;
      p.controlBorder = white, p.controlBorderA = 0.09f;
    }
    return p;
  }
  Palette p = {RGB(243, 243, 243), RGB(251, 251, 251), RGB(229, 229, 229), RGB(27, 27, 27),
               RGB(96, 96, 96),    accent,             onAccent(accent),
               RGB(254, 254, 254), RGB(208, 208, 208), RGB(196, 43, 28),   black,
               1, 1, 1, 1, 1, 0.04f, 0.06f, false};
  if (mica_) {  // Windows 11 light tokens over the backdrop
    p.bgA = 0;
    p.card = white, p.cardA = 0.70f;
    p.cardBorder = black, p.cardBorderA = 0.06f;
    p.control = white, p.controlA = 0.70f;
    p.controlBorder = black, p.controlBorderA = 0.12f;
  }
  return p;
}

void SettingsUI::EditColors(COLORREF* bg, COLORREF* text) const {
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

namespace {
std::wstring LocalTime(long long unix) {
  const unsigned long long t = static_cast<unsigned long long>(unix + 11'644'473'600LL) * 10'000'000ULL;
  const FILETIME ft = {static_cast<DWORD>(t), static_cast<DWORD>(t >> 32)};
  SYSTEMTIME utc, st;
  if (!FileTimeToSystemTime(&ft, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &st)) return L"";
  wchar_t buf[64];
  swprintf_s(buf, L"%04u-%02u-%02u %02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
  return buf;
}
constexpr int kUpdateDays[] = {1, 7, 14, 30};
}  // namespace

std::vector<SettingsUI::Item> SettingsUI::UpdateItems() {
  std::vector<Item> items;
  auto add = [&](Kind k, std::wstring title, std::wstring desc) -> Item& {
    Item it{k};
    it.title = std::move(title);
    it.desc = std::move(desc);
    items.push_back(std::move(it));
    return items.back();
  };
  auto button = [&](std::wstring title, std::wstring desc, std::wstring label, Action a) {
    Item& it = add(Kind::Button, std::move(title), std::move(desc));
    it.button = std::move(label);
    it.action = a;
  };
  const UpdateState& u = updView_.user;
  Version4 latest;
  const bool available = UpdateAvailable(&latest);
  const bool ready = u.phase == L"ready";

  // What is going on, in one or two lines.
  std::wstring now;
  if (updView_.busy) {
    const UpdateState& w = u.phase == L"installing" && updView_.silent.phase == L"downloading" ? updView_.silent : u;
    if (w.phase == L"downloading") now = L"正在下載新版本… " + std::to_wstring(w.percent) + L"%";
    else if (w.phase == L"installing") now = L"正在安裝新版本…";
    else now = L"正在檢查更新…";
  } else if (updView_.restart) {
    now = L"已在背景更新到這個版本；重新開機後，所有程式都會套用";
  } else if (!u.error.empty()) {
    now = UpdateErrorText(u.error);
  } else if (available) {
    now = L"有新版本 " + latest.Shown();
  } else if (u.lastCheck > 0) {
    now = L"已是最新版本";
  } else {
    now = L"還沒有檢查過更新";
  }
  if (u.lastCheck > 0) now += L"\n上次檢查：" + LocalTime(u.lastCheck);
  add(Kind::Info, L"目前版本 " + updView_.installed.Shown(), now);
  button(L"檢查更新", L"現在連線到 GitHub 看有沒有新版本", updView_.busy ? L"處理中…" : L"立即檢查", Action::CheckUpdate);
  if (available) {
    button(ready ? L"安裝 " + latest.Shown() : L"更新到 " + latest.Shown(),
           ready ? L"已下載並驗證；設定與學習紀錄都會保留，不需要關閉其他程式" : L"約 200 MB；設定與學習紀錄都會保留，不需要關閉其他程式",
           updView_.busy ? L"處理中…" : ready ? L"安裝" : L"下載並安裝", Action::InstallUpdate);
    button(L"版本說明", L"在瀏覽器開啟這個版本的網頁", L"開啟", Action::UpdateNotes);
    if (!u.notes.empty()) add(Kind::Info, L"這一版的重點", u.notes);
  }

  add(Kind::Header, L"自動更新", L"");
  {
    Item& it = add(Kind::Choice, L"更新方式", L"選了才會連線到網路");
    it.options = {L"不要自動更新", L"自動檢查更新", L"自動檢查並下載", L"自動檢查、下載並靜默安裝"};
    it.get = [this](const ZhuinSettings&) { return upd_.mode; };
    it.set = [this](ZhuinSettings&, int i) { upd_.mode = i; };
  }
  if (upd_.mode != kUpdateOff) {
    Item& it = add(Kind::Choice, L"檢查頻率", L"失敗時隔天再試");
    it.options = {L"每天", L"每週", L"每兩週", L"每月", L"自訂"};
    it.get = [this](const ZhuinSettings&) {
      for (int i = 0; !upd_.custom && i < 4; ++i)
        if (kUpdateDays[i] == upd_.days) return i;
      return 4;
    };
    it.set = [this](ZhuinSettings&, int i) {
      upd_.custom = i == 4;
      if (i < 4) upd_.days = kUpdateDays[i];
    };
    if (it.get(s_) == 4) {
      Item& days = add(Kind::Slider, L"自訂天數", L"每隔幾天檢查一次");
      days.min = 1, days.max = 90, days.step = 1;
      days.unit = L" 天";
      days.get = [this](const ZhuinSettings&) { return upd_.days; };
      days.set = [this](ZhuinSettings&, int v) { upd_.days = v; };
    }
  }
  static const wchar_t* const kAbout[] = {
      L"不會連線到網路。需要時可以按上面的「立即檢查」。",
      L"有新版本時顯示通知，由你決定要不要下載。",
      L"在背景下載並驗證，完成後通知你安裝。使用計量付費網路時不會下載。",
      L"在背景下載並安裝，不顯示視窗，也不關閉任何程式。安裝後新開的程式會使用新版，重新開機後全部套用。使用計量付費網路或電池時會延後。"};
  add(Kind::Info, L"這個選項的作用", kAbout[std::clamp(upd_.mode, 0, 3)]);
  add(Kind::Info, L"隱私與安全",
      L"只有更新程式會連線到 github.com；輸入法本身不連網。不會傳送你輸入的內容、使用紀錄或任何識別碼，但和瀏覽網頁一樣，GitHub 會看到你的 IP 位址。\n"
      L"只接受以 Zhuin 專屬金鑰簽署的更新，而且不會安裝較舊的版本。");
  return items;
}

void SettingsUI::BuildPages() {
  pages_.clear();
  auto header = [](const std::wstring& t) {
    Item it{Kind::Header};
    it.title = t;
    return it;
  };
  auto toggle = [](const wchar_t* t, const wchar_t* d, bool ZhuinSettings::*f) {
    Item it{Kind::Toggle};
    it.title = t;
    it.desc = d;
    it.flag = f;
    return it;
  };
  auto choice = [](const wchar_t* t, const wchar_t* d, std::vector<std::wstring> opts,
                   std::function<int(const ZhuinSettings&)> get, std::function<void(ZhuinSettings&, int)> set) {
    Item it{Kind::Choice};
    it.title = t;
    it.desc = d;
    it.options = std::move(opts);
    it.get = std::move(get);
    it.set = std::move(set);
    return it;
  };
  auto slider = [](const wchar_t* t, const wchar_t* d, int lo, int hi, int step, const wchar_t* unit,
                   std::function<int(const ZhuinSettings&)> get, std::function<void(ZhuinSettings&, int)> set) {
    Item it{Kind::Slider};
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
  auto swatches = [](const wchar_t* t, const wchar_t* d, std::vector<int> codes, std::function<int(const ZhuinSettings&)> get,
                     std::function<void(ZhuinSettings&, int)> set, std::function<COLORREF(const ZhuinSettings&)> customGet,
                     std::function<void(ZhuinSettings&, COLORREF)> customSet) {
    Item it{Kind::Swatches};
    it.title = t;
    it.desc = d;
    it.swatches = std::move(codes);
    it.get = std::move(get);
    it.set = std::move(set);
    it.customGet = std::move(customGet);
    it.customSet = std::move(customSet);
    return it;
  };
  auto button = [](std::wstring t, std::wstring d, const wchar_t* label, Action a, bool danger = false) {
    Item it{Kind::Button};
    it.title = std::move(t);
    it.desc = std::move(d);
    it.button = label;
    it.action = a;
    it.danger = danger;
    return it;
  };
  auto info = [](const wchar_t* t, std::wstring d) {
    Item it{Kind::Info};
    it.title = t;
    it.desc = std::move(d);
    return it;
  };
  auto indexOf = [](const std::vector<std::wstring>& opts, const std::wstring& v) {
    for (size_t i = 0; i < opts.size(); ++i)
      if (opts[i] == v) return static_cast<int>(i);
    return 0;
  };

  const std::vector<std::wstring> keys = {L"123456789", L"1234567890", L"asdfghjkl"};

  pages_.push_back({L"\xE713", L"一般",
                    {header(L"選字"),
                     choice(L"選字鍵", L"選擇候選字用的按鍵", keys,
                            [keys, indexOf](const ZhuinSettings& s) { return indexOf(keys, s.selectKeys); },
                            [keys](ZhuinSettings& s, int i) {
                              s.selectKeys = keys[i];
                              s.perPage = std::min<int>(s.perPage, static_cast<int>(s.selectKeys.size()));
                            }),
                     slider(L"每頁候選字數", L"一頁顯示幾個候選字（不超過選字鍵的數目）", 3, 10, 1, L" 個",
                            [](const ZhuinSettings& s) { return s.perPage; },
                            [](ZhuinSettings& s, int v) { s.perPage = std::min<int>(v, static_cast<int>(s.selectKeys.size())); }),
                     header(L"輸入模式"),
                     toggle(L"預設為中文模式", L"開啟新視窗時使用中文輸入；單按 Shift 切換中英", &ZhuinSettings::startChinese),
                     toggle(L"中文模式預設全形", L"中文模式一開始使用全形（空白、符號與英數皆全形）；Shift＋空白 切換", &ZhuinSettings::startFullWidth),
                     toggle(L"英數模式預設全形", L"英數模式下每個字元都輸入全形", &ZhuinSettings::startFullWidthEnglish),
                     toggle(L"記住每個程式的中英模式", L"切換過的程式下次沿用；終端機與程式編輯器（cmd、PowerShell、VS Code…）預設英文",
                            &ZhuinSettings::appModes),
                     header(L"鍵盤"),
                     button(L"加入鍵盤清單", L"把「注音 (Zhuin)」加入中文（臺灣）的鍵盤清單", L"加入", Action::AddKeyboard),
                     button(L"設為預設輸入法", L"等同 Windows 設定中的「覆寫預設輸入法」", L"設為預設", Action::MakeDefault),
                     header(L"設定視窗"),
                     choice(L"設定視窗配色", L"可以和候選字視窗一樣，或另外選一組", {L"和候選字視窗相同", L"跟隨 Windows", L"紙本", L"深海", L"高彩度"},
                            [](const ZhuinSettings& s) { return s.uiPalette; }, [](ZhuinSettings& s, int i) { s.uiPalette = i; }),
                     swatches(L"設定視窗輔色", L"按鈕、開關與選取項目",
                              {kSwatchSame, kSwatchWindows, 1, 2, 3, 4, 5, 6, kSwatchCustom},
                              [](const ZhuinSettings& s) { return s.uiAccent; }, [](ZhuinSettings& s, int i) { s.uiAccent = i; },
                              [](const ZhuinSettings& s) { return s.uiAccentCustom; },
                              [](ZhuinSettings& s, COLORREF c) { s.uiAccentCustom = c; }),
                     slider(L"設定視窗輔色濃淡", L"往左較深、往右較淺（和候選字視窗相同時用候選字視窗的濃淡）", -50, 50, 5, L"",
                            [](const ZhuinSettings& s) { return s.uiAccent == 0 ? s.accentShade : s.uiAccentShade; },
                            [](ZhuinSettings& s, int v) {
                              if (s.uiAccent == 0) s.accentShade = v;
                              else s.uiAccentShade = v;
                            }),
                     toggle(L"Mica 背景", L"Windows 11 的半透明背景（22H2 以上；配色跟隨 Windows 時）", &ZhuinSettings::mica),
                     button(L"還原預設值", L"所有設定回到初始值（自訂詞彙與學習紀錄不受影響）", L"還原", Action::ResetDefaults)}});

  pages_.push_back(
      {L"\xE8FF", L"候選字視窗",
       {Item{Kind::Preview},
        choice(L"排列方式", L"候選字一列一個，或排成一橫列", {L"直式", L"橫式"},
               [](const ZhuinSettings& s) { return s.layout; }, [](ZhuinSettings& s, int i) { s.layout = i; }),
        choice(L"外觀", L"淺色或深色；設定視窗也一起套用", {L"跟隨 Windows", L"淺色", L"深色"},
               [](const ZhuinSettings& s) { return s.theme; }, [](ZhuinSettings& s, int i) { s.theme = i; }),
        slider(L"字型大小", L"候選字的字級", 12, 28, 1, L" 點",
               [](const ZhuinSettings& s) { return s.fontSize; }, [](ZhuinSettings& s, int v) { s.fontSize = v; }),
        choice(L"密度", L"每一列候選字的高度", {L"標準", L"緊湊", L"寬鬆"},
               [](const ZhuinSettings& s) { return s.density; }, [](ZhuinSettings& s, int i) { s.density = i; }),
        header(L"顏色與材質"),
        choice(L"配色", L"「跟隨外觀」依上面的淺色／深色；或選一組固定的配色", {L"跟隨外觀", L"紙本", L"深海", L"高彩度"},
               [](const ZhuinSettings& s) { return s.palette; }, [](ZhuinSettings& s, int i) { s.palette = i; }),
        swatches(L"輔色", L"反白、讀音標籤與頁碼圓點",
                 {kSwatchWindows, 1, 2, 3, 4, 5, 6, kSwatchCustom},
                 [](const ZhuinSettings& s) { return s.accent; }, [](ZhuinSettings& s, int i) { s.accent = i; },
                 [](const ZhuinSettings& s) { return s.accentCustom; }, [](ZhuinSettings& s, COLORREF c) { s.accentCustom = c; }),
        slider(L"輔色濃淡", L"往左較深、往右較淺", -50, 50, 5, L"",
               [](const ZhuinSettings& s) { return s.accentShade; }, [](ZhuinSettings& s, int v) { s.accentShade = v; }),
        toggle(L"半透明材質", L"Windows 11 的壓克力（Acrylic）半透明背景，透出後面的視窗（Windows 11）", &ZhuinSettings::acrylic),
        slider(L"背景不透明度", L"半透明材質開啟時，背景顏色蓋上去的濃淡；越低越透明", 30, 100, 5, L"%",
               [](const ZhuinSettings& s) { return s.opacity; }, [](ZhuinSettings& s, int v) { s.opacity = v; }),
        toggle(L"動畫", L"候選字清單滑入、翻頁滑動、反白移動，以及這個設定視窗的換頁與開關動畫；Windows 關閉動畫效果時也不播放", &ZhuinSettings::animations),
        header(L"字型"),
        choice(L"候選字字型", L"候選清單與放大字形", {L"微軟正黑體", L"新細明體", L"標楷體"},
               [](const ZhuinSettings& s) { return s.candFont; }, [](ZhuinSettings& s, int i) { s.candFont = i; }),
        choice(L"讀音字型", L"清單上方的注音標籤；楷體的注音比較好認", {L"微軟正黑體", L"新細明體", L"標楷體"},
               [](const ZhuinSettings& s) { return s.readFont; }, [](ZhuinSettings& s, int i) { s.readFont = i; }),
        header(L"內容"),
        toggle(L"顯示讀音", L"清單上方以標籤顯示正在改的詞的讀音，例如 ㄍㄜˋ", &ZhuinSettings::showReading),
        toggle(L"分組分隔線", L"詞、單字、Emoji、英文、數字之間加分隔線與間距", &ZhuinSettings::groups),
        toggle(L"標示來源", L"自訂詞標「自訂」，選過的詞加圓點", &ZhuinSettings::markers),
        toggle(L"放大字形", L"滑鼠停在候選字上時，旁邊放大顯示", &ZhuinSettings::zoom),
        toggle(L"Emoji 不佔選字鍵", L"數字鍵只對應文字候選；Emoji 排在下面一列，用方向鍵或滑鼠選", &ZhuinSettings::emojiUnnumbered),
        info(L"操作提示", L"Tab 展開成表格　滾輪或 ‹ › 翻頁\n右鍵點候選字：選用、加入自訂詞彙、清除學習紀錄、複製")}});

  pages_.push_back({L"\xE765", L"觸控鍵盤",
                    {button(L"浮動觸控鍵盤", L"立即開啟或隱藏自訂觸控鍵盤（不搶奪目標視窗焦點）", L"開啟 / 隱藏",
                            Action::ToggleTouchKeyboard),
                     toggle(L"點擊輸入框時自動彈出", L"切換到可輸入文字的欄位時自動顯示觸控鍵盤，離開時自動收起",
                            &ZhuinSettings::touchKeyboardAuto),
                     toggle(L"螢幕邊緣保留懸浮按鈕", L"鍵盤收起時在螢幕左右邊緣顯示半透明小按鈕，隨時點開（可拖曳上下移動與換邊）",
                            &ZhuinSettings::touchKeyboardFab),
                     toggle(L"預設展開完整鍵盤", L"於上方加開 Esc、Tab、Home、End、PgUp/Dn 與方向鍵列；亦可從鍵盤工具列即時切換",
                            &ZhuinSettings::touchKeyboardExpanded),
                     toggle(L"按鍵氣泡放大預覽", L"觸控或按下按鍵時，在按鍵上方顯示放大氣泡提示",
                            &ZhuinSettings::touchKeyboardPreview),
                     toggle(L"Ctrl＋Alt＋K 快捷鍵", L"在任何支援的程式中按 Ctrl＋Alt＋K 切換顯示或隱藏觸控鍵盤",
                            &ZhuinSettings::touchKeyboardHotkey),
                     header(L"尺寸與位置"),
                     slider(L"鍵盤顯示大小", L"調整整體縮放比例，或直接拖曳鍵盤邊角即時縮放", 70, 150, 5, L"%",
                            [](const ZhuinSettings& s) { return s.touchKeyboardScale; },
                            [](ZhuinSettings& s, int v) { s.touchKeyboardScale = v; }),
                     button(L"重設鍵盤位置", L"將浮動鍵盤與懸浮按鈕恢復預設位置（螢幕下方置中／右側邊緣）", L"重設位置",
                            Action::ResetKeyboardPos),
                     info(L"外觀與主題",
                          L"觸控鍵盤會自動套用「候選字視窗」頁面中的外觀（深淺色）、配色、輔色、半透明材質與字型設定。")}});

  pages_.push_back({L"\xEA80", L"智慧輸入",
                    {toggle(L"神經網路選字", L"用精簡神經網路語言模型結合最多 64 字前文檢查整句，選字更準；模型跨程式共用記憶體，32／64 位元程式與開始搜尋皆可使用",
                            &ZhuinSettings::rerank),
                     toggle(L"中英混打", L"拼不成注音的字母自動變成英文，例如 iPhone、hello（與「免打聲調輸入」的純小寫模式互不相容；開啟免打聲調時僅保留 Shift＋大寫開頭英文）",
                            &ZhuinSettings::mixedEnglish),
                     toggle(L"數字鍵自動判斷", L"按下第一排先顯示數字；2025、1043、單按 3/7、5＋Enter 等輸出數字，組出注音時自動轉中文", &ZhuinSettings::numbers),
                     toggle(L"獨立數字按空白優先輸出數字", L"組字區開頭單打 5、10、20 等按空白直接出數字（按 ↓ 仍可選一聲漢字）；中文句中如「上班」不受影響",
                            &ZhuinSettings::numbersFirst),
                     toggle(L"輕聲字可用本調輸入", L"「這個」打成 ㄓㄜˋ ㄍㄜˋ 也能選對", &ZhuinSettings::lightTone),
                     toggle(L"免打聲調輸入", L"連續打注音可省略聲調（隨時可補按聲調鍵或空白限縮）；注意：與「中英混打」純小寫自動判英文互不相容（開啟時僅保留 Shift＋大寫開頭英文）",
                            &ZhuinSettings::toneless),
                     toggle(L"聯想詞（下一詞預測）", L"送出後依最多 64 字前文以神經網路與詞庫預測下一個詞，用 Shift＋選字鍵選取（預設關閉）", &ZhuinSettings::assoc),
                     toggle(L"Emoji 候選", L"候選清單中出現相關的 Emoji", &ZhuinSettings::emoji),
                     toggle(L"用「台」不用「臺」", L"台灣、台北、舞台；關閉時照辭典寫法出「臺」", &ZhuinSettings::tai),
                     toggle(L"輸出簡體字", L"照常打注音、看繁體候選，送出時轉成簡體；工作列的中／英選單也能切換", &ZhuinSettings::simplified),
                     header(L"模糊音（分不清的音，打哪一個都找得到）"),
                     toggle(L"ㄣ／ㄥ", L"例如 ㄓㄣ 也找得到「蒸」、ㄒㄧㄥ 也找得到「新」", &ZhuinSettings::fuzzyEnEng),
                     toggle(L"ㄓ／ㄗ", L"例如 ㄗˋ 也找得到「至」", &ZhuinSettings::fuzzyZhZ),
                     toggle(L"ㄔ／ㄘ", L"例如 ㄘ 也找得到「吃」", &ZhuinSettings::fuzzyChC),
                     toggle(L"ㄕ／ㄙ", L"例如 ㄙˋ 也找得到「是」", &ZhuinSettings::fuzzyShS),
                     header(L"打錯字"),
                     toggle(L"按到相鄰的鍵", L"注音按到旁邊同一類的鍵也找得到，例如 ㄎㄧˇ ㄏㄠˇ（d 在 s 旁邊）也能打出「你好」；每個詞最多改一個鍵，打對的仍排前面",
                            &ZhuinSettings::typoAdjacent)}});

  pages_.push_back({L"\xE8C1", L"標點與全形",
                    {toggle(L"使用中文標點", L"Ctrl＋符號鍵輸入中文標點（華碩智慧輸入法風格）", &ZhuinSettings::chinesePunct),
                     toggle(L"中文半形模式維持全形標點", L"半形時 Ctrl 快速標點與括號清單仍為全形；關閉則隨半形轉成半形（舊版模式）",
                            &ZhuinSettings::halfWidthFullPunct),
                     toggle(L"輸入標點時一併送出", L"打標點時，把組字區的字一起送出", &ZhuinSettings::commitOnPunct),
                     toggle(L"括號自動配對", L"打「（【『 等左括號時自動補上右括號，游標放在中間；打右括號會跳過補上的那個。中文半形與英數模式的 ( [ { \" 也成對",
                            &ZhuinSettings::autoPair),
                     info(L"快速鍵", L"Ctrl＋[ ／ Ctrl＋]：括號與標點清單　` ：符號選單（希臘字母、工程符號、注音與聲調…）\nShift＋空白：切換全形／半形　單按 Shift：切換中英\n組字中按 ↑：不轉換，直接送出注音符號（含聲調）")}});

  // Words and learning
  std::vector<Item> words;
  Item form{Kind::Form};
  form.title = L"新增詞彙";
  form.desc = L"加入的詞或字打相同注音時優先；注音可留空，或打注音符號、大千按鍵（su3cl3）";
  form.button = L"加入";
  form.action = Action::AddWord;
  words.push_back(form);
  words.push_back(header(L"我的詞彙（" + std::to_wstring(words_.size()) + L" 個）"));
  if (words_.empty()) {
    words.push_back(info(L"還沒有自訂詞彙", L"也可以在候選字上按右鍵 →「加入自訂詞彙」"));
  }
  for (const UserWord& w : words_) {
    Item it = button(w.word, w.reading.empty() ? L"（自動判斷讀音）" : w.reading, L"刪除", Action::RemoveWord);
    it.data = w.word;
    words.push_back(it);
  }
  words.push_back(header(L"學習紀錄"));
  words.push_back(toggle(L"根據選字調整候選順序", L"記住你選過的字詞，下次優先顯示", &ZhuinSettings::learn));
  words.push_back(toggle(L"選取組字區的字加入自訂詞彙",
                         L"打字時按 Shift＋← → 選取，按 Enter 送出並把選取的字（以打的注音）加入自訂詞彙",
                         &ZhuinSettings::selectToWord));
  words.push_back(toggle(L"在開始搜尋與市集 App 使用自訂詞彙",
                         L"讓 Win＋S 搜尋等沙盒程式讀取自訂詞彙與設定（只能讀取；學習紀錄與快捷文字不分享）",
                         &ZhuinSettings::appWords));
  words.push_back(button(L"選字紀錄", L"記住 " + std::to_wstring(learnedPicks_) + L" 個選過的字詞，以及單字的預設選擇",
                         L"清除", Action::ClearPicks));
  words.push_back(button(L"整句學習", L"" + std::to_wstring(learnedSentences_) + L" 筆詞語接續的紀錄（例如「這個」常接「問題」）",
                         L"清除", Action::ClearSentences));
  words.push_back(header(L"檔案"));
  words.push_back(button(L"以記事本編輯", L"直接編輯 user_words.tsv（一行一個詞：詞<Tab>注音<Tab>權重）", L"編輯", Action::EditWords));
  words.push_back(button(L"快捷文字", L"quick_text.tsv：一行「代碼<Tab>文字」，打代碼（例如 addr）就會列出文字", L"編輯",
                         Action::EditQuickText));
  words.push_back(button(L"使用者資料夾", userDir_.empty() ? L"%APPDATA%\\Zhuin" : userDir_, L"開啟", Action::OpenFolder));
  words.push_back(header(L"備份與移轉"));
  words.push_back(button(L"匯出", L"把設定、自訂詞彙、快捷文字與學習紀錄複製到選擇的資料夾", L"匯出…", Action::ExportData));
  words.push_back(button(L"匯入", L"從備份資料夾還原；目前的資料會先另存在使用者資料夾的 before-import", L"匯入…",
                         Action::ImportData));
  words.push_back(button(L"匯入詞彙清單", L"文字檔一行一個詞，可在詞後加 Tab 或空白再寫注音；已有的詞會略過", L"選擇檔案…",
                         Action::ImportWords));
  pages_.push_back({L"\xE8F1", L"詞彙與學習", std::move(words)});

  // Quick start: always available here, with a button to re-open the interactive tour.
  pages_.push_back(
      {L"\xE7BE", L"快速上手",
       {button(L"互動上手導覽與初始設定", L"用內建練習框實際體驗每一個功能，並逐步設定常用開關", L"開啟導覽",
               Action::StartTour),
        button(L"AI 決策透視實驗室（X-Ray）", L"即時對比純 N-gram 與 10.1 MB ZLM1 神經網路重排、64 字前文翻盤與毫秒延遲",
               L"開啟透視", Action::OpenXRay),
        header(L"1　切換到 Zhuin"),
        info(L"Windows 鍵＋空白鍵", L"切換輸入法，直到工作列右下角出現「中」。單按 Shift 切換中文／英文。"),
        button(L"設為預設輸入法", L"每個程式一開始就使用 Zhuin，不必每次切換", L"設為預設", Action::MakeDefault),
        header(L"2　連續打一整句"),
        info(L"大千鍵盤＋聲調鍵",
             L"每個字打完按聲調鍵（3 ˇ、4 ˋ、6 ˊ、7 ˙），一聲按空白。不必每個字都選：Zhuin 依整句自動選字，"
             L"組字區有底線，打完按 Enter 送出。\n例如打 ㄐㄧㄣ ㄊㄧㄢ ㄊㄧㄢ ㄑㄧˋ ㄏㄣˇ ㄏㄠˇ，得到「今天天氣很好」。"),
        header(L"3　修改選錯的字"),
        info(L"← →　↓　數字鍵", L"用 ← → 移到選錯的字，按 ↓ 打開候選清單，用數字鍵選。選過的字詞會記住，下次排在前面。"),
        info(L"已經送出的字：Ctrl＋Alt＋R", L"選取文字（或游標停在剛打的字後面）按 Ctrl＋Alt＋R，文字回到組字區重新選字。"),
        header(L"4　常用按鍵"),
        info(L"送出與取消", L"Enter 送出、Esc 取消、Backspace 刪除；Shift＋空白 切換全形／半形"),
        info(L"中文標點", L"Ctrl＋,＝，　Ctrl＋.＝。　Ctrl＋'＝、　Ctrl＋[＝「　Ctrl＋]＝」"),
        info(L"符號與數字", L"` 鍵（數字 1 左邊）打開符號選單；數字照打，在數字上按 ↓ 可改成一百二十三、壹佰貳拾參"),
        header(L"5　讓 Zhuin 更懂你"),
        button(L"加入自己的詞", L"人名、專有名詞加入後永遠排在第一個；也可以在候選字上按右鍵加入", L"前往", Action::GoWords),
        info(L"還有問題？", L"按 F1 搜尋說明，例如：全形、模糊音、刪除詞、emoji")}});

  // Help: every topic by category, or the search results.
  std::vector<Item> help;
  help.push_back(Item{Kind::Search});
  auto topic = [](const HelpTopic& t, bool withCategory) {
    Item it{Kind::Help};
    it.title = t.title;
    it.desc = t.body;
    if (withCategory) it.tag = t.category;
    return it;
  };
  const auto& topics = HelpTopics();
  if (search_.find_first_not_of(L" \x3000") == std::wstring::npos) {
    for (const std::wstring& cat : HelpCategories()) {
      help.push_back(header(cat));
      for (const HelpTopic& t : topics)
        if (cat == t.category) help.push_back(topic(t, false));
    }
  } else {
    const std::vector<int> found = SearchHelp(search_);
    help.push_back(header(L"搜尋結果（" + std::to_wstring(found.size()) + L" 項）"));
    if (found.empty())
      help.push_back(info(L"找不到符合的說明", L"換個說法試試，例如：全形、希臘字母、刪除詞、emoji、數字、聯想"));
    for (int i : found) help.push_back(topic(topics[i], true));
  }
  pages_.push_back({L"\xE897", L"說明", std::move(help)});

  pages_.push_back({L"\xE895", L"軟體更新", UpdateItems()});

  pages_.push_back({L"\xE946", L"關於",
                    {info(L"Zhuin 注音輸入法", version_.empty() ? L"版本資訊無法取得" : version_),
                     info(L"語言模型", model_.empty() ? L"找不到 model.bin" : model_),
                     info(L"著作權與軟體授權",
                          L"Copyright (C) 2026 Zhuin Contributors\n"
                          L"本軟體以 GNU General Public License v3.0（GPL-3.0-only）釋出，不提供任何擔保；\n"
                          L"使用者得依 GPL-3.0 條款自由重製、修改與再散布。\n"
                          L"原始碼：https://github.com/iansu0826-collab/Zhuin\n"
                          L"完整授權與第三方聲明見安裝目錄 licenses\\LICENSE.txt 與 THIRD_PARTY_NOTICES.txt"),
                     info(L"第三方資料、模型與元件致謝",
                          L"詞庫：中華民國教育部《重編國語辭典修訂本》（CC BY-ND 3.0 TW，經 g0v/moedict-data）\n"
                          L"語料：維基百科／維基新聞（CC BY-SA 4.0）、CC-100（Common Crawl）\n"
                          L"神經網路模型：由中研院 CKIP GPT2（GPL-3.0）蒸餾，搭配繁中論壇語料（Apache-2.0 / MIT）與零外部 LLM 聯合 MRT 微調\n"
                          L"簡繁轉換：OpenCC（Apache-2.0）\n"
                          L"Emoji 與罕用字讀音：Unicode CLDR & Unihan（Unicode-3.0，輔以 pypinyin MIT）\n"
                          L"英文詞頻表：Hermit Dave / FrequencyWords OpenSubtitles 2018（CC BY-SA 4.0）\n"
                          L"Rust 相依套件（memmap2、libc 等，MIT / Apache-2.0 / ISC）：詳見 THIRD_PARTY_NOTICES.txt"),
                     button(L"解除安裝 Zhuin", L"自訂詞彙與學習紀錄會保留在使用者資料夾", L"解除安裝…", Action::Uninstall, true)}});
  // A line under each page title.
  const std::pair<const wchar_t*, const wchar_t*> subtitles[] = {
      {L"一般", L"選字鍵、輸入模式、鍵盤清單與這個設定視窗的外觀"},
      {L"候選字視窗", L"排列、顏色、材質與字型；上方預覽即時反映每一項改動"},
      {L"觸控鍵盤", L"浮動螢幕鍵盤的觸發方式、尺寸縮放與觸控回饋；外觀自動套用輸入法主題"},
      {L"智慧輸入", L"選字的方式：神經網路、中英混打、模糊音與打錯字"},
      {L"標點與全形", L"中文標點、全形半形與括號"},
      {L"詞彙與學習", L"自訂詞彙、學習紀錄、快捷文字與備份"},
      {L"快速上手", L"五個步驟開始使用 Zhuin"},
      {L"說明", L"邊打邊找，容許不完整或打錯的說法"},
      {L"軟體更新", L"檢查新版本，選擇要不要自動更新與多久檢查一次"},
      {L"關於", L"版本、授權與資料來源、語言模型與解除安裝"},
  };
  for (PageDef& pg : pages_)
    for (const auto& st : subtitles)
      if (pg.name == st.first) pg.subtitle = st.second;
  if (page_ >= PageCount()) page_ = 0;
}

void SettingsUI::RebuildHelpPage() {
  const int hp = HelpPage();
  if (hp < 0 || hp >= PageCount() || pages_[hp].name != L"說明") {
    BuildPages();
    return;
  }
  auto header = [](const std::wstring& t) {
    Item it{Kind::Header};
    it.title = t;
    return it;
  };
  auto info = [](const wchar_t* t, std::wstring d) {
    Item it{Kind::Info};
    it.title = t;
    it.desc = std::move(d);
    return it;
  };
  auto topic = [](const HelpTopic& t, bool withCategory) {
    Item it{Kind::Help};
    it.title = t.title;
    it.desc = t.body;
    if (withCategory) it.tag = t.category;
    return it;
  };
  std::vector<Item> help;
  help.push_back(Item{Kind::Search});
  const auto& topics = HelpTopics();
  if (search_.find_first_not_of(L" \x3000") == std::wstring::npos) {
    for (const std::wstring& cat : HelpCategories()) {
      help.push_back(header(cat));
      for (const HelpTopic& t : topics)
        if (cat == t.category) help.push_back(topic(t, false));
    }
  } else {
    const std::vector<int> found = SearchHelp(search_);
    help.push_back(header(L"搜尋結果（" + std::to_wstring(found.size()) + L" 項）"));
    if (found.empty())
      help.push_back(info(L"找不到符合的說明", L"換個說法試試，例如：全形、希臘字母、刪除詞、emoji、數字、聯想"));
    for (int i : found) help.push_back(topic(topics[i], true));
  }
  pages_[hp].items = std::move(help);
}

float SettingsUI::Measure(const std::wstring& s, IDWriteTextFormat* fmt) const {
  IDWriteTextLayout* layout = nullptr;
  float w = 0;
  if (dwrite_ && SUCCEEDED(dwrite_->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()), fmt, 4096, 256, &layout))) {
    DWRITE_TEXT_METRICS m = {};
    if (SUCCEEDED(layout->GetMetrics(&m))) w = m.widthIncludingTrailingWhitespace;
    layout->Release();
  }
  return w;
}

bool SettingsUI::Grouped(const Item& it) {
  return it.kind == Kind::Toggle || it.kind == Kind::Choice || it.kind == Kind::Slider || it.kind == Kind::Swatches ||
         it.kind == Kind::Button || it.kind == Kind::Info || it.kind == Kind::Form;
}

void SettingsUI::Layout() {
  if (pages_.empty() || !bodyFmt_) return;
  const float body = kBodySize * ts_, smallSz = kSmallSize * ts_;
  navW_ = std::round(200 + 50 * ts_);
  navItemH_ = std::round(std::max(40.0f, body * 2.6f));
  navTop_ = std::round(kAppSize * ts_ * 1.6f + 44);
  const float lineBody = std::round(body * 1.55f), lineSmall = std::round(smallSz * 1.5f);
  itemsTop_ = std::round(20 + kTitleSize * ts_ * 1.6f + (pages_[page_].subtitle.empty() ? 0 : lineSmall + 4) + 18);
  const float cardPlain = std::max(52.0f, lineBody + 28), cardDesc = std::max(68.0f, lineBody + lineSmall + 26);
  const float controlH = std::max(32.0f, std::round(body * 2.1f));

  const float x0 = navW_ + kMarginL, x1 = std::max(x0 + 360, w_ - kMarginR);
  float y = itemsTop_;
  auto& items = pages_[page_].items;
  for (size_t i = 0; i < items.size(); ++i) {
    Item& it = items[i];
    if (it.kind == Kind::Header) {
      const float top = i == 0 ? y : y + 14;
      it.card = {x0, top, x1, top + std::round(kHeaderSize * ts_ * 1.8f)};
      y = it.card.bottom + 2;
      continue;
    }
    // Cards that follow each other form one group: no gap between them.
    if (i > 0 && Grouped(it) && Grouped(items[i - 1])) y -= kCardGap;
    float h = it.desc.empty() ? cardPlain : cardDesc;
    // Long descriptions wrap (the quick start page has whole sentences).
    if (it.kind == Kind::Info) h = 26 + lineBody + MeasureWrapped(it.desc, wrapFmt_, (x1 - 20) - (x0 + 20));
    if (it.kind == Kind::Form) h = cardDesc + controlH + 12;
    if (it.kind == Kind::Search) h = controlH + 28;
    if (it.kind == Kind::Help) h = 14 + lineBody + 6 + MeasureWrapped(it.desc, wrapFmt_, (x1 - 20) - (x0 + 20)) + 16;
    if (it.kind == Kind::Preview) {
      CandidateWindow::Style st = CandidateStyle(s_);
      st.zoom = false;
      sample_->SetStyle(st);
      sample_->SetFontSize(s_.fontSize);
      previewW_ = 0;
      previewH_ = 0;
      sample_->DrawSample(nullptr, SampleList(s_), 0, 0, &previewW_, &previewH_);
      const float avail = (x1 - x0) - 48;
      const float scale = previewW_ > avail && previewW_ > 0 ? avail / previewW_ : 1.0f;
      h = previewH_ * scale + lineBody + 40 + 32;  // a caption, then the sample on a backdrop
    }
    it.card = {x0, y, x1, y + h};
    const float cy = y + h / 2;
    switch (it.kind) {
      case Kind::Toggle:
        it.control = {x1 - 20 - kToggleW, cy - kToggleH / 2, x1 - 20, cy + kToggleH / 2};
        break;
      case Kind::Slider: {
        const float sw = std::min(300.0f * ts_, (x1 - x0) * 0.38f);
        it.control = {x1 - 30 - sw, cy - 11, x1 - 30, cy + 11};
        break;
      }
      case Kind::Swatches: {
        const float d = std::round(24 * std::min(ts_, 1.4f)), gap = 8;
        const float sw = (d + gap) * static_cast<float>(it.swatches.size()) - gap;
        it.control = {x1 - 22 - sw, std::round(cy - d / 2), x1 - 22, std::round(cy - d / 2) + d};
        break;
      }
      case Kind::Choice: {
        float cw = 200 * ts_;
        for (const auto& o : it.options) cw = std::max(cw, Measure(o, bodyFmt_) + 56);
        it.control = {x1 - 20 - cw, cy - controlH / 2, x1 - 20, cy + controlH / 2};
        break;
      }
      case Kind::Button: {
        const float bw = std::max(96.0f, Measure(it.button, bodyFmt_) + 40);
        it.control = {x1 - 20 - bw, cy - controlH / 2, x1 - 20, cy + controlH / 2};
        break;
      }
      case Kind::Search:
        it.edit1 = {x0 + 52, cy - controlH / 2, x1 - 20, cy + controlH / 2};
        it.control = {};
        break;
      case Kind::Form: {
        // second row: [word] [reading] [add]
        const float top = y + cardDesc - 6, bw = std::max(96.0f, Measure(it.button, bodyFmt_) + 40);
        const float left = x0 + 20, right = x1 - 20 - bw - 12;
        const float wordW = std::min(220.0f * ts_, (right - left) * 0.4f);
        it.edit1 = {left, top, left + wordW, top + controlH};
        it.edit2 = {left + wordW + 12, top, right, top + controlH};
        it.control = {x1 - 20 - bw, top, x1 - 20, top + controlH};
        break;
      }
      default:
        it.control = {};
    }
    y = it.card.bottom + kCardGap;
  }
}

float SettingsUI::ContentHeight() const {
  const auto& items = pages_[page_].items;
  return items.empty() ? itemsTop_ : items.back().card.bottom + 32;
}

void SettingsUI::ClampScroll() { scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, ContentHeight() - h_)); }

bool SettingsUI::FormRects(Rect* word, Rect* reading) const {
  for (const Item& it : pages_[page_].items) {
    if (it.kind != Kind::Form) continue;
    *word = it.edit1;
    *reading = it.edit2;
    word->top -= scroll_, word->bottom -= scroll_;
    reading->top -= scroll_, reading->bottom -= scroll_;
    return true;
  }
  return false;
}

void SettingsUI::Draw(ID2D1RenderTarget* rt) {
  const Palette p = Colors();
  rt->Clear(Color(p.bg, p.bgA));
  ID2D1SolidColorBrush* brush = nullptr;
  if (FAILED(rt->CreateSolidColorBrush(Color(p.text), &brush))) return;
  auto text = [&](const std::wstring& s, IDWriteTextFormat* fmt, Rect r, COLORREF c, float a = 1.0f) {
    brush->SetColor(Color(c, a));
    rt->DrawText(s.c_str(), static_cast<UINT32>(s.size()), fmt, R(r), brush,
                 static_cast<D2D1_DRAW_TEXT_OPTIONS>(0x4 /*colour font*/ | D2D1_DRAW_TEXT_OPTIONS_CLIP));
  };
  auto round = [&](Rect r, float rad, COLORREF c, float a = 1.0f) {
    brush->SetColor(Color(c, a));
    rt->FillRoundedRectangle(D2D1::RoundedRect(R(r), rad, rad), brush);
  };
  auto outline = [&](Rect r, float rad, COLORREF c, float a = 1.0f, float width = 1.0f) {
    brush->SetColor(Color(c, a));
    rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f), rad, rad),
                             brush, width);
  };
  auto centered = [&](const std::wstring& s, IDWriteTextFormat* fmt, Rect r, COLORREF c) {
    fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    text(s, fmt, r, c);
    fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
  };
  const std::vector<int> focus = Focusables();
  const int focused = keyboardFocus_ && focus_ >= 0 && focus_ < static_cast<int>(focus.size()) ? focus[focus_] : -1000;
  const float body = kBodySize * ts_;
  const float lineBody = std::round(body * 1.55f), lineSmall = std::round(kSmallSize * ts_ * 1.5f);

  // ---- navigation pane
  const float logo = std::round(24 * std::min(ts_, 1.5f));
  const float appH = std::round(kAppSize * ts_ * 1.6f);
  const float ly = 18 + (appH - logo) / 2;
  round({20, ly, 20 + logo, ly + logo}, 6, p.accent);
  centered(L"注", appFmt_, {20, ly, 20 + logo, ly + logo}, p.onAccent);
  text(L"Zhuin 注音輸入法", appFmt_, {30 + logo, 18, navW_, 18 + appH}, p.text);
  for (int i = 0; i < PageCount(); ++i) {
    const Rect r = {10, navTop_ + navItemH_ * i, navW_ - 10, navTop_ + navItemH_ * i + navItemH_ - 4};
    const bool cur = i == page_;
    // The current page: tinted with the accent, a short bar and an accent icon.
    if (!cur && i == hoverNav_) round(r, 6, p.hover, p.hoverAlpha);
    if (cur) {  // the highlight, gliding from the previous page's entry
      const float top = NavHighlightTop();
      const Rect hr = {r.left, top, r.right, top + navItemH_ - 4};
      round(hr, 6, p.highContrast ? p.hover : p.accent, p.highContrast ? p.selectAlpha : (Dark() ? 0.18f : 0.12f));
      round({hr.left, (hr.top + hr.bottom) / 2 - 9, hr.left + 3, (hr.top + hr.bottom) / 2 + 9}, 1.5f, p.accent);
    }
    const float iw = kIconSize * ts_ + 8;
    text(pages_[i].icon, iconFmt_, {r.left + 12, r.top, r.left + 12 + iw, r.bottom}, cur && !p.highContrast ? p.accent : p.text);
    text(pages_[i].name, cur ? headerFmt_ : bodyFmt_, {r.left + 22 + iw, r.top, r.right - 8, r.bottom}, p.text);
    if (focused == -1 - i) outline(r, 7, p.text, 1, 2);
  }

  // ---- page
  rt->PushAxisAlignedClip(D2D1::RectF(navW_, 0, w_, h_), D2D1_ANTIALIAS_MODE_ALIASED);
  D2D1_MATRIX_3X2_F base;
  rt->GetTransform(&base);
  // A new page: its content fades in while sliding up a little.
  const float pageIn = EaseOut(Progress(pageStart_, kPageMs));
  ID2D1Layer* fade = nullptr;
  if (pageIn < 1 && SUCCEEDED(rt->CreateLayer(nullptr, &fade)))
    rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), pageIn),
                  fade);
  rt->SetTransform(D2D1::Matrix3x2F::Translation(0, -scroll_ + 18 * (1 - pageIn)) * base);
  const float x0 = navW_ + kMarginL;
  const float titleH = std::round(kTitleSize * ts_ * 1.6f);
  text(pages_[page_].name, titleFmt_, {x0, 20, w_ - kMarginR, 20 + titleH}, p.text);
  if (!pages_[page_].subtitle.empty())
    text(pages_[page_].subtitle, smallFmt_, {x0 + 1, 20 + titleH, w_ - kMarginR, 20 + titleH + lineSmall}, p.sub);
  const auto& items = pages_[page_].items;
  // Groups of cards: one rounded panel, a thin line between the cards.
  for (size_t i = 0; i < items.size(); ++i) {
    if (!Grouped(items[i]) || (i > 0 && Grouped(items[i - 1]))) continue;
    size_t j = i;
    while (j + 1 < items.size() && Grouped(items[j + 1])) ++j;
    const Rect g = {items[i].card.left, items[i].card.top, items[i].card.right, items[j].card.bottom};
    if (g.bottom < scroll_ - 10 || g.top > scroll_ + h_ + 10) continue;
    round(g, kRadius, p.card, p.cardA);
    outline(g, kRadius, p.cardBorder, p.cardBorderA);
    for (size_t k = i + 1; k <= j; ++k) {
      brush->SetColor(Color(p.cardBorder, std::max(p.cardBorderA, 0.5f)));
      const float ly2 = std::round(items[k].card.top) + 0.5f;
      rt->DrawLine(D2D1::Point2F(g.left + 18, ly2), D2D1::Point2F(g.right - 18, ly2), brush, 1.0f);
    }
  }
  for (size_t i = 0; i < items.size(); ++i) {
    const Item& it = items[i];
    const Rect& c = it.card;
    if (c.bottom < scroll_ - 10 || c.top > scroll_ + h_ + 10) continue;  // off screen
    if (it.kind == Kind::Header) {
      text(it.title, headerFmt_, {c.left + 2, c.top, c.right, c.bottom}, p.text);
      continue;
    }
    if (!Grouped(it)) {
      round(c, kRadius, p.card, p.cardA);
      outline(c, kRadius, p.cardBorder, p.cardBorderA);
    }
    const bool clickableCard = it.kind == Kind::Toggle || it.kind == Kind::Choice;
    if (clickableCard && static_cast<int>(i) == hoverItem_)
      round({c.left + 3, c.top + 3, c.right - 3, c.bottom - 3}, kRadius - 2, p.hover, p.hoverAlpha);
    const float tx = c.left + 20;
    float tr = (it.control.right > 0 && it.kind != Kind::Form ? it.control.left : c.right) - 16;
    // Clear of the label left of the control: 開啟／關閉 of a switch, a slider's value.
    if (it.kind == Kind::Toggle) tr -= Measure(L"開啟", bodyFmt_) + 16;
    if (it.kind == Kind::Slider && it.get) tr -= Measure(std::to_wstring(it.max) + it.unit, bodyFmt_) + 18;
    if (it.kind == Kind::Swatches) tr -= Measure(L"和候選字視窗相同", smallFmt_) + 16;
    if (it.kind == Kind::Preview) {
      text(L"預覽", headerFmt_, {tx, c.top + 10, c.right - 20, c.top + 10 + lineBody}, p.text);
      const float sw = previewW_, sh = previewH_;
      const float avail = (c.right - c.left) - 48;
      const float scale = sw > avail && sw > 0 ? avail / sw : 1.0f;
      // A backdrop like a desktop behind the window: the accent fading into the card.
      const Rect desk = {c.left + 12, c.top + 16 + lineBody, c.right - 12, c.bottom - 12};
      ID2D1GradientStopCollection* stops = nullptr;
      const D2D1_GRADIENT_STOP gs[2] = {{0.0f, Color(p.accent, p.highContrast ? 0.0f : 0.22f)},
                                        {1.0f, Color(p.accent, p.highContrast ? 0.0f : 0.04f)}};
      ID2D1LinearGradientBrush* grad = nullptr;
      if (SUCCEEDED(rt->CreateGradientStopCollection(gs, 2, &stops)) &&
          SUCCEEDED(rt->CreateLinearGradientBrush(
              D2D1::LinearGradientBrushProperties(D2D1::Point2F(desk.left, desk.top), D2D1::Point2F(desk.right, desk.bottom)),
              stops, &grad))) {
        rt->FillRoundedRectangle(D2D1::RoundedRect(R(desk), kRadius - 2, kRadius - 2), grad);
      }
      if (grad) grad->Release();
      if (stops) stops->Release();
      // The sample, centred on the backdrop, with a soft shadow.
      const float ox = std::round(desk.left + ((desk.right - desk.left) - sw * scale) / 2);
      const float oy = std::round(desk.top + 16);
      for (int k = 3; k >= 1; --k)
        round({ox - k, oy - k + 3, ox + sw * scale + k, oy + sh * scale + k + 3}, 8.0f + k, RGB(0, 0, 0), 0.05f);
      D2D1_MATRIX_3X2_F cur;
      rt->GetTransform(&cur);
      rt->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) * D2D1::Matrix3x2F::Translation(ox, oy) * cur);
      sample_->DrawSample(rt, SampleList(s_), 0, 0, nullptr, nullptr);
      rt->SetTransform(cur);
      continue;
    }
    if (it.kind == Kind::Search) {
      text(L"\xE721", iconFmt_, {c.left + 14, c.top, c.left + 44, c.bottom}, p.sub);  // magnifier
      round(it.edit1, 4, p.control, p.controlA);
      outline(it.edit1, 4, p.controlBorder, p.controlBorderA);
      continue;
    }
    if (it.kind == Kind::Help) {
      const float top = c.top + 14;
      if (!it.tag.empty()) {
        const float tw = Measure(it.tag, smallFmt_) + 16;
        const Rect tagBox = {c.right - 20 - tw, top + 2, c.right - 20, top + lineBody - 2};
        round(tagBox, 4, p.accent, 0.12f);
        centered(it.tag, smallFmt_, tagBox, p.text);
      }
      text(it.title, headerFmt_, {tx, top, c.right - 20, top + lineBody}, p.text);
      brush->SetColor(Color(p.text, 0.88f));
      rt->DrawText(it.desc.c_str(), static_cast<UINT32>(it.desc.size()), wrapFmt_,
                   D2D1::RectF(tx, top + lineBody + 6, c.right - 20, c.bottom), brush,
                   static_cast<D2D1_DRAW_TEXT_OPTIONS>(0x4 /*colour font*/));
      continue;
    }
    if (it.kind == Kind::Info) {
      text(it.title, bodyFmt_, {tx, c.top + 12, c.right - 20, c.top + 12 + lineBody}, p.text);
      brush->SetColor(Color(p.sub, 1.0f));
      rt->DrawText(it.desc.c_str(), static_cast<UINT32>(it.desc.size()), wrapFmt_,
                   D2D1::RectF(tx, c.top + 12 + lineBody, c.right - 20, c.bottom), brush,
                   static_cast<D2D1_DRAW_TEXT_OPTIONS>(0x4 /*colour font*/));
      continue;
    }
    if (it.desc.empty()) {
      text(it.title, bodyFmt_, {tx, c.top, tr, c.bottom}, p.text);
    } else {
      const float top = it.kind == Kind::Form ? c.top + 12 : (c.top + c.bottom - lineBody - lineSmall) / 2;
      text(it.title, bodyFmt_, {tx, top, tr, top + lineBody}, p.text);
      text(it.desc, smallFmt_, {tx, top + lineBody, tr, top + lineBody + lineSmall}, p.sub);
    }
    const Rect& k = it.control;
    const bool hot = static_cast<int>(i) == hoverItem_;
    switch (it.kind) {
      case Kind::Toggle: {
        const bool on = s_.*(it.flag);
        const float lw = Measure(on ? L"開啟" : L"關閉", bodyFmt_);
        text(on ? L"開啟" : L"關閉", bodyFmt_, {k.left - 12 - lw - 4, k.top - 8, k.left - 12, k.bottom + 8}, p.text);
        const float cy = (k.top + k.bottom) / 2;
        const float move = static_cast<int>(i) == toggleItem_ ? EaseOut(Progress(toggleStart_, kToggleMs)) : 1.0f;
        if (move < 1) {  // sliding: the track fills in, the knob moves across
          const float t = on ? move : 1 - move;
          round(k, kToggleH / 2, p.accent, t);
          outline(k, kToggleH / 2, p.sub, 1 - t);
          const COLORREF knob = Mix(p.sub, p.onAccent, t);
          brush->SetColor(Color(knob));
          const float kx = (k.left + 10) + ((k.right - 10) - (k.left + 10)) * t;
          rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, cy), 5.0f + t, 5.0f + t), brush);
        } else if (on) {
          round(k, kToggleH / 2, p.accent);
          brush->SetColor(Color(p.onAccent));
          rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(k.right - 10, cy), hot ? 7.0f : 6.0f, hot ? 7.0f : 6.0f), brush);
        } else {
          if (hot) round(k, kToggleH / 2, p.hover, p.hoverAlpha);
          outline(k, kToggleH / 2, p.sub);
          brush->SetColor(Color(p.sub));
          rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(k.left + 10, cy), hot ? 6.0f : 5.0f, hot ? 6.0f : 5.0f), brush);
        }
        break;
      }
      case Kind::Slider: {
        const int v = it.get ? it.get(s_) : it.min;
        const float t = it.max > it.min ? std::clamp(static_cast<float>(v - it.min) / (it.max - it.min), 0.0f, 1.0f) : 0.0f;
        const float cy = (k.top + k.bottom) / 2, x = k.left + (k.right - k.left) * t;
        // the value, right-aligned before the track
        const std::wstring label = std::to_wstring(v) + it.unit;
        bodyFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        text(label, bodyFmt_, {k.left - 120 * ts_, k.top - 8, k.left - 18, k.bottom + 8}, p.text);
        bodyFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        round({k.left, cy - 2, k.right, cy + 2}, 2, p.sub, 0.35f);
        round({k.left, cy - 2, x, cy + 2}, 2, p.accent);
        // step marks for short scales
        const int steps = it.step > 0 ? (it.max - it.min) / it.step : 0;
        if (steps > 0 && steps <= 16) {
          for (int s2 = 0; s2 <= steps; ++s2) {
            const float mx = k.left + (k.right - k.left) * s2 / steps;
            round({mx - 0.75f, cy + 7, mx + 0.75f, cy + 11}, 0.75f, p.sub, 0.5f);
          }
        }
        const bool dragging = dragItem_ == static_cast<int>(i);
        brush->SetColor(Color(p.control));
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, cy), 10, 10), brush);
        brush->SetColor(Color(p.controlBorder, std::max(p.controlBorderA, 0.6f)));
        rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(x, cy), 10, 10), brush, 1.0f);
        brush->SetColor(Color(p.accent));
        const float r2 = dragging ? 5.0f : hot ? 7.0f : 6.0f;
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, cy), r2, r2), brush);
        break;
      }
      case Kind::Swatches: {
        const int sel = it.get ? it.get(s_) : -1;
        const float d = k.bottom - k.top, gap = 8;
        for (size_t j = 0; j < it.swatches.size(); ++j) {
          const int code = it.swatches[j];
          const float cx = k.left + (d + gap) * static_cast<float>(j) + d / 2, cy = (k.top + k.bottom) / 2;
          const COLORREF sc = SwatchColor(it, code);
          const bool chosen = static_cast<int>(j) == sel, over = hot && hoverSwatch_ == static_cast<int>(j);
          const float r0 = d / 2 - (chosen ? 3.0f : over ? 0.5f : 1.5f);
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
            text(L"\xE71B", iconSmallFmt_, {cx - d / 2, cy - d / 2, cx + d / 2, cy + d / 2}, mark);
          } else if (code == kSwatchWindows) {  // Windows' own accent: a small dot
            brush->SetColor(Color(mark, 0.85f));
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 2.5f, 2.5f), brush);
          }
          if (chosen) {  // a ring around the chosen colour
            brush->SetColor(Color(p.text));
            rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), d / 2 + 0.5f, d / 2 + 0.5f), brush, 2.0f);
          }
        }
        // the chosen colour's name, before the swatches
        if (sel >= 0 && sel < static_cast<int>(it.swatches.size())) {
          smallFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
          text(SwatchName(it.swatches[sel]), smallFmt_, {k.left - 160 * ts_, k.top - 6, k.left - 12, k.bottom + 6}, p.sub);
          smallFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        }
        break;
      }
      case Kind::Choice: {
        round(k, 4, p.control, p.controlA);
        if (hot) round(k, 4, p.hover, p.hoverAlpha);
        outline(k, 4, p.controlBorder, p.controlBorderA);
        const int sel = it.get ? it.get(s_) : 0;
        const std::wstring value = sel >= 0 && sel < static_cast<int>(it.options.size()) ? it.options[sel] : L"";
        text(value, bodyFmt_, {k.left + 12, k.top, k.right - 32, k.bottom}, p.text);
        text(L"\xE70D", iconSmallFmt_, {k.right - 30, k.top, k.right - 8, k.bottom}, p.sub);  // chevron down
        break;
      }
      case Kind::Form: {
        // frames for the two edit boxes (the boxes themselves are child windows)
        for (const Rect* e : {&it.edit1, &it.edit2}) {
          round(*e, 4, p.control, p.controlA);
          outline(*e, 4, p.controlBorder, p.controlBorderA);
        }
        [[fallthrough]];
      }
      case Kind::Button: {
        const bool primary = it.kind == Kind::Form;
        round(k, 4, primary ? p.accent : p.control, primary ? 1.0f : p.controlA);
        if (hot) round(k, 4, primary ? p.onAccent : p.hover, primary ? 0.12f : p.hoverAlpha * 1.5f);
        if (!primary) outline(k, 4, p.controlBorder, p.controlBorderA);
        centered(it.button, bodyFmt_, k, primary ? p.onAccent : it.danger ? p.danger : p.text);
        break;
      }
      default:
        break;
    }
    if (focused == static_cast<int>(i)) {
      const Rect f = {k.left - 3, k.top - 3, k.right + 3, k.bottom + 3};
      outline(f, it.kind == Kind::Toggle ? kToggleH / 2 + 3 : 7, p.text, 1, 2);
    }
  }
  rt->SetTransform(base);
  if (fade) {
    rt->PopLayer();
    fade->Release();
  }
  rt->PopAxisAlignedClip();

  // ---- scroll bar
  const float total = ContentHeight();
  if (total > h_ + 1) {
    const float track = h_ - 16, thumb = std::max(32.0f, track * h_ / total);
    const float ty = 8 + (track - thumb) * (scroll_ / (total - h_));
    round({w_ - 8, ty, w_ - 4, ty + thumb}, 2, p.sub, 0.6f);
  }
  brush->Release();
}

bool SettingsUI::SliderAt(int index, float x) {
  auto& items = pages_[page_].items;
  if (index < 0 || index >= static_cast<int>(items.size()) || items[index].kind != Kind::Slider) return false;
  Item& it = items[index];
  const Rect& k = it.control;
  const float t = k.right > k.left ? std::clamp((x - k.left) / (k.right - k.left), 0.0f, 1.0f) : 0.0f;
  const int step = std::max(1, it.step);
  const int v = std::clamp(it.min + static_cast<int>(std::lround(t * (it.max - it.min) / step)) * step, it.min, it.max);
  if (!it.get || !it.set || it.get(s_) == v) return false;
  it.set(s_, v);
  // The preview above may grow or shrink (font size): scroll so the slider stays under the mouse.
  const float before = it.control.top;
  Layout();
  scroll_ += pages_[page_].items[index].control.top - before;
  ClampScroll();
  return true;
}

bool SettingsUI::StepSlider(int index, int dir) {
  auto& items = pages_[page_].items;
  if (index < 0 || index >= static_cast<int>(items.size()) || items[index].kind != Kind::Slider) return false;
  Item& it = items[index];
  if (!it.get || !it.set) return false;
  const int v = std::clamp(it.get(s_) + dir * std::max(1, it.step), it.min, it.max);
  if (v == it.get(s_)) return false;
  it.set(s_, v);
  const float before = it.control.top;
  Layout();
  scroll_ += pages_[page_].items[index].control.top - before;  // the slider keeps its place
  ClampScroll();
  return true;
}

bool SettingsUI::MouseDown(float x, float y) {
  keyboardFocus_ = false;
  MouseMove(x, y);
  if (hoverItem_ < 0 || pages_[page_].items[hoverItem_].kind != Kind::Slider) return false;
  dragItem_ = hoverItem_;
  SliderAt(dragItem_, x);
  return true;
}

bool SettingsUI::MouseMove(float x, float y) {
  if (dragItem_ >= 0) {  // dragging a slider: only repaint when value actually changed
    return SliderAt(dragItem_, x);
  }
  int nav = -1, item = -1, swatch = -1;
  if (x < navW_) {
    const int i = static_cast<int>((y - navTop_) / navItemH_);
    if (y >= navTop_ && i >= 0 && i < PageCount()) nav = i;
  } else {
    const float cy = y + scroll_;
    const auto& items = pages_[page_].items;
    for (size_t i = 0; i < items.size(); ++i) {
      const Item& it = items[i];
      if (it.kind == Kind::Header || it.kind == Kind::Info || it.kind == Kind::Preview || it.kind == Kind::Search ||
          it.kind == Kind::Help)
        continue;
      const bool onControl = it.kind == Kind::Button || it.kind == Kind::Form;
      if (it.kind == Kind::Slider) {
        const Rect& k = it.control;
        if (x >= k.left - 12 && x < k.right + 12 && cy >= k.top - 8 && cy < k.bottom + 8) item = static_cast<int>(i);
        continue;
      }
      if (it.kind == Kind::Swatches) {
        const int sw = SwatchAt(it, x, cy);
        if (sw >= 0) {
          item = static_cast<int>(i);
          swatch = sw;
        }
        continue;
      }
      if (onControl ? it.control.Contains(x, cy) : it.card.Contains(x, cy)) item = static_cast<int>(i);
    }
  }
  if (nav == hoverNav_ && item == hoverItem_ && swatch == hoverSwatch_) return false;
  hoverNav_ = nav;
  hoverItem_ = item;
  hoverSwatch_ = swatch;
  return true;
}

bool SettingsUI::MouseLeave() {
  if (hoverNav_ < 0 && hoverItem_ < 0) return false;
  hoverNav_ = hoverItem_ = -1;
  return true;
}

bool SettingsUI::Wheel(int delta) {
  const float old = scroll_;
  scroll_ -= delta / 120.0f * 56 * ts_;
  ClampScroll();
  return scroll_ != old;
}

SettingsUI::Action SettingsUI::Click(float x, float y) {
  if (dragItem_ >= 0) {  // a slider was dragged: save the value it ended at
    dragItem_ = -1;
    MouseMove(x, y);
    return Action::Changed;
  }
  keyboardFocus_ = false;
  MouseMove(x, y);
  if (hoverNav_ >= 0) {
    if (hoverNav_ != page_) {
      SetPage(hoverNav_);
      MouseMove(x, y);
    }
    return Action::None;
  }
  if (hoverItem_ >= 0 && pages_[page_].items[hoverItem_].kind == Kind::Swatches) return PickSwatch(hoverItem_, hoverSwatch_);
  return hoverItem_ >= 0 ? Activate(hoverItem_) : Action::None;
}

SettingsUI::Action SettingsUI::Activate(int index) {
  auto& items = pages_[page_].items;
  if (index < 0 || index >= static_cast<int>(items.size())) return Action::None;
  Item& it = items[index];
  actionData_ = it.data;
  switch (it.kind) {
    case Kind::Toggle:
      s_.*(it.flag) = !(s_.*(it.flag));
      if (AnimationsOn()) {  // the knob slides over
        toggleItem_ = index;
        toggleStart_ = NowMs();
      }
      Layout();
      return Action::Changed;
    case Kind::Swatches:  // Enter on the custom colour opens the colour dialog
      return it.get ? PickSwatch(index, it.get(s_)) : Action::None;
    case Kind::Choice:
      choiceItem_ = index;
      return Action::Choose;
    case Kind::Button:
    case Kind::Form:
      return it.action;
    default:
      return Action::None;
  }
}

std::vector<std::wstring> SettingsUI::ChoiceOptions() const {
  const auto& items = pages_[page_].items;
  return choiceItem_ >= 0 ? items[choiceItem_].options : std::vector<std::wstring>();
}

int SettingsUI::ChoiceSelected() const {
  const auto& items = pages_[page_].items;
  return choiceItem_ >= 0 && items[choiceItem_].get ? items[choiceItem_].get(s_) : -1;
}

SettingsUI::Rect SettingsUI::ChoiceRect() const {
  if (choiceItem_ < 0) return {};
  Rect r = pages_[page_].items[choiceItem_].control;
  r.top -= scroll_;
  r.bottom -= scroll_;
  return r;
}

void SettingsUI::SetChoice(int index) {
  auto& items = pages_[page_].items;
  if (choiceItem_ < 0 || index < 0 || index >= static_cast<int>(items[choiceItem_].options.size())) return;
  items[choiceItem_].set(s_, index);
  Layout();
  ClampScroll();
}

bool SettingsUI::ItemFocusable(const Item& it) const {
  return it.kind == Kind::Toggle || it.kind == Kind::Choice || it.kind == Kind::Slider || it.kind == Kind::Swatches ||
         it.kind == Kind::Button || it.kind == Kind::Form;
}

std::vector<int> SettingsUI::Focusables() const {
  std::vector<int> f;
  for (int i = 0; i < PageCount(); ++i) f.push_back(-1 - i);
  const auto& items = pages_[page_].items;
  for (size_t i = 0; i < items.size(); ++i)
    if (ItemFocusable(items[i])) f.push_back(static_cast<int>(i));
  return f;
}

void SettingsUI::ScrollIntoView(int item) {
  if (item < 0) return;
  const Rect& c = pages_[page_].items[item].card;
  if (c.top - 12 < scroll_) scroll_ = c.top - 12;
  if (c.bottom + 12 > scroll_ + h_) scroll_ = c.bottom + 12 - h_;
  ClampScroll();
}

SettingsUI::Action SettingsUI::Key(WPARAM vk, bool shift) {
  std::vector<int> f = Focusables();
  const int n = static_cast<int>(f.size());
  if (!keyboardFocus_) {
    keyboardFocus_ = true;
    focus_ = page_;  // start at the current navigation entry
    if (vk == VK_TAB || vk == VK_UP || vk == VK_DOWN) return Action::None;  // first key only shows the focus
  }
  focus_ = std::clamp(focus_, 0, n - 1);
  const int cur = f[focus_];
  switch (vk) {
    case VK_TAB:
      focus_ = (focus_ + (shift ? n - 1 : 1)) % n;
      ScrollIntoView(f[focus_]);
      return Action::None;
    case VK_UP:
    case VK_DOWN: {
      const int d = vk == VK_DOWN ? 1 : -1;
      if (cur < 0) {  // navigation: switch pages
        const int page = (-1 - cur + d + PageCount()) % PageCount();
        SetPage(page);
        focus_ = page;
      } else {
        const int first = PageCount();
        const int next = focus_ + d;
        if (next >= first && next < n) focus_ = next;
        ScrollIntoView(f[focus_]);
      }
      return Action::None;
    }
    case VK_LEFT:
    case VK_RIGHT:
      if (cur >= 0 && StepSlider(cur, vk == VK_RIGHT ? 1 : -1)) return Action::Changed;
      if (cur >= 0 && pages_[page_].items[cur].kind == Kind::Swatches) {
        Item& it = pages_[page_].items[cur];
        const int n2 = static_cast<int>(it.swatches.size());
        const int next = std::clamp((it.get ? it.get(s_) : 0) + (vk == VK_RIGHT ? 1 : -1), 0, n2 - 1);
        if (it.swatches[next] != kSwatchCustom && it.set && next != it.get(s_)) {  // (Enter picks a custom colour)
          it.set(s_, next);
          Layout();
          return Action::Changed;
        }
      }
      return Action::None;
    case VK_SPACE:
    case VK_RETURN:
      if (cur < 0) {
        SetPage(-1 - cur);
        return Action::None;
      }
      return Activate(cur);
    case VK_PRIOR:
    case VK_NEXT:
      Wheel(vk == VK_PRIOR ? 360 : -360);
      return Action::None;
    case VK_HOME:
      scroll_ = 0;
      return Action::None;
    case VK_END:
      scroll_ = 1e9f;
      ClampScroll();
      return Action::None;
  }
  return Action::None;
}
