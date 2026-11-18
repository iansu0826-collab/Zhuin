#include "candidate_window.h"
#include "globals.h"
#include <algorithm>

namespace {
const wchar_t kClass[] = L"ZhuinCandidateWindow";
bool g_classRegistered = false;
}  // namespace

CandidateWindow::~CandidateWindow() {
  if (hwnd_) DestroyWindow(hwnd_);
  if (font_) DeleteObject(font_);
}

bool CandidateWindow::EnsureWindow() {
  if (hwnd_) return true;
  if (!g_classRegistered) {
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DROPSHADOW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = g_hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    g_classRegistered = true;
  }
  hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kClass, L"", WS_POPUP | WS_BORDER,
                          0, 0, 10, 10, nullptr, nullptr, g_hInst, this);
  if (!hwnd_) return false;
  SetWindowLongPtrW(hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));

  HDC dc = GetDC(nullptr);
  int dpi = GetDeviceCaps(dc, LOGPIXELSY);
  ReleaseDC(nullptr, dc);
  font_ = CreateFontW(-MulDiv(14, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                      OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                      L"Microsoft JhengHei UI");
  rowHeight_ = MulDiv(14, dpi, 72) * 2 + 2;
  return true;
}

void CandidateWindow::Show(const RECT& anchor, const std::vector<std::wstring>& items, int selected) {
  if (items.empty() || !EnsureWindow()) {
    Hide();
    return;
  }
  items_ = items;
  selected_ = selected;

  HDC dc = GetDC(hwnd_);
  HGDIOBJ old = SelectObject(dc, font_);
  int width = 0;
  for (size_t i = 0; i < items_.size(); ++i) {
    std::wstring line = std::to_wstring(i + 1) + L". " + items_[i];
    SIZE sz = {};
    GetTextExtentPoint32W(dc, line.c_str(), static_cast<int>(line.size()), &sz);
    width = std::max<int>(width, sz.cx);
  }
  SelectObject(dc, old);
  ReleaseDC(hwnd_, dc);

  int w = width + 24;
  int h = rowHeight_ * static_cast<int>(items_.size()) + 4;
  int x = anchor.left;
  int y = anchor.bottom + 2;

  // Keep the window on the monitor that holds the caret.
  POINT pt = {anchor.left, anchor.bottom};
  HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi = {sizeof(mi)};
  if (GetMonitorInfoW(mon, &mi)) {
    if (x + w > mi.rcWork.right) x = mi.rcWork.right - w;
    if (x < mi.rcWork.left) x = mi.rcWork.left;
    if (y + h > mi.rcWork.bottom) y = anchor.top - h - 2;  // flip above the caret
  }
  SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  InvalidateRect(hwnd_, nullptr, TRUE);
}

void CandidateWindow::Hide() {
  if (hwnd_) ShowWindow(hwnd_, SW_HIDE);
}

void CandidateWindow::Paint(HDC dc) {
  RECT client;
  GetClientRect(hwnd_, &client);
  FillRect(dc, &client, reinterpret_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
  HGDIOBJ old = SelectObject(dc, font_);
  SetBkMode(dc, TRANSPARENT);
  for (size_t i = 0; i < items_.size(); ++i) {
    RECT row = {2, 2 + static_cast<LONG>(i) * rowHeight_, client.right - 2,
                2 + static_cast<LONG>(i + 1) * rowHeight_};
    bool sel = static_cast<int>(i) == selected_;
    if (sel) FillRect(dc, &row, reinterpret_cast<HBRUSH>(GetSysColorBrush(COLOR_HIGHLIGHT)));
    SetTextColor(dc, GetSysColor(sel ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT));
    std::wstring line = std::to_wstring(i + 1) + L". " + items_[i];
    RECT text = row;
    text.left += 8;
    DrawTextW(dc, line.c_str(), static_cast<int>(line.size()), &text, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
  }
  SelectObject(dc, old);
}

LRESULT CALLBACK CandidateWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* self = reinterpret_cast<CandidateWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC dc = BeginPaint(hwnd, &ps);
      if (self) self->Paint(dc);
      EndPaint(hwnd, &ps);
      return 0;
    }
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
    case WM_ERASEBKGND:
      return 1;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}
