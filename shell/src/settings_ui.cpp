#include "settings_ui.h"

#include <d2d1.h>
#include <dwrite.h>

#include <algorithm>
#include <cmath>

#include "candidate_window.h"

namespace {
const wchar_t kFont[] = L"Microsoft JhengHei UI";

// Geometry, in DIPs.
constexpr float kNavW = 248;       // navigation pane
constexpr float kNavItemH = 40;
constexpr float kNavTop = 72;
constexpr float kMarginL = 28;     // navigation -> cards
constexpr float kMarginR = 36;
constexpr float kItemsTop = 84;    // first card, below the page title
constexpr float kCardGap = 4;
constexpr float kHeaderH = 44;     // section header (incl. space above it)
constexpr float kToggleW = 40, kToggleH = 20;
constexpr float kControlH = 32;
constexpr float kChoiceW = 220;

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

D2D1_RECT_F R(const SettingsUI::Rect& r) { return D2D1::RectF(r.left, r.top, r.right, r.bottom); }

// The sample shown in the candidate window preview.
CandidateList SampleList() {
  CandidateList l;
  l.rows = {{L"1", L"這個"}, {L"2", L"這各"}, {L"3", L"個"}, {L"4", L"各"}, {L"5", L"😀"}, {L"6", L"iPhone"}};
  l.infos = {1 | 0x100, 1, 2 | 0x200, 2, 3, 4};
  l.selected = 0;
  l.page = 0;
  l.pages = 3;
  l.reading = L"ㄓㄜˋ ㄍㄜˋ";
  return l;
}
}  // namespace

struct SettingsUI::Palette {
  COLORREF bg, card, cardBorder, text, sub, accent, onAccent, control, controlBorder, danger, hover;
  float hoverAlpha, selectAlpha;
  bool highContrast;
};

SettingsUI::SettingsUI() : sample_(std::make_unique<CandidateWindow>()) { s_ = LoadSettings(); }

SettingsUI::~SettingsUI() {
  Release(titleFmt_);
  Release(appFmt_);
  Release(bodyFmt_);
  Release(smallFmt_);
  Release(headerFmt_);
  Release(iconFmt_);
  Release(iconSmallFmt_);
  Release(dwrite_);
}

bool SettingsUI::Init() {
  using DWCreate = HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
  auto create = reinterpret_cast<DWCreate>(reinterpret_cast<void*>(GetProcAddress(SystemLib(L"dwrite.dll"), "DWriteCreateFactory")));
  if (!create || FAILED(create(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dwrite_))))
    return false;
  // Icons: Segoe Fluent Icons (Windows 11), else Segoe MDL2 Assets (Windows 10); same code points.
  const wchar_t* iconFont = L"Segoe MDL2 Assets";
  IDWriteFontCollection* fonts = nullptr;
  if (SUCCEEDED(dwrite_->GetSystemFontCollection(&fonts, FALSE))) {
    UINT32 index = 0;
    BOOL exists = FALSE;
    if (SUCCEEDED(fonts->FindFamilyName(L"Segoe Fluent Icons", &index, &exists)) && exists) iconFont = L"Segoe Fluent Icons";
    fonts->Release();
  }
  auto make = [this](const wchar_t* family, float size, DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT align,
                     IDWriteTextFormat** out) {
    if (FAILED(dwrite_->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                         size, L"zh-TW", out)))
      return false;
    (*out)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    (*out)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    (*out)->SetTextAlignment(align);
    return true;
  };
  const auto L = DWRITE_TEXT_ALIGNMENT_LEADING, C = DWRITE_TEXT_ALIGNMENT_CENTER;
  if (!make(kFont, 28, DWRITE_FONT_WEIGHT_SEMI_BOLD, L, &titleFmt_) ||
      !make(kFont, 14, DWRITE_FONT_WEIGHT_SEMI_BOLD, L, &appFmt_) ||
      !make(kFont, 14, DWRITE_FONT_WEIGHT_NORMAL, L, &bodyFmt_) ||
      !make(kFont, 12, DWRITE_FONT_WEIGHT_NORMAL, L, &smallFmt_) ||
      !make(kFont, 14, DWRITE_FONT_WEIGHT_SEMI_BOLD, L, &headerFmt_) ||
      !make(iconFont, 16, DWRITE_FONT_WEIGHT_NORMAL, C, &iconFmt_) ||
      !make(iconFont, 11, DWRITE_FONT_WEIGHT_NORMAL, C, &iconSmallFmt_))
    return false;
  BuildPages();
  Layout();
  return true;
}

void SettingsUI::SetAboutInfo(std::wstring version, std::wstring model, std::wstring userDir) {
  version_ = std::move(version);
  model_ = std::move(model);
  userDir_ = std::move(userDir);
  BuildPages();
  Layout();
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
  page_ = page;
  scroll_ = 0;
  hoverItem_ = -1;
  choiceItem_ = -1;
  Layout();
}

bool SettingsUI::Dark() const {
  if (HighContrast() && s_.theme == 0) return false;
  if (s_.theme == 1) return false;
  if (s_.theme == 2) return true;
  return UserDword(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", 1) == 0;
}

SettingsUI::Palette SettingsUI::Colors() const {
  if (s_.theme == 0 && HighContrast()) {
    const COLORREF win = GetSysColor(COLOR_WINDOW), text = GetSysColor(COLOR_WINDOWTEXT), hl = GetSysColor(COLOR_HIGHLIGHT);
    return {win, win, text, text, text, hl, GetSysColor(COLOR_HIGHLIGHTTEXT), win, text, text, hl, 0.3f, 0.5f, true};
  }
  const COLORREF accent = UserDword(L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", 0xFFC06700) & 0x00FFFFFF;
  if (Dark()) {
    return {RGB(32, 32, 32),   RGB(43, 43, 43),   RGB(29, 29, 29),    RGB(255, 255, 255),
            RGB(200, 200, 200), Mix(accent, RGB(255, 255, 255), 0.35f), RGB(0, 0, 0),
            RGB(55, 55, 55),   RGB(70, 70, 70),   RGB(255, 153, 164), RGB(255, 255, 255), 0.05f, 0.08f, false};
  }
  return {RGB(243, 243, 243), RGB(251, 251, 251), RGB(229, 229, 229), RGB(27, 27, 27),
          RGB(96, 96, 96),    accent,             RGB(255, 255, 255),
          RGB(254, 254, 254), RGB(208, 208, 208), RGB(196, 43, 28),   RGB(0, 0, 0), 0.04f, 0.06f, false};
}

void SettingsUI::BuildPages() {
  pages_.clear();
  auto header = [](const wchar_t* t) {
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
  auto button = [](const wchar_t* t, std::wstring d, const wchar_t* label, Action a, bool danger = false) {
    Item it{Kind::Button};
    it.title = t;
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
  const std::vector<std::wstring> perPage = {L"3", L"4", L"5", L"6", L"7", L"8", L"9", L"10"};
  const std::vector<std::wstring> sizes = {L"12", L"14", L"16", L"18", L"20", L"24", L"28"};

  pages_.push_back({L"\xE713", L"一般",
                    {header(L"選字"),
                     choice(L"選字鍵", L"選擇候選字用的按鍵", keys,
                            [keys, indexOf](const ZhuinSettings& s) { return indexOf(keys, s.selectKeys); },
                            [keys](ZhuinSettings& s, int i) {
                              s.selectKeys = keys[i];
                              s.perPage = std::min<int>(s.perPage, static_cast<int>(s.selectKeys.size()));
                            }),
                     choice(L"每頁候選字數", L"一頁顯示幾個候選字", perPage,
                            [perPage, indexOf](const ZhuinSettings& s) { return indexOf(perPage, std::to_wstring(s.perPage)); },
                            [perPage](ZhuinSettings& s, int i) {
                              s.perPage = std::min<int>(_wtoi(perPage[i].c_str()), static_cast<int>(s.selectKeys.size()));
                            }),
                     header(L"輸入模式"),
                     toggle(L"預設為中文模式", L"開啟新視窗時使用中文輸入；單按 Shift 切換中英", &ZhuinSettings::startChinese),
                     toggle(L"中文模式預設全形", L"標點與符號使用全形；Shift＋空白 切換", &ZhuinSettings::startFullWidth),
                     toggle(L"英數模式預設全形", L"英數模式下每個字元都輸入全形", &ZhuinSettings::startFullWidthEnglish),
                     header(L"鍵盤"),
                     button(L"加入鍵盤清單", L"把「注音 (Zhuin)」加入中文（臺灣）的鍵盤清單", L"加入", Action::AddKeyboard),
                     button(L"設為預設輸入法", L"等同 Windows 設定中的「覆寫預設輸入法」", L"設為預設", Action::MakeDefault),
                     button(L"還原預設值", L"所有設定回到初始值（自訂詞彙與學習紀錄不受影響）", L"還原", Action::ResetDefaults)}});

  pages_.push_back(
      {L"\xE8FF", L"候選字視窗",
       {Item{Kind::Preview},
        choice(L"排列方式", L"候選字一列一個，或排成一橫列", {L"直式", L"橫式"},
               [](const ZhuinSettings& s) { return s.layout; }, [](ZhuinSettings& s, int i) { s.layout = i; }),
        choice(L"外觀", L"也套用到這個設定視窗", {L"跟隨 Windows", L"淺色", L"深色"},
               [](const ZhuinSettings& s) { return s.theme; }, [](ZhuinSettings& s, int i) { s.theme = i; }),
        choice(L"字型大小", L"候選字的字級（點）", sizes,
               [sizes, indexOf](const ZhuinSettings& s) { return indexOf(sizes, std::to_wstring(s.fontSize)); },
               [sizes](ZhuinSettings& s, int i) { s.fontSize = _wtoi(sizes[i].c_str()); }),
        toggle(L"顯示讀音", L"清單上方顯示正在改的詞的讀音，例如 ㄍㄜˋ", &ZhuinSettings::showReading),
        toggle(L"分組分隔線", L"詞、單字、Emoji、英文、數字之間加分隔線", &ZhuinSettings::groups),
        toggle(L"標示來源", L"自訂詞標「自訂」，選過的詞加小圓點", &ZhuinSettings::markers),
        toggle(L"放大字形", L"滑鼠停在候選字上時，旁邊放大顯示", &ZhuinSettings::zoom),
        info(L"操作提示", L"Tab 展開成表格　滾輪或 ‹ › 翻頁\n右鍵點候選字：選用、加入自訂詞彙、清除學習紀錄、複製")}});

  pages_.push_back({L"\xEA80", L"智慧輸入",
                    {toggle(L"中英混打", L"拼不成注音的字母自動變成英文，例如 iPhone、hello", &ZhuinSettings::mixedEnglish),
                     toggle(L"數字鍵自動判斷", L"2025、單按 3、5＋Enter 等輸出數字", &ZhuinSettings::numbers),
                     toggle(L"輕聲字可用本調輸入", L"「這個」打成 ㄓㄜˋ ㄍㄜˋ 也能選對", &ZhuinSettings::lightTone),
                     toggle(L"聯想詞", L"送出後列出常接在後面的詞，用 Shift＋選字鍵選取", &ZhuinSettings::assoc),
                     toggle(L"Emoji 候選", L"候選清單中出現相關的 Emoji", &ZhuinSettings::emoji)}});

  pages_.push_back({L"\xE8C1", L"標點與全形",
                    {toggle(L"使用中文標點", L"Ctrl＋符號鍵輸入中文標點（華碩智慧輸入法風格）", &ZhuinSettings::chinesePunct),
                     toggle(L"輸入標點時一併送出", L"打標點時，把組字區的字一起送出", &ZhuinSettings::commitOnPunct),
                     info(L"快速鍵", L"Ctrl＋[ ／ Ctrl＋]：括號與標點清單　` ：符號選單\nShift＋空白：切換全形／半形　單按 Shift：切換中英")}});

  pages_.push_back({L"\xE8F1", L"詞彙與學習",
                    {toggle(L"根據選字調整候選順序", L"記住你選過的字詞，下次優先顯示", &ZhuinSettings::learn),
                     button(L"自訂詞彙", L"以記事本編輯 user_words.tsv（一行一個詞，可加注音）", L"編輯", Action::EditWords),
                     button(L"使用者資料夾", userDir_.empty() ? L"%APPDATA%\\Zhuin" : userDir_, L"開啟", Action::OpenFolder)}});

  pages_.push_back({L"\xE946", L"關於",
                    {info(L"Zhuin 注音輸入法", version_.empty() ? L"版本資訊無法取得" : version_),
                     info(L"語言模型", model_.empty() ? L"找不到 model.bin" : model_),
                     button(L"下載頁面", L"到 GitHub Releases 取得最新版本", L"開啟", Action::OpenReleases),
                     button(L"解除安裝 Zhuin", L"自訂詞彙與學習紀錄會保留在使用者資料夾", L"解除安裝…", Action::Uninstall, true)}});
  if (page_ >= PageCount()) page_ = 0;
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

void SettingsUI::Layout() {
  if (pages_.empty()) return;
  const float x0 = kNavW + kMarginL, x1 = std::max(x0 + 320, w_ - kMarginR);
  float y = kItemsTop;
  auto& items = pages_[page_].items;
  for (size_t i = 0; i < items.size(); ++i) {
    Item& it = items[i];
    if (it.kind == Kind::Header) {
      const float top = i == 0 ? y : y + 16;
      it.card = {x0, top, x1, top + 28};
      y = it.card.bottom + 4;
      continue;
    }
    float h = it.desc.empty() ? 52 : 68;
    if (it.kind == Kind::Info) {
      const int lines = 1 + static_cast<int>(std::count(it.desc.begin(), it.desc.end(), L'\n'));
      h = 44 + 20.0f * lines;
    }
    if (it.kind == Kind::Preview) {
      CandidateWindow::Style st;
      st.horizontal = s_.layout == 1;
      st.showReading = s_.showReading;
      st.groups = s_.groups;
      st.markers = s_.markers;
      st.theme = s_.theme == 1 ? CandidateWindow::Theme::Light
                 : s_.theme == 2 ? CandidateWindow::Theme::Dark
                                 : CandidateWindow::Theme::Auto;
      sample_->SetStyle(st);
      sample_->SetFontSize(s_.fontSize);
      float sw = 0, sh = 0;
      sample_->DrawSample(nullptr, SampleList(), 0, 0, &sw, &sh);
      const float avail = (x1 - x0) - 48;
      const float scale = sw > avail && sw > 0 ? avail / sw : 1.0f;
      h = sh * scale + 72;  // a caption above the sample
    }
    it.card = {x0, y, x1, y + h};
    const float cy = y + h / 2;
    switch (it.kind) {
      case Kind::Toggle:
        it.control = {x1 - 20 - kToggleW, cy - kToggleH / 2, x1 - 20, cy + kToggleH / 2};
        break;
      case Kind::Choice:
        it.control = {x1 - 20 - kChoiceW, cy - kControlH / 2, x1 - 20, cy + kControlH / 2};
        break;
      case Kind::Button: {
        const float bw = std::max(96.0f, Measure(it.button, bodyFmt_) + 40);
        it.control = {x1 - 20 - bw, cy - kControlH / 2, x1 - 20, cy + kControlH / 2};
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
  return items.empty() ? kItemsTop : items.back().card.bottom + 32;
}

void SettingsUI::ClampScroll() { scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, ContentHeight() - h_)); }

void SettingsUI::Draw(ID2D1RenderTarget* rt) {
  const Palette p = Colors();
  rt->Clear(Color(p.bg));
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
  auto outline = [&](Rect r, float rad, COLORREF c, float width = 1.0f) {
    brush->SetColor(Color(c));
    rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f), rad, rad),
                             brush, width);
  };
  const std::vector<int> focus = Focusables();
  const int focused = keyboardFocus_ && focus_ >= 0 && focus_ < static_cast<int>(focus.size()) ? focus[focus_] : -1000;

  // ---- navigation pane
  round({20, 22, 44, 46}, 5, p.accent);
  appFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
  text(L"注", appFmt_, {20, 22, 44, 46}, p.onAccent);
  appFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
  text(L"Zhuin 注音輸入法", appFmt_, {56, 18, kNavW, 50}, p.text);
  for (int i = 0; i < PageCount(); ++i) {
    const Rect r = {8, kNavTop + kNavItemH * i, kNavW - 8, kNavTop + kNavItemH * i + kNavItemH - 4};
    if (i == page_) round(r, 5, p.hover, p.selectAlpha);
    else if (i == hoverNav_) round(r, 5, p.hover, p.hoverAlpha);
    if (i == page_) round({r.left, (r.top + r.bottom) / 2 - 8, r.left + 3, (r.top + r.bottom) / 2 + 8}, 1.5f, p.accent);
    text(pages_[i].icon, iconFmt_, {r.left + 10, r.top, r.left + 34, r.bottom}, p.text);
    text(pages_[i].name, bodyFmt_, {r.left + 44, r.top, r.right - 8, r.bottom}, p.text);
    if (focused == -1 - i) outline(r, 6, p.text, 2);
  }

  // ---- page
  rt->PushAxisAlignedClip(D2D1::RectF(kNavW, 0, w_, h_), D2D1_ANTIALIAS_MODE_ALIASED);
  D2D1_MATRIX_3X2_F base;
  rt->GetTransform(&base);
  rt->SetTransform(D2D1::Matrix3x2F::Translation(0, -scroll_) * base);
  const float x0 = kNavW + kMarginL;
  text(pages_[page_].name, titleFmt_, {x0, 20, w_ - kMarginR, 68}, p.text);
  const auto& items = pages_[page_].items;
  for (size_t i = 0; i < items.size(); ++i) {
    const Item& it = items[i];
    const Rect& c = it.card;
    if (it.kind == Kind::Header) {
      text(it.title, headerFmt_, c, p.text);
      continue;
    }
    round(c, 6, p.card);
    outline(c, 6, p.cardBorder);
    const bool clickableCard = it.kind == Kind::Toggle || it.kind == Kind::Choice;
    if (clickableCard && static_cast<int>(i) == hoverItem_) round(c, 6, p.hover, p.hoverAlpha * 0.7f);
    const float tx = c.left + 20, tr = (it.control.right > 0 ? it.control.left : c.right) - 16;
    if (it.kind == Kind::Preview) {
      text(L"預覽", headerFmt_, {tx, c.top + 10, c.right - 20, c.top + 38}, p.text);
      float sw = 0, sh = 0;
      sample_->DrawSample(nullptr, SampleList(), 0, 0, &sw, &sh);
      const float avail = (c.right - c.left) - 48;
      const float scale = sw > avail && sw > 0 ? avail / sw : 1.0f;
      D2D1_MATRIX_3X2_F cur;
      rt->GetTransform(&cur);
      rt->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) * D2D1::Matrix3x2F::Translation(c.left + 24, c.top + 44) * cur);
      sample_->DrawSample(rt, SampleList(), 0, 0, nullptr, nullptr);
      rt->SetTransform(cur);
      continue;
    }
    if (it.kind == Kind::Info) {
      text(it.title, bodyFmt_, {tx, c.top + 10, c.right - 20, c.top + 34}, p.text);
      size_t start = 0;
      float ly = c.top + 34;
      while (start <= it.desc.size()) {
        size_t end = it.desc.find(L'\n', start);
        if (end == std::wstring::npos) end = it.desc.size();
        text(it.desc.substr(start, end - start), smallFmt_, {tx, ly, c.right - 20, ly + 20}, p.sub);
        ly += 20;
        start = end + 1;
      }
      continue;
    }
    if (it.desc.empty()) {
      text(it.title, bodyFmt_, {tx, c.top, tr, c.bottom}, p.text);
    } else {
      text(it.title, bodyFmt_, {tx, c.top + 12, tr, c.top + 36}, p.text);
      text(it.desc, smallFmt_, {tx, c.top + 36, tr, c.top + 56}, p.sub);
    }
    const Rect& k = it.control;
    const bool hot = static_cast<int>(i) == hoverItem_;
    switch (it.kind) {
      case Kind::Toggle: {
        const bool on = s_.*(it.flag);
        text(on ? L"開啟" : L"關閉", bodyFmt_, {k.left - 64, k.top - 4, k.left - 12, k.bottom + 4}, p.text);
        const float cy = (k.top + k.bottom) / 2;
        if (on) {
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
      case Kind::Choice: {
        round(k, 4, p.control);
        if (hot) round(k, 4, p.hover, p.hoverAlpha);
        outline(k, 4, p.controlBorder);
        const int sel = it.get ? it.get(s_) : 0;
        const std::wstring value = sel >= 0 && sel < static_cast<int>(it.options.size()) ? it.options[sel] : L"";
        text(value, bodyFmt_, {k.left + 12, k.top, k.right - 32, k.bottom}, p.text);
        text(L"\xE70D", iconSmallFmt_, {k.right - 30, k.top, k.right - 8, k.bottom}, p.sub);  // chevron down
        break;
      }
      case Kind::Button: {
        round(k, 4, p.control);
        if (hot) round(k, 4, p.hover, p.hoverAlpha * 1.5f);
        outline(k, 4, p.controlBorder);
        brush->SetColor(Color(it.danger ? p.danger : p.text));
        IDWriteTextFormat* fmt = bodyFmt_;
        fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        rt->DrawText(it.button.c_str(), static_cast<UINT32>(it.button.size()), fmt, R(k), brush);
        fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        break;
      }
      default:
        break;
    }
    if (focused == static_cast<int>(i)) {
      const Rect f = {k.left - 3, k.top - 3, k.right + 3, k.bottom + 3};
      outline(f, it.kind == Kind::Toggle ? kToggleH / 2 + 3 : 7, p.text, 2);
    }
  }
  rt->SetTransform(base);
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

bool SettingsUI::MouseMove(float x, float y) {
  int nav = -1, item = -1;
  if (x < kNavW) {
    const int i = static_cast<int>((y - kNavTop) / kNavItemH);
    if (y >= kNavTop && i >= 0 && i < PageCount()) nav = i;
  } else {
    const float cy = y + scroll_;
    const auto& items = pages_[page_].items;
    for (size_t i = 0; i < items.size(); ++i) {
      const Item& it = items[i];
      if (it.kind == Kind::Header || it.kind == Kind::Info || it.kind == Kind::Preview) continue;
      const bool inside = it.kind == Kind::Button ? it.control.Contains(x, cy) : it.card.Contains(x, cy);
      if (inside) item = static_cast<int>(i);
    }
  }
  if (nav == hoverNav_ && item == hoverItem_) return false;
  hoverNav_ = nav;
  hoverItem_ = item;
  return true;
}

bool SettingsUI::MouseLeave() {
  if (hoverNav_ < 0 && hoverItem_ < 0) return false;
  hoverNav_ = hoverItem_ = -1;
  return true;
}

bool SettingsUI::Wheel(int delta) {
  const float old = scroll_;
  scroll_ -= delta / 120.0f * 56;
  ClampScroll();
  return scroll_ != old;
}

SettingsUI::Action SettingsUI::Click(float x, float y) {
  keyboardFocus_ = false;
  MouseMove(x, y);
  if (hoverNav_ >= 0) {
    if (hoverNav_ != page_) {
      SetPage(hoverNav_);
      MouseMove(x, y);
    }
    return Action::None;
  }
  return hoverItem_ >= 0 ? Activate(hoverItem_) : Action::None;
}

SettingsUI::Action SettingsUI::Activate(int index) {
  auto& items = pages_[page_].items;
  if (index < 0 || index >= static_cast<int>(items.size())) return Action::None;
  Item& it = items[index];
  switch (it.kind) {
    case Kind::Toggle:
      s_.*(it.flag) = !(s_.*(it.flag));
      Layout();
      return Action::Changed;
    case Kind::Choice:
      choiceItem_ = index;
      return Action::Choose;
    case Kind::Button:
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
  return it.kind == Kind::Toggle || it.kind == Kind::Choice || it.kind == Kind::Button;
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
