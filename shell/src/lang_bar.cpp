#include "lang_bar.h"
#include <olectl.h>  // CONNECT_E_*
#include <cwchar>
#include <new>

namespace {

enum MenuId : UINT { kMenuChinese = 1, kMenuEnglish, kMenuPunct, kMenuWidth, kMenuSettings, kMenuUserWords };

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
    {0, nullptr},
    {kMenuUserWords, L"編輯自訂詞彙…"},
    {kMenuSettings, L"設定…（即將推出）"},  // placeholder until the detailed settings exist
};

// Hidden window that owns the popup menu (TrackPopupMenu needs a window on this thread).
HWND MenuOwner() {
  static HWND hwnd = nullptr;
  if (hwnd && IsWindow(hwnd)) return hwnd;
  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = DefWindowProcW;
  wc.hInstance = g_hInst;
  wc.lpszClassName = L"ZhuinMenuOwner";
  RegisterClassExW(&wc);  // fails harmlessly if already registered
  hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, g_hInst,
                         nullptr);
  return hwnd;
}

HICON MakeIcon(const wchar_t* ch, COLORREF bg) {
  int cx = GetSystemMetrics(SM_CXSMICON), cy = GetSystemMetrics(SM_CYSMICON);
  HDC screen = GetDC(nullptr);
  HDC dc = CreateCompatibleDC(screen);
  HBITMAP color = CreateCompatibleBitmap(screen, cx, cy);
  HBITMAP mask = CreateBitmap(cx, cy, 1, 1, nullptr);

  HGDIOBJ old = SelectObject(dc, color);
  RECT r = {0, 0, cx, cy};
  HBRUSH br = CreateSolidBrush(bg);
  FillRect(dc, &r, br);
  DeleteObject(br);
  HFONT font = CreateFontW(-cy * 3 / 4, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Microsoft JhengHei UI");
  HGDIOBJ oldFont = SelectObject(dc, font);
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, RGB(255, 255, 255));
  DrawTextW(dc, ch, -1, &r, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
  SelectObject(dc, oldFont);
  DeleteObject(font);
  SelectObject(dc, old);

  // Fully opaque: the AND mask is all zeros.
  HDC mdc = CreateCompatibleDC(screen);
  HGDIOBJ oldMask = SelectObject(mdc, mask);
  PatBlt(mdc, 0, 0, cx, cy, BLACKNESS);
  SelectObject(mdc, oldMask);
  DeleteDC(mdc);

  ICONINFO ii = {};
  ii.fIcon = TRUE;
  ii.hbmMask = mask;
  ii.hbmColor = color;
  HICON icon = CreateIconIndirect(&ii);
  DeleteObject(color);
  DeleteObject(mask);
  DeleteDC(dc);
  ReleaseDC(nullptr, screen);
  return icon;
}

BSTR Bstr(const wchar_t* s) { return SysAllocString(s); }

}  // namespace

LangBarButton::LangBarButton(ModeController* owner) : owner_(owner) { InterlockedIncrement(&g_dllRefCount); }

LangBarButton::~LangBarButton() {
  if (sink_) sink_->Release();
  InterlockedDecrement(&g_dllRefCount);
}

void LangBarButton::Detach() { owner_ = nullptr; }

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
  *p = Bstr(owner_ && owner_->IsChinese() ? L"Zhuin: 中文模式" : L"Zhuin: 英文模式");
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
  *phIcon = MakeIcon(zh ? L"中" : L"英", zh ? RGB(0, 99, 177) : RGB(96, 96, 96));
  return *phIcon ? S_OK : E_FAIL;
}

STDMETHODIMP LangBarButton::OnClick(TfLBIClick click, POINT pt, const RECT*) {
  if (!owner_) return S_OK;
  if (click == TF_LBI_CLK_LEFT) {
    owner_->ToggleChinese();
  } else if (click == TF_LBI_CLK_RIGHT) {
    ShowContextMenu(pt);
  }
  return S_OK;
}

void LangBarButton::ShowContextMenu(POINT pt) {
  if (!owner_) return;
  HMENU menu = CreatePopupMenu();
  if (!menu) return;
  for (const MenuEntry& m : kMenu) {
    if (!m.text) {
      AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
      continue;
    }
    UINT flags = MF_STRING;
    if ((m.id == kMenuChinese && owner_->IsChinese()) || (m.id == kMenuEnglish && !owner_->IsChinese()) ||
        (m.id == kMenuPunct && owner_->IsChinesePunct()) || (m.id == kMenuWidth && owner_->IsFullWidth()))
      flags |= MF_CHECKED;
    if (m.id == kMenuSettings) flags |= MF_GRAYED;
    AppendMenuW(menu, flags, m.id, m.text);
  }
  HWND owner = MenuOwner();
  SetForegroundWindow(owner);  // so the menu closes when the user clicks elsewhere
  UINT cmd = static_cast<UINT>(TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN,
                                                pt.x, pt.y, owner, nullptr));
  PostMessageW(owner, WM_NULL, 0, 0);
  DestroyMenu(menu);
  if (cmd) OnMenuSelect(cmd);
}

STDMETHODIMP LangBarButton::InitMenu(ITfMenu* menu) {
  if (!menu || !owner_) return E_INVALIDARG;
  for (const MenuEntry& m : kMenu) {
    if (!m.text) {
      menu->AddMenuItem(0, TF_LBMENUF_SEPARATOR, nullptr, nullptr, L"", 0, nullptr);
      continue;
    }
    DWORD flags = 0;
    if ((m.id == kMenuChinese && owner_->IsChinese()) || (m.id == kMenuEnglish && !owner_->IsChinese()) ||
        (m.id == kMenuPunct && owner_->IsChinesePunct()) || (m.id == kMenuWidth && owner_->IsFullWidth()))
      flags |= TF_LBMENUF_CHECKED;
    if (m.id == kMenuSettings) flags |= TF_LBMENUF_GRAYED;
    menu->AddMenuItem(m.id, flags, nullptr, nullptr, m.text, static_cast<ULONG>(wcslen(m.text)), nullptr);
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
    case kMenuSettings: break;  // detailed settings: not implemented yet
    case kMenuUserWords: owner_->OpenUserWords(); break;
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
