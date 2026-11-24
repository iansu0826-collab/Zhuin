#include "display_attr.h"
#include <new>

namespace {

class Info : public ITfDisplayAttributeInfo {
 public:
  explicit Info(int kind) : kind_(kind) {}
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_ITfDisplayAttributeInfo) {
      *ppv = static_cast<ITfDisplayAttributeInfo*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&refs_); }
  STDMETHODIMP_(ULONG) Release() override {
    LONG r = InterlockedDecrement(&refs_);
    if (r == 0) delete this;
    return r;
  }
  STDMETHODIMP GetGUID(GUID* pguid) override {
    if (!pguid) return E_INVALIDARG;
    *pguid = kind_ == 1 ? c_guidDisplayAttrSel : c_guidDisplayAttr;
    return S_OK;
  }
  STDMETHODIMP GetDescription(BSTR* pbstr) override {
    if (!pbstr) return E_INVALIDARG;
    *pbstr = SysAllocString(kind_ == 1 ? L"Zhuin selection" : L"Zhuin composition");
    return *pbstr ? S_OK : E_OUTOFMEMORY;
  }
  STDMETHODIMP GetAttributeInfo(TF_DISPLAYATTRIBUTE* pda) override {
    if (!pda) return E_INVALIDARG;
    pda->crText = {TF_CT_NONE, 0};
    pda->crBk = {TF_CT_NONE, 0};
    pda->lsStyle = TF_LS_DOT;
    pda->fBoldLine = FALSE;
    pda->crLine = {TF_CT_NONE, 0};
    pda->bAttr = TF_ATTR_INPUT;
    if (kind_ == 1) {  // selected (Shift+arrows): highlighted like a text selection
      pda->crText = {TF_CT_SYSCOLOR, COLOR_HIGHLIGHTTEXT};
      pda->crBk = {TF_CT_SYSCOLOR, COLOR_HIGHLIGHT};
      // Programs that ignore the colours and draw only the line still show the difference:
      // a thick solid line under the selection, dotted under the rest of the composition.
      pda->lsStyle = TF_LS_SOLID;
      pda->fBoldLine = TRUE;
      pda->crLine = {TF_CT_SYSCOLOR, COLOR_HIGHLIGHT};
      pda->bAttr = TF_ATTR_TARGET_CONVERTED;
    }
    return S_OK;
  }
  STDMETHODIMP SetAttributeInfo(const TF_DISPLAYATTRIBUTE*) override { return E_NOTIMPL; }
  STDMETHODIMP Reset() override { return S_OK; }

 private:
  LONG refs_ = 1;
  int kind_ = 0;
};

class Enum : public IEnumTfDisplayAttributeInfo {
 public:
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IEnumTfDisplayAttributeInfo) {
      *ppv = static_cast<IEnumTfDisplayAttributeInfo*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&refs_); }
  STDMETHODIMP_(ULONG) Release() override {
    LONG r = InterlockedDecrement(&refs_);
    if (r == 0) delete this;
    return r;
  }
  STDMETHODIMP Clone(IEnumTfDisplayAttributeInfo** pp) override {
    if (!pp) return E_INVALIDARG;
    auto* e = new (std::nothrow) Enum();
    if (!e) return E_OUTOFMEMORY;
    e->index_ = index_;
    *pp = e;
    return S_OK;
  }
  STDMETHODIMP Next(ULONG count, ITfDisplayAttributeInfo** rgInfo, ULONG* fetched) override {
    ULONG n = 0;
    while (n < count && index_ < 2) {
      if (FAILED(CreateDisplayAttributeInfo(&rgInfo[n], index_))) break;
      ++n;
      ++index_;
    }
    if (fetched) *fetched = n;
    return n == count ? S_OK : S_FALSE;
  }
  STDMETHODIMP Reset() override { index_ = 0; return S_OK; }
  STDMETHODIMP Skip(ULONG count) override {
    index_ = index_ + static_cast<int>(count) > 2 ? 2 : index_ + static_cast<int>(count);
    return S_OK;
  }

 private:
  LONG refs_ = 1;
  int index_ = 0;
};

}  // namespace

HRESULT CreateDisplayAttributeInfo(ITfDisplayAttributeInfo** out, int kind) {
  auto* i = new (std::nothrow) Info(kind);
  if (!i) return E_OUTOFMEMORY;
  *out = i;
  return S_OK;
}

STDMETHODIMP DisplayAttributeProvider::QueryInterface(REFIID riid, void** ppv) {
  if (!ppv) return E_POINTER;
  if (riid == IID_IUnknown || riid == IID_ITfDisplayAttributeProvider) {
    *ppv = static_cast<ITfDisplayAttributeProvider*>(this);
    AddRef();
    return S_OK;
  }
  *ppv = nullptr;
  return E_NOINTERFACE;
}
STDMETHODIMP_(ULONG) DisplayAttributeProvider::AddRef() { return InterlockedIncrement(&refs_); }
STDMETHODIMP_(ULONG) DisplayAttributeProvider::Release() {
  LONG r = InterlockedDecrement(&refs_);
  if (r == 0) delete this;
  return r;
}
STDMETHODIMP DisplayAttributeProvider::EnumDisplayAttributeInfo(IEnumTfDisplayAttributeInfo** ppEnum) {
  if (!ppEnum) return E_INVALIDARG;
  auto* e = new (std::nothrow) Enum();
  if (!e) return E_OUTOFMEMORY;
  *ppEnum = e;
  return S_OK;
}
STDMETHODIMP DisplayAttributeProvider::GetDisplayAttributeInfo(REFGUID guid, ITfDisplayAttributeInfo** ppInfo) {
  if (!ppInfo) return E_INVALIDARG;
  *ppInfo = nullptr;
  if (guid == c_guidDisplayAttr) return CreateDisplayAttributeInfo(ppInfo, 0);
  if (guid == c_guidDisplayAttrSel) return CreateDisplayAttributeInfo(ppInfo, 1);
  return E_INVALIDARG;
}
