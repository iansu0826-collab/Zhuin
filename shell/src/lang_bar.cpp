#include "lang_bar.h"
#include <cwchar>
#include <new>

namespace {

enum MenuId : UINT { kMenuChinese = 1, kMenuPunct, kMenuWidth, kMenuSettings, kMenuUserWords };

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
  pInfo->guidItem = c_guidLangBarItem;
  pInfo->dwStyle = TF_LBI_STYLE_BTN_MENU | TF_LBI_STYLE_SHOWNINTRAY;
  pInfo->ulSort = 0;
  wcsncpy(pInfo->szDescription, L"Zhuin", ARRAYSIZE(pInfo->szDescription) - 1);
  pInfo->szDescription[ARRAYSIZE(pInfo->szDescription) - 1] = L'\0';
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

STDMETHODIMP LangBarButton::OnClick(TfLBIClick, POINT, const RECT*) { return S_OK; }

STDMETHODIMP LangBarButton::InitMenu(ITfMenu* menu) {
  if (!menu || !owner_) return E_INVALIDARG;
  auto add = [&](UINT id, DWORD flags, const wchar_t* text) {
    menu->AddMenuItem(id, flags, nullptr, nullptr, text, static_cast<ULONG>(wcslen(text)), nullptr);
  };
  add(kMenuChinese, owner_->IsChinese() ? TF_LBMENUF_CHECKED : 0, L"中文模式 (Shift)");
  add(kMenuPunct, owner_->IsChinesePunct() ? TF_LBMENUF_CHECKED : 0, L"中文標點 (Ctrl+.)");
  add(kMenuWidth, owner_->IsFullWidth() ? TF_LBMENUF_CHECKED : 0, L"全形 (Shift+空白)");
  add(0, TF_LBMENUF_SEPARATOR, L"");
  add(kMenuSettings, 0, L"設定…");
  add(kMenuUserWords, 0, L"編輯自訂詞彙…");
  return S_OK;
}

STDMETHODIMP LangBarButton::OnMenuSelect(UINT id) {
  if (!owner_) return S_OK;
  switch (id) {
    case kMenuChinese: owner_->ToggleChinese(); break;
    case kMenuPunct: owner_->TogglePunct(); break;
    case kMenuWidth: owner_->ToggleFullWidth(); break;
    case kMenuSettings: owner_->OpenSettings(); break;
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
