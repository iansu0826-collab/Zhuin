#include "ui_element.h"
#include "trace.h"
#include <new>

namespace {

const IID kIidUIElement = {0xEA1EA137, 0x19DF, 0x11D7, {0xA6, 0xD2, 0x00, 0x06, 0x5B, 0x84, 0x43, 0x5C}};
const IID kIidCandidateList = {0xEA1EA138, 0x19DF, 0x11D7, {0xA6, 0xD2, 0x00, 0x06, 0x5B, 0x84, 0x43, 0x5C}};
const IID kIidCandidateListBehavior = {0x85FAD185, 0x58CE, 0x497A, {0x94, 0x60, 0x35, 0x53, 0x66, 0xB6, 0x4B, 0x9A}};
// This element's own GUID.
const GUID kGuidCandidateElement = {0x7B1F8E2A, 0x3C54, 0x4D6E, {0x9A, 0x0B, 0x51, 0xC2, 0xD3, 0xE4, 0xF5, 0x16}};

// TF_CLUIE_* flags
constexpr DWORD kDocumentMgr = 0x1, kCount = 0x2, kSelection = 0x4, kString = 0x8, kPageIndex = 0x10, kCurrentPage = 0x20;

}  // namespace

CandidateUIElement::CandidateUIElement() { InterlockedIncrement(&g_dllRefCount); }

CandidateUIElement::~CandidateUIElement() {
  if (dim_) dim_->Release();
  InterlockedDecrement(&g_dllRefCount);
}

STDMETHODIMP CandidateUIElement::QueryInterface(REFIID riid, void** ppv) {
  if (!ppv) return E_POINTER;
  *ppv = nullptr;
  if (riid == IID_IUnknown || riid == kIidUIElement || riid == kIidCandidateList || riid == kIidCandidateListBehavior) {
    *ppv = static_cast<ZCandidateListUIElementBehavior*>(this);
    AddRef();
    return S_OK;
  }
  return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) CandidateUIElement::AddRef() { return InterlockedIncrement(&refs_); }

STDMETHODIMP_(ULONG) CandidateUIElement::Release() {
  LONG r = InterlockedDecrement(&refs_);
  if (r == 0) delete this;
  return r;
}

STDMETHODIMP CandidateUIElement::GetDescription(BSTR* description) {
  if (!description) return E_INVALIDARG;
  *description = SysAllocString(L"\x5019\x9078\x5B57");  // 候選字
  return *description ? S_OK : E_OUTOFMEMORY;
}

STDMETHODIMP CandidateUIElement::GetGUID(GUID* guid) {
  if (!guid) return E_INVALIDARG;
  *guid = kGuidCandidateElement;
  return S_OK;
}

STDMETHODIMP CandidateUIElement::Show(BOOL show) {
  drawn_ = show != FALSE;
  if (active_ && cb_.show) cb_.show(drawn_);
  return S_OK;
}

STDMETHODIMP CandidateUIElement::IsShown(BOOL* show) {
  if (!show) return E_INVALIDARG;
  *show = drawn_ ? TRUE : FALSE;
  return S_OK;
}

STDMETHODIMP CandidateUIElement::GetUpdatedFlags(DWORD* flags) {
  if (!flags) return E_INVALIDARG;
  *flags = flags_;
  return S_OK;
}

STDMETHODIMP CandidateUIElement::GetDocumentMgr(ITfDocumentMgr** dim) {
  if (!dim) return E_INVALIDARG;
  *dim = dim_;
  if (dim_) dim_->AddRef();
  return dim_ ? S_OK : E_FAIL;
}

STDMETHODIMP CandidateUIElement::GetCount(UINT* count) {
  if (!count) return E_INVALIDARG;
  *count = static_cast<UINT>(rows_.size());
  return S_OK;
}

STDMETHODIMP CandidateUIElement::GetSelection(UINT* index) {
  if (!index) return E_INVALIDARG;
  *index = selected_;
  return S_OK;
}

STDMETHODIMP CandidateUIElement::GetString(UINT index, BSTR* str) {
  if (!str) return E_INVALIDARG;
  *str = nullptr;
  if (index >= rows_.size()) return E_INVALIDARG;
  *str = SysAllocStringLen(rows_[index].data(), static_cast<UINT>(rows_[index].size()));
  return *str ? S_OK : E_OUTOFMEMORY;
}

// The element holds the rows of the page on screen: one page.
STDMETHODIMP CandidateUIElement::GetPageIndex(UINT* index, UINT size, UINT* pageCount) {
  if (!pageCount) return E_INVALIDARG;
  *pageCount = 1;
  if (index && size >= 1) index[0] = 0;
  return S_OK;
}

STDMETHODIMP CandidateUIElement::SetPageIndex(UINT*, UINT) { return S_OK; }

STDMETHODIMP CandidateUIElement::GetCurrentPage(UINT* page) {
  if (!page) return E_INVALIDARG;
  *page = 0;
  return S_OK;
}

STDMETHODIMP CandidateUIElement::SetSelection(UINT index) {
  if (index >= rows_.size()) return E_INVALIDARG;
  selected_ = index;
  return S_OK;
}

STDMETHODIMP CandidateUIElement::Finalize() {
  if (active_ && cb_.pick) cb_.pick(static_cast<int>(selected_));
  return S_OK;
}

STDMETHODIMP CandidateUIElement::Abort() {
  if (active_ && cb_.abort) cb_.abort();
  return S_OK;
}

bool CandidateUIElement::Update(ITfThreadMgr* tm, std::vector<std::wstring> rows, unsigned selected) {
  flags_ = kCount | kSelection | kString | kPageIndex | kCurrentPage;
  rows_ = std::move(rows);
  selected_ = selected < rows_.size() ? selected : 0;
  if (!tm) return true;
  ITfUIElementMgr* mgr = nullptr;
  if (FAILED(tm->QueryInterface(IID_ITfUIElementMgr, reinterpret_cast<void**>(&mgr))) || !mgr) return true;
  if (!active_) {
    flags_ |= kDocumentMgr;
    if (dim_) dim_->Release();
    dim_ = nullptr;
    tm->GetFocus(&dim_);
    BOOL show = TRUE;
    DWORD id = 0;
    HRESULT hr = mgr->BeginUIElement(this, &show, &id);
    Trace(L"BeginUIElement hr=%08lx show=%d", static_cast<unsigned long>(hr), show ? 1 : 0);
    if (SUCCEEDED(hr)) {
      active_ = true;
      id_ = id;
      drawn_ = show != FALSE;
    } else {
      drawn_ = true;
    }
  } else {
    mgr->UpdateUIElement(id_);
  }
  mgr->Release();
  return drawn_;
}

void CandidateUIElement::End(ITfThreadMgr* tm) {
  if (!active_) return;
  active_ = false;
  ITfUIElementMgr* mgr = nullptr;
  if (tm && SUCCEEDED(tm->QueryInterface(IID_ITfUIElementMgr, reinterpret_cast<void**>(&mgr))) && mgr) {
    mgr->EndUIElement(id_);
    mgr->Release();
  }
  if (dim_) {
    dim_->Release();
    dim_ = nullptr;
  }
  drawn_ = true;
  rows_.clear();
}
