#include "lang_bar.h"
#include "candidate_window.h"
#include "trace.h"
#include <olectl.h>  // CONNECT_E_*
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <new>
#include <shellapi.h>
#include <string>
#include <vector>

namespace {

enum MenuId : UINT {
  kMenuChinese = 1, kMenuEnglish, kMenuPunct, kMenuWidth, kMenuSettings, kMenuUserWords, kMenuSimplified, kMenuTouchKeyboard
};

// GUID_LBI_INPUTMODE: a TIP's button with this item GUID is shown by Windows 8+ in the taskbar
// input indicator. Defined here because not every SDK header set declares it.
const GUID kGuidLbiInputMode = {0x2C77A81E, 0x41CC, 0x4178, {0xA3, 0xA7, 0x5F, 0x8A, 0x98, 0x75, 0x68, 0xE6}};

// Menu entries shared by the right-click popup and ITfMenu (TSF-drawn menus).
struct MenuEntry {
  UINT id;
  const wchar_t* text;  // nullptr = separator
};
const MenuEntry kMenu[] = {
    {kMenuChinese, L"中文輸入"},
    {kMenuEnglish, L"英文輸入"},
    {0, nullptr},
    {kMenuPunct, L"中文標點"},
    {kMenuWidth, L"全形 (Shift+空白)"},
    {kMenuSimplified, L"輸出簡體字"},
    {0, nullptr},
    {kMenuTouchKeyboard, L"觸控鍵盤"},
    {kMenuUserWords, L"編輯自訂詞彙…"},
    {kMenuSettings, L"設定…"},  // opens zhuin_settings.exe
};

// The menu as shown now: check marks, and a line about a newer release when there is one.
struct Entry {
  UINT id;
  std::wstring text;  // empty = separator
  bool checked;
};
std::vector<Entry> Entries(ModeController* o) {
  std::vector<Entry> out;
  const bool allowExternal = o->AllowExternalApps();
  for (const MenuEntry& m : kMenu) {
    if (!allowExternal && (m.id == kMenuUserWords || m.id == kMenuSettings || m.id == kMenuTouchKeyboard)) continue;
    if (!m.text) {
      out.push_back({0, L"", false});
      continue;
    }
    const bool checked = (m.id == kMenuChinese && o->IsChinese()) || (m.id == kMenuEnglish && !o->IsChinese()) ||
                         (m.id == kMenuPunct && o->IsChinesePunct()) || (m.id == kMenuWidth && o->IsFullWidth()) ||
                         (m.id == kMenuSimplified && o->IsSimplified());
    out.push_back({m.id, m.text, checked});
  }
  while (!out.empty() && out.back().text.empty()) out.pop_back();
  return out;
}

// The taskbar icon: the mode's character in the taskbar's text colour on a transparent
// background (it follows the light / dark taskbar), an accent bar under 中, and small dots for
// full-width (accent) and Simplified output (orange). 32-bit icon with alpha.
HICON MakeIcon(const wchar_t* ch, bool chinese, bool fullWidth, bool simplified) {
  const int cx = GetSystemMetrics(SM_CXSMICON), cy = GetSystemMetrics(SM_CYSMICON);
  DWORD light = 0, size = sizeof(light);
  RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
               L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
  const COLORREF fg = light ? RGB(28, 28, 28) : RGB(255, 255, 255);
  const COLORREF accent = CandidateWindow::SystemAccent();
  const COLORREF orange = RGB(227, 139, 43);

  // The character, drawn white on black: its brightness is the coverage.
  BITMAPINFO bi = {};
  bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
  bi.bmiHeader.biWidth = cx;
  bi.bmiHeader.biHeight = -cy;  // top-down
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  HDC dc = CreateCompatibleDC(nullptr);
  HBITMAP color = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!color || !bits) {
    if (color) DeleteObject(color);
    DeleteDC(dc);
    return nullptr;
  }
  HGDIOBJ old = SelectObject(dc, color);
  const int bar = std::max(2, cy / 8);  // room for the bar under the character
  RECT r = {0, 0, cx, cy - bar};
  FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
  HFONT font = CreateFontW(-(cy - bar) * 9 / 10, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Microsoft JhengHei UI");
  HGDIOBJ oldFont = SelectObject(dc, font);
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, RGB(255, 255, 255));
  DrawTextW(dc, ch, -1, &r, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
  GdiFlush();
  SelectObject(dc, oldFont);
  DeleteObject(font);

  auto* px = static_cast<DWORD*>(bits);
  auto put = [&](int x, int y, COLORREF c, float a) {  // premultiplied BGRA, "over"
    if (x < 0 || y < 0 || x >= cx || y >= cy || a <= 0) return;
    a = std::min(a, 1.0f);
    DWORD& d = px[y * cx + x];
    const float da = (d >> 24) / 255.0f;
    auto ch = [&](int src, int shift) {
      const float dst = ((d >> shift) & 0xff) / 255.0f;
      return static_cast<DWORD>((src / 255.0f * a + dst * (1 - a)) * 255.0f + 0.5f) << shift;
    };
    const DWORD outA = static_cast<DWORD>((a + da * (1 - a)) * 255.0f + 0.5f);
    d = (outA << 24) | ch(GetRValue(c), 16) | ch(GetGValue(c), 8) | ch(GetBValue(c), 0);
  };
  for (int y = 0; y < cy; ++y)
    for (int x = 0; x < cx; ++x) {
      DWORD& d = px[y * cx + x];
      const float cov = (d & 0xff) / 255.0f;
      d = 0;
      put(x, y, fg, cov);
    }
  // The bar: accent under 中, a short faint one under 英.
  const int half = chinese ? std::max(2, cx / 4) : std::max(1, cx / 8);
  for (int y = cy - bar; y < cy - bar + std::max(1, bar - 1) && y < cy; ++y)
    for (int x = cx / 2 - half; x < cx / 2 + half; ++x) put(x, y, chinese ? accent : fg, chinese ? 1.0f : 0.5f);
  // Dots at the top right: full-width, then Simplified output under it.
  const float rad = std::max(1.6f, cx / 10.0f);
  auto dot = [&](float ox, float oy, COLORREF c) {
    for (int y = static_cast<int>(oy - rad - 1); y <= static_cast<int>(oy + rad + 1); ++y)
      for (int x = static_cast<int>(ox - rad - 1); x <= static_cast<int>(ox + rad + 1); ++x) {
        const float dist = std::sqrt((x + 0.5f - ox) * (x + 0.5f - ox) + (y + 0.5f - oy) * (y + 0.5f - oy));
        put(x, y, c, rad + 0.5f - dist);
      }
  };
  if (fullWidth) dot(cx - rad - 0.5f, rad + 0.5f, accent);
  if (simplified) dot(cx - rad - 0.5f, rad * 3 + 1.5f, orange);
  SelectObject(dc, old);
  DeleteDC(dc);

  const size_t maskRowBytes = static_cast<size_t>((cx + 15) / 16) * 2;
  std::vector<BYTE> maskBits(maskRowBytes * static_cast<size_t>(std::max(1, cy)), 0);
  HBITMAP mask = CreateBitmap(cx, cy, 1, 1, maskBits.data());  // unused with an alpha channel, but required
  ICONINFO ii = {};
  ii.fIcon = TRUE;
  ii.hbmMask = mask;
  ii.hbmColor = color;
  HICON icon = CreateIconIndirect(&ii);
  DeleteObject(color);
  DeleteObject(mask);
  return icon;
}

BSTR Bstr(const wchar_t* s) { return SysAllocString(s); }

// Where to open the menu for a click at `pt` (physical pixels). A program that is not per-monitor
// DPI aware has scaled coordinates: there the cursor position, which Windows gives in the same
// ones. Kept inside the work area, so the taskbar covers none of the menu.
POINT MenuPoint(POINT pt) {
  using GetContext = HANDLE(WINAPI*)();
  using GetAwareness = int(WINAPI*)(HANDLE);
  HMODULE user = GetModuleHandleW(L"user32.dll");  // Windows 10 1607 and later
  auto context = user ? reinterpret_cast<GetContext>(reinterpret_cast<void*>(GetProcAddress(user, "GetThreadDpiAwarenessContext"))) : nullptr;
  auto awareness = user ? reinterpret_cast<GetAwareness>(reinterpret_cast<void*>(GetProcAddress(user, "GetAwarenessFromDpiAwarenessContext"))) : nullptr;
  POINT cursor;
  if (context && awareness && awareness(context()) < 2 && GetCursorPos(&cursor)) pt = cursor;  // 2: per monitor
  MONITORINFO mi = {};
  mi.cbSize = sizeof(mi);
  if (GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi)) {
    pt.x = std::clamp(pt.x, mi.rcWork.left, std::max(mi.rcWork.left, mi.rcWork.right));
    pt.y = std::clamp(pt.y, mi.rcWork.top, std::max(mi.rcWork.top, mi.rcWork.bottom));
  }
  return pt;
}

}  // namespace

LangBarButton::LangBarButton(ModeController* owner) : owner_(owner) { InterlockedIncrement(&g_dllRefCount); }

LangBarButton::~LangBarButton() {
  if (sink_) sink_->Release();
  if (menuOwner_ && IsWindow(menuOwner_)) DestroyWindow(menuOwner_);
  menuOwner_ = nullptr;
  InterlockedDecrement(&g_dllRefCount);
}

HWND LangBarButton::EnsureMenuOwner() {
  if (menuOwner_ && IsWindow(menuOwner_)) return menuOwner_;
  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = DefWindowProcW;
  wc.hInstance = g_hInst;
  wc.lpszClassName = L"ZhuinMenuOwner";
  RegisterClassExW(&wc);  // fails harmlessly if already registered
  menuOwner_ = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                               g_hInst, nullptr);
  return menuOwner_;
}

void LangBarButton::Detach() {
  owner_ = nullptr;
  if (menuOpen_) EndMenu();  // its entries have nothing to act on any more
}

void LangBarButton::Update() {
  if (sink_) sink_->OnUpdate(TF_LBI_ICON | TF_LBI_TEXT | TF_LBI_TOOLTIP);
}

STDMETHODIMP LangBarButton::QueryInterface(REFIID riid, void** ppv) {
  if (!ppv) return E_POINTER;
  *ppv = nullptr;
  if (riid == IID_IUnknown || riid == IID_ITfLangBarItem || riid == IID_ITfLangBarItemButton) {
    *ppv = static_cast<ITfLangBarItemButton*>(this);
  } else if (riid == IID_ITfSource) {
    *ppv = static_cast<ITfSource*>(this);
  } else {
    return E_NOINTERFACE;
  }
  AddRef();
  return S_OK;
}
STDMETHODIMP_(ULONG) LangBarButton::AddRef() { return InterlockedIncrement(&refs_); }
STDMETHODIMP_(ULONG) LangBarButton::Release() {
  LONG r = InterlockedDecrement(&refs_);
  if (r == 0) delete this;
  return r;
}

STDMETHODIMP LangBarButton::GetInfo(TF_LANGBARITEMINFO* pInfo) {
  if (!pInfo) return E_INVALIDARG;
  pInfo->clsidService = c_clsidZhuin;
  pInfo->guidItem = kGuidLbiInputMode;  // => shown in the taskbar input indicator
  pInfo->dwStyle = TF_LBI_STYLE_BTN_BUTTON | TF_LBI_STYLE_SHOWNINTRAY;
  pInfo->ulSort = 0;
  wcsncpy_s(pInfo->szDescription, ARRAYSIZE(pInfo->szDescription), L"Zhuin", _TRUNCATE);
  return S_OK;
}
STDMETHODIMP LangBarButton::GetStatus(DWORD* pdwStatus) {
  if (!pdwStatus) return E_INVALIDARG;
  *pdwStatus = 0;
  return S_OK;
}
STDMETHODIMP LangBarButton::Show(BOOL) { return S_OK; }

STDMETHODIMP LangBarButton::GetTooltipString(BSTR* p) {
  if (!p) return E_INVALIDARG;
  std::wstring tip = owner_ && owner_->IsChinese() ? L"Zhuin：中文" : L"Zhuin：英文";
  if (owner_) tip += owner_->IsFullWidth() ? L"・全形" : L"・半形";
  if (owner_ && owner_->IsSimplified()) tip += L"・輸出簡體";
  *p = Bstr(tip.c_str());
  return *p ? S_OK : E_OUTOFMEMORY;
}
STDMETHODIMP LangBarButton::GetText(BSTR* p) {
  if (!p) return E_INVALIDARG;
  *p = Bstr(owner_ && owner_->IsChinese() ? L"中" : L"英");
  return *p ? S_OK : E_OUTOFMEMORY;
}
STDMETHODIMP LangBarButton::GetIcon(HICON* phIcon) {
  if (!phIcon) return E_INVALIDARG;
  bool zh = owner_ && owner_->IsChinese();
  *phIcon = MakeIcon(zh ? L"中" : L"英", zh, owner_ && owner_->IsFullWidth(), owner_ && owner_->IsSimplified());
  return *phIcon ? S_OK : E_FAIL;
}

STDMETHODIMP LangBarButton::OnClick(TfLBIClick click, POINT pt, const RECT*) {
  Trace(L"tray click=%d at %ld,%ld owner=%d", static_cast<int>(click), pt.x, pt.y, owner_ ? 1 : 0);
  if (!owner_) return S_OK;
  if (click == TF_LBI_CLK_LEFT) {
    owner_->ToggleChinese();
  } else if (click == TF_LBI_CLK_RIGHT) {
    ShowContextMenu(pt);
  }
  return S_OK;
}

void LangBarButton::ShowContextMenu(POINT pt) {
  if (!owner_ || menuOpen_) return;
  HMENU menu = CreatePopupMenu();
  if (!menu) return;
  for (const Entry& m : Entries(owner_)) {
    if (m.text.empty()) {
      AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
      continue;
    }
    AppendMenuW(menu, MF_STRING | (m.checked ? MF_CHECKED : 0), m.id, m.text.c_str());
  }
  pt = MenuPoint(pt);
  // The menu runs a message loop: the text service may be deactivated (Detach) and drop its
  // reference meanwhile, so keep this object and its window until the menu has closed.
  AddRef();
  menuOpen_ = true;
  // Owned by the window being typed in, as other input methods do: the program keeps the focus,
  // and the menu is not behind Start search. Without one (or if the menu fails there), by a hidden
  // window of our own, which must be in the foreground or the menu stays when the user clicks elsewhere.
  UINT cmd = 0;
  HWND focus = GetFocus();
  if (focus && GetWindowThreadProcessId(focus, nullptr) != GetCurrentThreadId()) focus = nullptr;
  for (const bool own : {false, true}) {
    HWND owner = own ? EnsureMenuOwner() : focus;
    if (!owner || !owner_) continue;
    const BOOL fg = own ? SetForegroundWindow(owner) : TRUE;
    const double t0 = TraceMs();
    SetLastError(0);
    cmd = static_cast<UINT>(TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x,
                                             pt.y, owner, nullptr));
    const DWORD err = GetLastError();
    const double ms = TraceMs() - t0;
    Trace(L"tray menu own=%d foreground=%d cmd=%u error=%lu open=%.0f ms at %ld,%ld", own ? 1 : 0, fg ? 1 : 0, cmd, err, ms,
          pt.x, pt.y);
    if (own) PostMessageW(owner, WM_NULL, 0, 0);
    if (cmd || !err || ms > 100) break;  // chosen, or closed by the user: it was shown
  }
  menuOpen_ = false;
  DestroyMenu(menu);
  if (cmd) OnMenuSelect(cmd);  // does nothing after Detach
  Release();
}

STDMETHODIMP LangBarButton::InitMenu(ITfMenu* menu) {
  if (!menu || !owner_) return E_INVALIDARG;
  for (const Entry& m : Entries(owner_)) {
    if (m.text.empty()) {
      menu->AddMenuItem(0, TF_LBMENUF_SEPARATOR, nullptr, nullptr, L"", 0, nullptr);
      continue;
    }
    menu->AddMenuItem(m.id, m.checked ? TF_LBMENUF_CHECKED : 0, nullptr, nullptr, m.text.c_str(),
                      static_cast<ULONG>(m.text.size()), nullptr);
  }
  return S_OK;
}

STDMETHODIMP LangBarButton::OnMenuSelect(UINT id) {
  if (!owner_) return S_OK;
  switch (id) {
    case kMenuChinese:
      if (!owner_->IsChinese()) owner_->ToggleChinese();
      break;
    case kMenuEnglish:
      if (owner_->IsChinese()) owner_->ToggleChinese();
      break;
    case kMenuPunct: owner_->TogglePunct(); break;
    case kMenuWidth: owner_->ToggleFullWidth(); break;
    case kMenuSettings: owner_->OpenSettings(); break;
    case kMenuUserWords: owner_->OpenUserWords(); break;
    case kMenuTouchKeyboard: owner_->ToggleTouchKeyboard(); break;
    case kMenuSimplified: owner_->ToggleSimplified(); break;
  }
  return S_OK;
}

STDMETHODIMP LangBarButton::AdviseSink(REFIID riid, IUnknown* punk, DWORD* pdwCookie) {
  if (!punk || !pdwCookie) return E_INVALIDARG;
  if (riid != IID_ITfLangBarItemSink) return CONNECT_E_CANNOTCONNECT;
  if (sink_) return CONNECT_E_ADVISELIMIT;
  if (FAILED(punk->QueryInterface(IID_ITfLangBarItemSink, reinterpret_cast<void**>(&sink_)))) {
    sink_ = nullptr;
    return E_NOINTERFACE;
  }
  *pdwCookie = 1;
  return S_OK;
}

STDMETHODIMP LangBarButton::UnadviseSink(DWORD cookie) {
  if (cookie != 1 || !sink_) return CONNECT_E_NOCONNECTION;
  sink_->Release();
  sink_ = nullptr;
  return S_OK;
}
