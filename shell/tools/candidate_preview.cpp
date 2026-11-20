// Renders the candidate window into PNG files (CI publishes them, so the look can be checked
// without a Windows desktop): light / dark theme, 100% and 150% scaling, a titled menu, emoji
// and a character outside the UI font (CJK Extension B).
#include <windows.h>
#include <objbase.h>
#include <cstdio>
#include "candidate_window.h"

HINSTANCE g_hInst = nullptr;

int wmain(int argc, wchar_t** argv) {
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  g_hInst = GetModuleHandleW(nullptr);
  std::wstring dir = argc > 1 ? argv[1] : L"preview";
  CreateDirectoryW(dir.c_str(), nullptr);
  using Rows = std::vector<std::pair<std::wstring, std::wstring>>;
  const Rows words = {{L"1", L"個"}, {L"2", L"各"},     {L"3", L"這個"}, {L"4", L"😀"}, {L"5", L"👍"},
                      {L"6", L"𠀋"}, {L"7", L"iPhone"}, {L"8", L"94"},   {L"9", L"鉻"}};
  const Rows actions = {{L"1", L"選用"}, {L"2", L"加入自訂詞彙（固定優先）"}, {L"3", L"清除學習紀錄"}, {L"4", L"複製"}};
  const Rows punct = {{L"1", L"「"}, {L"2", L"『"}, {L"3", L"《"}, {L"4", L"〈"}, {L"5", L"（"}};
  struct Shot {
    const wchar_t* name;
    CandidateWindow::Theme theme;
    const Rows* rows;
    int selected, hover;
    const wchar_t* title;
    unsigned dpi;
    int pt;
  };
  const Shot shots[] = {
      {L"light", CandidateWindow::Theme::Light, &words, 0, 2, L"", 96, 14},
      {L"dark", CandidateWindow::Theme::Dark, &words, 0, 2, L"", 96, 14},
      {L"light-150", CandidateWindow::Theme::Light, &words, 3, -1, L"", 144, 14},
      {L"dark-menu", CandidateWindow::Theme::Dark, &punct, 1, -1, L"標點符號", 96, 14},
      {L"light-20pt", CandidateWindow::Theme::Light, &punct, 0, -1, L"", 96, 20},
      {L"light-actions", CandidateWindow::Theme::Light, &actions, 0, -1, L"「這個」", 96, 14},
  };
  int failed = 0;
  for (const Shot& s : shots) {
    CandidateWindow w;
    w.SetTheme(s.theme);
    w.SetFontSize(s.pt);
    std::wstring path = dir + L"\\" + s.name + L".png";
    bool ok = w.RenderToPng(path.c_str(), *s.rows, s.selected, s.hover, 0, 3, s.title, s.dpi);
    wprintf(L"%ls %ls\n", ok ? L"wrote" : L"FAILED", path.c_str());
    failed += ok ? 0 : 1;
  }
  return failed;
}
