#pragma once
#include <windows.h>
#include <string>
#include <vector>

// A small non-activating popup listing numbered candidates under the caret.
class CandidateWindow {
 public:
  CandidateWindow() = default;
  ~CandidateWindow();
  CandidateWindow(const CandidateWindow&) = delete;
  CandidateWindow& operator=(const CandidateWindow&) = delete;

  // `anchor` is the composition rectangle in screen coordinates.
  void Show(const RECT& anchor, const std::vector<std::wstring>& items, int selected);
  void Hide();
  bool IsVisible() const { return hwnd_ && IsWindowVisible(hwnd_); }

 private:
  bool EnsureWindow();
  void Paint(HDC dc);
  static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);

  HWND hwnd_ = nullptr;
  HFONT font_ = nullptr;
  std::vector<std::wstring> items_;
  int selected_ = 0;
  int rowHeight_ = 24;
};
