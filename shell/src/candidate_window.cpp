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

void CandidateWindow::SetFontSize(int pt) {
  if (pt == fontPt_) return;
  fontPt_ = pt;
  if (font_) {
    DeleteObject(font_);
    font_ = nullptr;
  }
}

void CandidateWindow::RebuildFont() {
  if (font_) return;
  HDC dc = GetDC(nullptr);
  dpi_ = GetDeviceCaps(dc, LOGPIXELSY);
  ReleaseDC(nullptr, dc);
  font_ = CreateFontW(-MulDiv(fontPt_, dpi_, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                      OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                      L"Microsoft JhengHei UI");
  rowHeight_ = MulDiv(fontPt_, dpi_, 72) * 2 + 2;
}

bool CandidateWindow::EnsureWindow() {
  if (hwnd_) return true;
  if (!g_classRegistered) {
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DROPSHADOW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = g_hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_HAND);
    wc.lpszClassName = kClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    g_classRegistered = true;
  }
  hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kClass, L"", WS_POPUP | WS_BORDER,
                          0, 0, 10, 10, nullptr, nullptr, g_hInst, this);
  if (!hwnd_) return false;
  SetWindowLongPtrW(hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
  return true;
}

void CandidateWindow::Show(const RECT& anchor, const std::vector<std::pair<std::wstring, std::wstring>>& rows,
                           int selected, int page, int pages, const std::wstring& title) {
  if (rows.empty() || !EnsureWindow()) {
    Hide();
    return;
  }
  RebuildFont();
  lines_.clear();
  for (const auto& r : rows) lines_.push_back(r.first + L". " + r.second);
  selected_ = selected;
  hover_ = -1;
  title_ = title;
  rowsTop_ = 2 + (title_.empty() ? 0 : rowHeight_);
  footer_ = pages > 1 ? L"‹ " + std::to_wstring(page + 1) + L" / " + std::to_wstring(pages) + L" ›"
                      : std::wstring();

  HDC dc = GetDC(hwnd_);
  HGDIOBJ old = SelectObject(dc, font_);
  int width = 0;
  for (const auto& line : lines_) {
    SIZE sz = {};
    GetTextExtentPoint32W(dc, line.c_str(), static_cast<int>(line.size()), &sz);
    width = std::max<int>(width, sz.cx);
  }
  if (!title_.empty()) {
    SIZE sz = {};
    GetTextExtentPoint32W(dc, title_.c_str(), static_cast<int>(title_.size()), &sz);
    width = std::max<int>(width, sz.cx);
  }
  if (!footer_.empty()) {
    SIZE sz = {};
    GetTextExtentPoint32W(dc, footer_.c_str(), static_cast<int>(footer_.size()), &sz);
    width = std::max<int>(width, sz.cx);
  }
  SelectObject(dc, old);
  ReleaseDC(hwnd_, dc);

  int rowsCount = static_cast<int>(lines_.size()) + (footer_.empty() ? 0 : 1) + (title_.empty() ? 0 : 1);
  int w = width + 24;
  int h = rowHeight_ * rowsCount + 4;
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
  int top = 2;
  if (!title_.empty()) {
    RECT row = {2, top, client.right - 2, top + rowHeight_};
    SetTextColor(dc, GetSysColor(COLOR_GRAYTEXT));
    DrawTextW(dc, title_.c_str(), static_cast<int>(title_.size()), &row, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
    top += rowHeight_;
  }
  rowsTop_ = top;
  for (size_t i = 0; i < lines_.size(); ++i) {
    RECT row = {2, top + static_cast<LONG>(i) * rowHeight_, client.right - 2, top + static_cast<LONG>(i + 1) * rowHeight_};
    bool sel = static_cast<int>(i) == selected_;
    if (!sel && static_cast<int>(i) == hover_) FillRect(dc, &row, GetSysColorBrush(COLOR_BTNFACE));
    if (sel) FillRect(dc, &row, GetSysColorBrush(COLOR_HIGHLIGHT));
    SetTextColor(dc, GetSysColor(sel ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT));
    RECT text = row;
    text.left += 8;
    DrawTextW(dc, lines_[i].c_str(), static_cast<int>(lines_[i].size()), &text,
              DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
  }
  if (!footer_.empty()) {
    RECT row = {2, top + static_cast<LONG>(lines_.size()) * rowHeight_, client.right - 2,
                top + static_cast<LONG>(lines_.size() + 1) * rowHeight_};
    SetTextColor(dc, GetSysColor(COLOR_GRAYTEXT));
    DrawTextW(dc, footer_.c_str(), static_cast<int>(footer_.size()), &row,
              DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
  }
  SelectObject(dc, old);
}

int CandidateWindow::RowAt(int y) const {
  if (y < rowsTop_) return -1;
  int row = (y - rowsTop_) / rowHeight_;
  return row < static_cast<int>(lines_.size()) ? row : -1;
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
      return MA_NOACTIVATE;  // never take the focus away from the application
    case WM_MOUSEMOVE:
      if (self) {
        int row = self->RowAt(static_cast<short>(HIWORD(lp)));
        if (row != self->hover_) {
          self->hover_ = row;
          InvalidateRect(hwnd, nullptr, FALSE);
        }
        TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&tme);
      }
      return 0;
    case WM_MOUSELEAVE:
      if (self && self->hover_ != -1) {
        self->hover_ = -1;
        InvalidateRect(hwnd, nullptr, FALSE);
      }
      return 0;
    case WM_LBUTTONUP:
      if (self && self->onPick_) {
        int row = self->RowAt(static_cast<short>(HIWORD(lp)));
        if (row >= 0) self->onPick_(row);
      }
      return 0;
    case WM_ERASEBKGND:
      return 1;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}
