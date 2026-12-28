// Renders the candidate window into PNG files (CI publishes them, so the look can be checked
// without a Windows desktop): light / dark theme, 100% and 150% scaling, vertical and horizontal
// layouts, the expanded grid, kinds and marks, menus, and the enlarged glyph.
#include <windows.h>
#include <objbase.h>
#include <cstdio>
#include <d2d1.h>
#include <wincodec.h>
#include "candidate_window.h"
#include "settings_ui.h"
#include "tour_ui.h"
#include "help.h"

HINSTANCE g_hInst = nullptr;

namespace {
using Rows = std::vector<std::pair<std::wstring, std::wstring>>;
// kinds: 1 word, 2 character, 3 emoji, 4 English, 5 number; 0x100 own word, 0x200 learned
CandidateList Words() {
  CandidateList l;
  l.rows = {{L"1", L"這個"}, {L"2", L"這各"}, {L"3", L"個"}, {L"4", L"各"}, {L"5", L"😀"},
            {L"6", L"👍"},   {L"7", L"𠀋"},   {L"8", L"iPhone"}, {L"9", L"94"}};
  l.infos = {1 | 0x100, 1, 2 | 0x200, 2, 3, 3, 2, 4, 5};
  l.selected = 0;
  l.pages = 3;
  l.reading = L"ㄍㄜˋ";
  return l;
}
// As the engine lists them with emoji taking no select key.
CandidateList WordsEmojiApart() {
  CandidateList l;
  l.rows = {{L"1", L"今天"}, {L"2", L"金天"}, {L"3", L"今"}, {L"4", L"金"}, {L"5", L"津"},
            {L" ", L"👍"}, {L" ", L"👌"},  {L" ", L"🤞"}, {L" ", L"🙆"}};
  l.infos = {1 | 0x200, 1 | 0x100, 2, 2, 2, 3, 3, 3, 3};
  l.selected = 1;
  l.page = 0;
  l.pages = 8;
  l.reading = L"ㄐㄧㄣ ㄊㄧㄢ";
  return l;
}
CandidateList Grid() {
  CandidateList l;
  const wchar_t* chars = L"一以已意義議易億益藝依醫衣異譯儀疑移遺宜憶亦逸翼";
  for (int i = 0; i < 24; ++i) l.rows.push_back({i / 6 == 1 ? std::wstring(1, L'1' + i % 6) : L" ", std::wstring(1, chars[i])});
  l.infos.assign(24, 2);
  l.selected = 7;
  l.pages = 2;
  l.gridCols = 6;
  l.reading = L"ㄧˋ";
  return l;
}
CandidateList Menu(const wchar_t* title, Rows rows, int pages) {
  CandidateList l;
  l.rows = std::move(rows);
  l.title = title;
  l.pages = pages;
  return l;
}
// Render any Direct2D UI (SettingsUI or TourUI) into a PNG file.
template <class UI>
bool UiPng(const std::wstring& path, UI& ui, UINT w, UINT h) {
  ID2D1Factory* d2d = nullptr;
  IWICImagingFactory* wic = nullptr;
  IWICBitmap* bmp = nullptr;
  ID2D1RenderTarget* rt = nullptr;
  IWICStream* stream = nullptr;
  IWICBitmapEncoder* enc = nullptr;
  IWICBitmapFrameEncode* frame = nullptr;
  WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppPBGRA;
  D2D1_FACTORY_OPTIONS opts = {D2D1_DEBUG_LEVEL_NONE};
  bool ok = SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), &opts,
                                        reinterpret_cast<void**>(&d2d))) &&
            SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
            SUCCEEDED(wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp)) &&
            SUCCEEDED(d2d->CreateWicBitmapRenderTarget(
                bmp,
                D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                                             D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                &rt));
  if (ok) {
    rt->BeginDraw();
    ui.Draw(rt);
    ok = SUCCEEDED(rt->EndDraw());
  }
  ok = ok && SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
       SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
       SUCCEEDED(enc->Initialize(stream, WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) &&
       SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(w, h)) && SUCCEEDED(frame->SetPixelFormat(&fmt)) &&
       SUCCEEDED(frame->WriteSource(bmp, nullptr)) && SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit());
  for (IUnknown* u : std::initializer_list<IUnknown*>{frame, enc, stream, rt, bmp, wic, d2d})
    if (u) u->Release();
  return ok;
}
bool SettingsPng(const std::wstring& path, SettingsUI& ui, UINT w, UINT h) { return UiPng(path, ui, w, h); }
}  // namespace

int wmain(int argc, wchar_t** argv) {
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  g_hInst = GetModuleHandleW(nullptr);
  std::wstring dir = argc > 1 ? argv[1] : L"preview";
  CreateDirectoryW(dir.c_str(), nullptr);
  using T = CandidateWindow::Theme;
  const CandidateList actions = Menu(L"「這個」", {{L"1", L"選用"}, {L"2", L"加入自訂詞彙（固定優先）"}, {L"3", L"清除學習紀錄"}, {L"4", L"複製"}}, 1);
  CandidateList assoc = Menu(L"聯想詞（Shift＋選字鍵）", {{L"1", L"你"}, {L"2", L"您"}, {L"3", L"大家"}, {L"4", L"你們"}, {L"5", L"各位"}}, 2);
  assoc.infos = {2, 2, 1, 1, 1};
  assoc.selected = -1;
  CandidateList symbolCats = Menu(L"符號（選擇分類）",
                                  {{L"1", L"常用標點　， 。 、 ； ："}, {L"2", L"括號　「 」 『 』 （"}, {L"3", L"數學　＋ － × ÷ ＝"},
                                   {L"4", L"工程符號　Ω ℧ µ ° ′"}, {L"5", L"希臘字母　α β γ δ ε"}, {L"6", L"上下標與分數　⁰ ¹ ² ³ ⁴"},
                                   {L"7", L"單位貨幣　℃ ℉ ㎝ ㎜ ㎞"}, {L"8", L"箭頭　← ↑ → ↓ ↖"}, {L"9", L"圖形　○ ● ◎ □ ■"}},
                                  2);
  symbolCats.selected = 4;
  CandidateList greek = Menu(L"希臘字母 (5/11)", {}, 2);
  {
    const wchar_t* letters = L"αβγδεζηθικλμνξοπρστυφχψωΑΒΓΔΕΖΗΘΙΚΛΜΝΞΟΠΡΣΤΥΦΧΨΩ";
    for (int i = 0; i < 36; ++i)
      greek.rows.push_back({i / 6 == 1 ? std::wstring(1, L'1' + i % 6) : L" ", std::wstring(1, letters[i])});
    greek.gridCols = 6;
    greek.selected = 7;
  }
  struct Shot {
    const wchar_t* name;
    T theme;
    bool horizontal;
    CandidateList list;
    int hover;
    unsigned dpi;
    int pt;
    int palette = 0;
    int density = 0;
    const wchar_t* font = L"Microsoft JhengHei UI";
    const wchar_t* readingFont = L"Microsoft JhengHei UI";
  };
  const Shot shots[] = {
      {L"light", T::Light, false, Words(), 3, 96, 14},
      {L"dark", T::Dark, false, Words(), 3, 96, 14},
      {L"light-150", T::Light, false, Words(), -1, 144, 14},
      {L"horizontal-light", T::Light, true, Words(), 2, 96, 14},
      {L"horizontal-dark", T::Dark, true, Words(), -1, 96, 14},
      {L"grid-light", T::Light, false, Grid(), 9, 96, 14},
      {L"grid-dark", T::Dark, false, Grid(), -1, 96, 14},
      {L"light-actions", T::Light, false, actions, -1, 96, 14},
      {L"dark-assoc", T::Dark, false, assoc, -1, 96, 14},
      {L"symbols-light", T::Light, false, symbolCats, -1, 96, 14},
      {L"symbols-greek-dark", T::Dark, false, greek, 10, 96, 14},
      {L"light-20pt", T::Light, false, Words(), -1, 96, 20},
      {L"apart-light", T::Light, false, WordsEmojiApart(), 3, 96, 14},
      {L"apart-dark", T::Dark, false, WordsEmojiApart(), -1, 96, 14},
      {L"apart-horizontal-light", T::Light, true, WordsEmojiApart(), -1, 96, 14},
      {L"apart-horizontal-dark", T::Dark, true, WordsEmojiApart(), 6, 96, 14},
      {L"palette-paper", T::Light, false, WordsEmojiApart(), -1, 96, 14, 1},
      {L"palette-sea", T::Light, false, WordsEmojiApart(), 2, 96, 14, 2},
      {L"palette-vivid", T::Light, false, WordsEmojiApart(), -1, 96, 14, 3},
      {L"compact-light", T::Light, false, WordsEmojiApart(), -1, 96, 14, 0, 1},
      {L"roomy-dark", T::Dark, false, WordsEmojiApart(), -1, 96, 14, 0, 2},
      {L"fonts-kai-light", T::Light, false, WordsEmojiApart(), -1, 96, 14, 0, 0, L"DFKai-SB", L"DFKai-SB"},
      {L"fonts-ming-dark", T::Dark, false, WordsEmojiApart(), -1, 144, 14, 0, 0, L"PMingLiU", L"DFKai-SB"},
  };
  int failed = 0;
  for (const Shot& s : shots) {
    CandidateWindow w;
    CandidateWindow::Style st;
    st.theme = s.theme;
    st.horizontal = s.horizontal;
    st.palette = s.palette;
    st.density = s.density;
    st.font = s.font;
    st.readingFont = s.readingFont;
    w.SetStyle(st);
    w.SetFontSize(s.pt);
    std::wstring path = dir + L"\\" + s.name + L".png";
    bool ok = w.RenderToPng(path.c_str(), s.list, s.hover, s.dpi);
    wprintf(L"%ls %ls\n", ok ? L"wrote" : L"FAILED", path.c_str());
    failed += ok ? 0 : 1;
  }
  for (T theme : {T::Light, T::Dark}) {
    CandidateWindow w;
    CandidateWindow::Style st;
    st.theme = theme;
    w.SetStyle(st);
    std::wstring path = dir + (theme == T::Light ? L"\\zoom-light.png" : L"\\zoom-dark.png");
    bool ok = w.RenderZoomToPng(path.c_str(), theme == T::Light ? L"鬱" : L"😀", 96);
    wprintf(L"%ls %ls\n", ok ? L"wrote" : L"FAILED", path.c_str());
    failed += ok ? 0 : 1;
  }
  // The settings window: every page, light and dark; then Mica and 150% text size variants.
  struct SettingsShot {
    const wchar_t* suffix;
    int theme;
    bool mica;
    float textScale;
    int onlyPage;  // -1 = every page
    int w = 960, h = 680;
  };
  const SettingsShot settingsShots[] = {
      {L"light", 1, false, 1.0f, -1}, {L"dark", 2, false, 1.0f, -1},  {L"mica-light", 1, true, 1.0f, 0},
      {L"mica-dark", 2, true, 1.0f, 0}, {L"text150-light", 1, false, 1.5f, 4},
      // long descriptions wrap: the smallest width, large text, a wide window
      {L"narrow", 1, false, 1.0f, 3, 720, 1700}, {L"narrow-text150", 1, false, 1.5f, 3, 720, 2600},
      {L"wide", 1, false, 1.0f, 3, 1500, 1500},
  };
  for (const SettingsShot& shot : settingsShots) {
    SettingsUI ui;
    if (!ui.Init()) {
      wprintf(L"FAILED settings UI init\n");
      ++failed;
      break;
    }
    ui.SetAnimate(false);
    ui.Settings().theme = shot.theme;
    ui.SetMica(shot.mica);
    ui.SetTextScale(shot.textScale);
    ui.SetAboutInfo(L"版本 0.8.0", L"三連語言模型 model.bin，685 MB，2026-11-20", L"C:\\Users\\you\\AppData\\Roaming\\Zhuin");
    ui.SetWords({{L"班詞", L"ㄅㄢ ㄘˊ"}, {L"愛台", L""}, {L"注音輸入法", L"ㄓㄨˋ ㄧㄣ ㄕㄨ ㄖㄨˋ ㄈㄚˇ"}});
    ui.SetLearningStats(128, 2048);
    ui.SetSize(static_cast<float>(shot.w), static_cast<float>(shot.h));
    for (int page = 0; page < ui.PageCount(); ++page) {
      if (shot.onlyPage >= 0 && page != shot.onlyPage) continue;
      ui.SetPage(page);
      if (page == 0) ui.MouseMove(600, 200);  // hover a card
      std::wstring path = dir + L"\\settings-" + std::to_wstring(page) + L"-" + shot.suffix + L".png";
      bool ok = SettingsPng(path, ui, shot.w, shot.h);
      wprintf(L"%ls %ls\n", ok ? L"wrote" : L"FAILED", path.c_str());
      failed += ok ? 0 : 1;
    }
  }
  // The software update page in its states.
  {
    SettingsUI::UpdateView idle;
    ParseVersion(std::string("0.23.0.0"), &idle.installed);
    SettingsUI::UpdateView current = idle, found = idle, loading = idle, restart = idle, failed_ = idle;
    current.user.lastCheck = 1'798'000'000;
    found.user = current.user;
    found.user.latest = L"0.23.1.0";
    found.user.notes = L"「10個」不再變成「半個」\n修正候選字視窗的位置";
    loading = found;
    loading.busy = true;
    loading.user.phase = L"downloading";
    loading.user.percent = 42;
    restart.user = current.user;
    restart.restart = true;
    failed_.user = current.user;
    failed_.user.error = L"net";
    struct Shot {
      const wchar_t* name;
      int theme;
      float textScale;
      UpdatePrefs prefs;
      SettingsUI::UpdateView view;
    };
    const Shot updateShots[] = {{L"off", 1, 1.0f, {}, idle},
                          {L"off-dark", 2, 1.0f, {}, idle},
                          {L"found", 1, 1.0f, {kUpdateCheck, 7, false, true}, found},
                          {L"loading-dark", 2, 1.0f, {kUpdateDownload, 14, false, true}, loading},
                          {L"silent-custom", 1, 1.0f, {kUpdateSilent, 45, true, true}, restart},
                          {L"error-text150", 1, 1.5f, {kUpdateCheck, 1, false, true}, failed_}};
    for (const Shot& shot : updateShots) {
      SettingsUI ui;
      if (!ui.Init()) break;
      ui.SetAnimate(false);
      ui.Settings() = ZhuinSettings{};
      ui.Settings().theme = shot.theme;
      ui.SetTextScale(shot.textScale);
      ui.SetUpdate(shot.prefs, shot.view);
      ui.SetSize(960, 860);
      ui.SetPage(ui.PageNamed(L"軟體更新"));
      const std::wstring path = dir + L"\\update-" + shot.name + L".png";
      const bool ok = SettingsPng(path, ui, 960, 860);
      wprintf(L"%ls %ls\n", ok ? L"wrote" : L"FAILED", path.c_str());
      failed += ok ? 0 : 1;
    }
  }
  // Settings window palettes and accents (fixed palettes draw opaque, without Mica).
  struct PaletteShot {
    const wchar_t* name;
    int uiPalette, uiAccent, page;
  };
  const PaletteShot paletteShots[] = {{L"paper", 2, 0, 1}, {L"sea", 3, 0, 1}, {L"vivid", 4, 0, 0}, {L"light-green", 1, 4, 1}};
  for (const PaletteShot& shot : paletteShots) {
    SettingsUI ui;
    if (!ui.Init()) break;
    ui.SetAnimate(false);
    ui.Settings().theme = 1;
    ui.Settings().uiPalette = shot.uiPalette;
    ui.Settings().uiAccent = shot.uiAccent;
    ui.SetSize(960, 680);
    ui.SetPage(shot.page);
    ui.Wheel(-480);  // down to the sliders on the candidate window page
    std::wstring path = dir + L"\\settings-palette-" + shot.name + L".png";
    bool ok = SettingsPng(path, ui, 960, 680);
    wprintf(L"%ls %ls\n", ok ? L"wrote" : L"FAILED", path.c_str());
    failed += ok ? 0 : 1;
  }
  // Help: the page, a search, and how sample queries rank (printed to the log).
  for (int theme : {1, 2}) {
    SettingsUI ui;
    if (!ui.Init()) break;
    ui.SetAnimate(false);
    ui.Settings().theme = theme;
    ui.SetSize(960, 680);
    ui.SetPage(ui.HelpPage());
    const wchar_t* name = theme == 1 ? L"help-light" : L"help-dark";
    bool ok = SettingsPng(dir + L"\\settings-" + name + L".png", ui, 960, 680);
    ui.SetSearch(L"希臘");
    ok = ok && SettingsPng(dir + L"\\settings-" + name + L"-search.png", ui, 960, 680);
    wprintf(L"%ls %ls\n", ok ? L"wrote" : L"FAILED", name);
    failed += ok ? 0 : 1;
  }
  for (const wchar_t* q : {L"希臘", L"grek", L"全形", L"刪詞", L"表情", L"emjoi", L"英打", L"ㄅㄆㄇ", L"字太小", L"怎麼打英文"}) {
    std::wstring line = std::wstring(L"search ") + q + L" ->";
    const auto found = SearchHelp(q);
    for (size_t i = 0; i < found.size() && i < 3; ++i) line += std::wstring(L" [") + HelpTopics()[found[i]].title + L"]";
    wprintf(L"%ls\n", line.c_str());
  }
  // Onboarding tour window: every step in light mode, plus dark highlights.
  for (int theme : {1, 2}) {
    TourUI tour;
    if (!tour.Init()) {
      wprintf(L"FAILED tour UI init\n");
      ++failed;
      break;
    }
    tour.SetAnimate(false);
    tour.Settings().theme = theme;
    tour.SetVersion(L"版本 0.17.5");
    tour.SetSize(1020, 700);
    tour.SetImeActive(theme == 1);
    if (theme == 2) tour.SetDefaultDone(true);
    tour.SetPracticeFocused(true);
    for (int st = 0; st < tour.StepCount(); ++st) {
      if (theme == 2 && st != 0 && st != 1 && st != 5 && st != 6) continue;
      tour.SetStep(st);
      if (theme == 2 && st == 0) tour.Wheel(-240);  // scroll to show all 3 cards + default button
      if (st == 1) tour.OnPracticeTextChanged(L"今天天氣很好，出門散步");
      if (st == 1) tour.OnCombo(TourUI::Combo::CtrlAltR);  // both goals met: Next unlocked
      if (st == 2) tour.OnPracticeTextChanged(L"我想買iPhone");  // text goal only: Next stays locked
      std::wstring path = dir + L"\\tour-" + std::to_wstring(st) + (theme == 1 ? L"-light.png" : L"-dark.png");
      bool ok = UiPng(path, tour, 1020, 700);
      wprintf(L"%ls %ls\n", ok ? L"wrote" : L"FAILED", path.c_str());
      failed += ok ? 0 : 1;
    }
  }
  return failed;
}
