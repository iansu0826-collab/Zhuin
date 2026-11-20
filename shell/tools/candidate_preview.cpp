// Renders the candidate window into PNG files (CI publishes them, so the look can be checked
// without a Windows desktop): light / dark theme, 100% and 150% scaling, vertical and horizontal
// layouts, the expanded grid, kinds and marks, menus, and the enlarged glyph.
#include <windows.h>
#include <objbase.h>
#include <cstdio>
#include "candidate_window.h"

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
  struct Shot {
    const wchar_t* name;
    T theme;
    bool horizontal;
    CandidateList list;
    int hover;
    unsigned dpi;
    int pt;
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
      {L"light-20pt", T::Light, false, Words(), -1, 96, 20},
  };
  int failed = 0;
  for (const Shot& s : shots) {
    CandidateWindow w;
    CandidateWindow::Style st;
    st.theme = s.theme;
    st.horizontal = s.horizontal;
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
  return failed;
}
