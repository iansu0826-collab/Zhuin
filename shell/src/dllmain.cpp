#include "globals.h"
#include <new>
#include <vector>

HINSTANCE g_hInst = nullptr;
LONG g_dllRefCount = 0;

const CLSID c_clsidZhuin = {0x6365a6ca, 0x0250, 0x43d3, {0x9e, 0x36, 0x62, 0x34, 0x7a, 0x58, 0x8b, 0x14}};
const GUID c_guidProfile = {0xe142ac08, 0x0ab5, 0x47d3, {0xa1, 0xe5, 0xb3, 0x62, 0x8a, 0x7e, 0xa8, 0x97}};
const GUID c_guidDisplayAttr = {0x0dba516c, 0x4f48, 0x47a7, {0x97, 0xaf, 0x5a, 0x38, 0xf2, 0x03, 0xcc, 0x83}};
const GUID c_guidDisplayAttrSel = {0x6f2b1c94, 0x3a5e, 0x4d1b, {0x8c, 0x27, 0x91, 0x4e, 0x0b, 0x6d, 0x52, 0xa8}};
const GUID c_guidDisplayAttrWord = {0x3c8e5a21, 0x7d4f, 0x4b6a, {0x9e, 0x13, 0x5a, 0x0c, 0x77, 0x2d, 0x41, 0xb9}};

const GUID c_guidLangBarItem = {0x8b2e7a41, 0x3c5d, 0x4e0f, {0x9a, 0x61, 0xd4, 0x07, 0x2f, 0x93, 0xb5, 0x1c}};

std::wstring ModuleDir() {
  std::vector<wchar_t> buf(MAX_PATH);
  for (;;) {
    DWORD n = GetModuleFileNameW(g_hInst, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0) return {};
    if (n < buf.size()) {
      std::wstring p(buf.data(), n);
      size_t slash = p.find_last_of(L"\\/");
      return slash == std::wstring::npos ? std::wstring() : p.substr(0, slash);
    }
    if (buf.size() >= 32768) return {};
    buf.resize(buf.size() * 2);
  }
}

namespace {

class ClassFactory : public IClassFactory {
 public:
  ClassFactory() { InterlockedIncrement(&g_dllRefCount); }
  virtual ~ClassFactory() { InterlockedDecrement(&g_dllRefCount); }
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IClassFactory) {
      *ppv = static_cast<IClassFactory*>(this);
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
  STDMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (outer) return CLASS_E_NOAGGREGATION;
    return CreateTextService(outer, riid, ppv);
  }
  STDMETHODIMP LockServer(BOOL lock) override {
    if (lock) InterlockedIncrement(&g_dllRefCount); else InterlockedDecrement(&g_dllRefCount);
    return S_OK;
  }

 private:
  LONG refs_ = 1;
};

}  // namespace

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    g_hInst = inst;
  }
  return TRUE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, void** ppv) {
  if (!ppv) return E_POINTER;
  *ppv = nullptr;
  if (rclsid != c_clsidZhuin) return CLASS_E_CLASSNOTAVAILABLE;
  auto* f = new (std::nothrow) ClassFactory();
  if (!f) return E_OUTOFMEMORY;
  HRESULT hr = f->QueryInterface(riid, ppv);
  f->Release();
  return hr;
}

STDAPI DllCanUnloadNow() { return InterlockedCompareExchange(&g_dllRefCount, 0, 0) == 0 ? S_OK : S_FALSE; }
