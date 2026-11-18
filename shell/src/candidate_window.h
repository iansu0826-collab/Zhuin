#pragma once
#include <windows.h>
#include <string>
#include <utility>
#include <vector>

// A small non-activating popup listing labelled candidates under the caret.
class CandidateWindow {
 public:
  CandidateWindow() = default;
  ~CandidateWindow();
  CandidateWindow(const CandidateWindow&) = delete;
  CandidateWindow& operator=(const CandidateWindow&) = delete;

  void SetFontSize(int pt);
  // `anchor` is the composition rectangle in screen coordinates; rows are (label, text).
  void Show(const RECT& anchor, const std::vector<std::pair<std::wstring, std::wstring>>& rows, int selected, int page,
            int pages, const std::wstring& title = std::wstring());
  void Hide();

 private:
  bool EnsureWindow();
  void RebuildFont();
  void Paint(HDC dc);
  static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);

  HWND hwnd_ = nullptr;
  HFONT font_ = nullptr;
  int fontPt_ = 14;
  std::vector<std::wstring> lines_;
  int selected_ = 0;
  std::wstring footer_;
  std::wstring title_;
  int rowHeight_ = 24;
  int dpi_ = 96;
};
