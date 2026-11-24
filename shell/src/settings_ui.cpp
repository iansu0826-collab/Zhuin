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
constexpr float kCardGap = 4;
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
  BuildPages();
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
    return {win, win, text, text, text, hl, GetSysColor(COLOR_HIGHLIGHTTEXT), win, text, text, hl,
            1, 1, 1, 1, 1, 0.3f, 0.5f, true};
  }
  const COLORREF accent = UserDword(L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", 0xFFC06700) & 0x00FFFFFF;
  const COLORREF white = RGB(255, 255, 255), black = RGB(0, 0, 0);
  if (Dark()) {
    Palette p = {RGB(32, 32, 32),   RGB(43, 43, 43),   RGB(29, 29, 29), white,
                 RGB(200, 200, 200), Mix(accent, white, 0.35f), black,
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
               RGB(96, 96, 96),    accent,             white,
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
  // Edit boxes are opaque child windows: the colour of a control over the window background.
  if (s_.theme == 0 && HighContrast()) {
    *bg = GetSysColor(COLOR_WINDOW);
    *text = GetSysColor(COLOR_WINDOWTEXT);
  } else if (Dark()) {
    *bg = RGB(45, 45, 45);
    *text = RGB(255, 255, 255);
  } else {
    *bg = RGB(253, 253, 253);
    *text = RGB(27, 27, 27);
  }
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
                     toggle(L"記住每個程式的中英模式", L"切換過的程式下次沿用；終端機與程式編輯器（cmd、PowerShell、VS Code…）預設英文",
                            &ZhuinSettings::appModes),
                     header(L"鍵盤"),
                     button(L"加入鍵盤清單", L"把「注音 (Zhuin)」加入中文（臺灣）的鍵盤清單", L"加入", Action::AddKeyboard),
                     button(L"設為預設輸入法", L"等同 Windows 設定中的「覆寫預設輸入法」", L"設為預設", Action::MakeDefault),
                     header(L"設定視窗"),
                     toggle(L"Mica 背景", L"Windows 11 的半透明背景（22H2 以上）", &ZhuinSettings::mica),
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
                    {toggle(L"神經網路選字", L"用語言模型 GPT2 檢查整句，選字更準（每 100 字約少選 1 成）；每個打字的程式約多用 500 MB 記憶體。只用於 64 位元程式，開始搜尋與市集 App 不使用",
                            &ZhuinSettings::rerank),
                     toggle(L"中英混打", L"拼不成注音的字母自動變成英文，例如 iPhone、hello", &ZhuinSettings::mixedEnglish),
                     toggle(L"數字鍵自動判斷", L"2025、單按 3、5＋Enter 等輸出數字", &ZhuinSettings::numbers),
                     toggle(L"輕聲字可用本調輸入", L"「這個」打成 ㄓㄜˋ ㄍㄜˋ 也能選對", &ZhuinSettings::lightTone),
                     toggle(L"聯想詞", L"送出後列出常接在後面的詞，用 Shift＋選字鍵選取（預設關閉）", &ZhuinSettings::assoc),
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

  // Quick start: shown once after the first install (zhuin_settings /welcome), and kept here.
  pages_.push_back(
      {L"\xE7BE", L"快速上手",
       {header(L"1　切換到 Zhuin"),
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

  pages_.push_back({L"\xE946", L"關於",
                    {info(L"Zhuin 注音輸入法", version_.empty() ? L"版本資訊無法取得" : version_),
                     info(L"語言模型", model_.empty() ? L"找不到 model.bin" : model_),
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
  if (pages_.empty() || !bodyFmt_) return;
  const float body = kBodySize * ts_, smallSz = kSmallSize * ts_;
  navW_ = std::round(200 + 50 * ts_);
  navItemH_ = std::round(std::max(40.0f, body * 2.6f));
  navTop_ = std::round(kAppSize * ts_ * 1.6f + 44);
  itemsTop_ = std::round(20 + kTitleSize * ts_ * 1.6f + 16);
  const float lineBody = std::round(body * 1.55f), lineSmall = std::round(smallSz * 1.5f);
  const float cardPlain = std::max(52.0f, lineBody + 28), cardDesc = std::max(68.0f, lineBody + lineSmall + 26);
  const float controlH = std::max(32.0f, std::round(body * 2.1f));

  const float x0 = navW_ + kMarginL, x1 = std::max(x0 + 360, w_ - kMarginR);
  float y = itemsTop_;
  auto& items = pages_[page_].items;
  for (size_t i = 0; i < items.size(); ++i) {
    Item& it = items[i];
    if (it.kind == Kind::Header) {
      const float top = i == 0 ? y : y + 16;
      it.card = {x0, top, x1, top + std::round(kHeaderSize * ts_ * 1.8f)};
      y = it.card.bottom + 4;
      continue;
    }
    float h = it.desc.empty() ? cardPlain : cardDesc;
    // Long descriptions wrap (the quick start page has whole sentences).
    if (it.kind == Kind::Info) h = 26 + lineBody + MeasureWrapped(it.desc, wrapFmt_, (x1 - 20) - (x0 + 20));
    if (it.kind == Kind::Form) h = cardDesc + controlH + 12;
    if (it.kind == Kind::Search) h = controlH + 28;
    if (it.kind == Kind::Help) h = 14 + lineBody + 6 + MeasureWrapped(it.desc, wrapFmt_, (x1 - 20) - (x0 + 20)) + 16;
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
      h = sh * scale + lineBody + 40;  // a caption above the sample
    }
    it.card = {x0, y, x1, y + h};
    const float cy = y + h / 2;
    switch (it.kind) {
      case Kind::Toggle:
        it.control = {x1 - 20 - kToggleW, cy - kToggleH / 2, x1 - 20, cy + kToggleH / 2};
        break;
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
  round({20, ly, 20 + logo, ly + logo}, 5, p.accent);
  centered(L"注", appFmt_, {20, ly, 20 + logo, ly + logo}, p.onAccent);
  text(L"Zhuin 注音輸入法", appFmt_, {28 + logo, 18, navW_, 18 + appH}, p.text);
  for (int i = 0; i < PageCount(); ++i) {
    const Rect r = {8, navTop_ + navItemH_ * i, navW_ - 8, navTop_ + navItemH_ * i + navItemH_ - 4};
    if (i == page_) round(r, 5, p.hover, p.selectAlpha);
    else if (i == hoverNav_) round(r, 5, p.hover, p.hoverAlpha);
    if (i == page_) round({r.left, (r.top + r.bottom) / 2 - 8, r.left + 3, (r.top + r.bottom) / 2 + 8}, 1.5f, p.accent);
    const float iw = kIconSize * ts_ + 8;
    text(pages_[i].icon, iconFmt_, {r.left + 10, r.top, r.left + 10 + iw, r.bottom}, p.text);
    text(pages_[i].name, bodyFmt_, {r.left + 20 + iw, r.top, r.right - 8, r.bottom}, p.text);
    if (focused == -1 - i) outline(r, 6, p.text, 1, 2);
  }

  // ---- page
  rt->PushAxisAlignedClip(D2D1::RectF(navW_, 0, w_, h_), D2D1_ANTIALIAS_MODE_ALIASED);
  D2D1_MATRIX_3X2_F base;
  rt->GetTransform(&base);
  rt->SetTransform(D2D1::Matrix3x2F::Translation(0, -scroll_) * base);
  const float x0 = navW_ + kMarginL;
  text(pages_[page_].name, titleFmt_, {x0, 20, w_ - kMarginR, 20 + std::round(kTitleSize * ts_ * 1.6f)}, p.text);
  const auto& items = pages_[page_].items;
  for (size_t i = 0; i < items.size(); ++i) {
    const Item& it = items[i];
    const Rect& c = it.card;
    if (c.bottom < scroll_ - 10 || c.top > scroll_ + h_ + 10) continue;  // off screen
    if (it.kind == Kind::Header) {
      text(it.title, headerFmt_, c, p.text);
      continue;
    }
    round(c, 6, p.card, p.cardA);
    outline(c, 6, p.cardBorder, p.cardBorderA);
    const bool clickableCard = it.kind == Kind::Toggle || it.kind == Kind::Choice;
    if (clickableCard && static_cast<int>(i) == hoverItem_) round(c, 6, p.hover, p.hoverAlpha * 0.7f);
    const float tx = c.left + 20, tr = (it.control.right > 0 && it.kind != Kind::Form ? it.control.left : c.right) - 16;
    if (it.kind == Kind::Preview) {
      text(L"預覽", headerFmt_, {tx, c.top + 10, c.right - 20, c.top + 10 + lineBody}, p.text);
      float sw = 0, sh = 0;
      sample_->DrawSample(nullptr, SampleList(), 0, 0, &sw, &sh);
      const float avail = (c.right - c.left) - 48;
      const float scale = sw > avail && sw > 0 ? avail / sw : 1.0f;
      D2D1_MATRIX_3X2_F cur;
      rt->GetTransform(&cur);
      rt->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) *
                       D2D1::Matrix3x2F::Translation(c.left + 24, c.top + 20 + lineBody) * cur);
      sample_->DrawSample(rt, SampleList(), 0, 0, nullptr, nullptr);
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
      if (onControl ? it.control.Contains(x, cy) : it.card.Contains(x, cy)) item = static_cast<int>(i);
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
  scroll_ -= delta / 120.0f * 56 * ts_;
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
  actionData_ = it.data;
  switch (it.kind) {
    case Kind::Toggle:
      s_.*(it.flag) = !(s_.*(it.flag));
      Layout();
      return Action::Changed;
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
  return it.kind == Kind::Toggle || it.kind == Kind::Choice || it.kind == Kind::Button || it.kind == Kind::Form;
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
