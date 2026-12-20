// COM + TSF registration (regsvr32 zhuin_tip.dll).
#include "globals.h"
#include <string>
#include <vector>

STDAPI DllUnregisterServer();

namespace {

// Defined here because not every SDK/MinGW header set declares them.
const GUID kCatImmersiveSupport = {0x13A016DF, 0x560B, 0x46CD, {0x94, 0x7A, 0x4C, 0x3A, 0xF1, 0xE0, 0xE3, 0x5D}};
const GUID kCatSystraySupport = {0x25504FB4, 0x7BAB, 0x4BC1, {0x9C, 0x69, 0xCF, 0x81, 0x89, 0x0F, 0x0E, 0xF5}};
// What 0.21.4 and earlier registered instead of the one above (a mistyped GUID): removed again.
const GUID kCatOldMistyped = {0x25504FB4, 0x7BAB, 0x4BC1, {0x9C, 0x69, 0xCF, 0x81, 0x89, 0x0F, 0x8E, 0xF5}};
// Usable in programs that never initialised COM, and in secure mode (password prompts, kiosk-like
// hosts); without them Windows falls back to another input method there.
const GUID kCatComless = {0x364215D9, 0x75BC, 0x11D7, {0xA6, 0xEF, 0x00, 0x06, 0x5B, 0x84, 0x43, 0x5C}};
const GUID kCatSecureMode = {0x49D2F9CE, 0x1F5E, 0x11D7, {0xA6, 0xD3, 0x00, 0x06, 0x5B, 0x84, 0x43, 0x5C}};
// The TIP implements ITfCandidateListUIElement (programs may draw the candidates themselves).
const GUID kCatUIElementEnabled = {0x49D2F9CF, 0x1F5E, 0x11D7, {0xA6, 0xD3, 0x00, 0x06, 0x5B, 0x84, 0x43, 0x5C}};

std::wstring GuidString(REFGUID g) {
  wchar_t buf[64];
  StringFromGUID2(g, buf, 64);
  return buf;
}

std::wstring ModulePath() {
  std::vector<wchar_t> buf(MAX_PATH);
  for (;;) {
    DWORD n = GetModuleFileNameW(g_hInst, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0) return {};
    if (n < buf.size()) return std::wstring(buf.data(), n);
    if (buf.size() >= 32768) return {};
    buf.resize(buf.size() * 2);
  }
}

LONG SetString(HKEY root, const std::wstring& path, const wchar_t* name, const std::wstring& value) {
  HKEY key;
  LONG r = RegCreateKeyExW(root, path.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr);
  if (r != ERROR_SUCCESS) return r;
  r = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                     static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
  RegCloseKey(key);
  return r;
}

const GUID* const kCategories[] = {
    &GUID_TFCAT_TIP_KEYBOARD,
    &GUID_TFCAT_DISPLAYATTRIBUTEPROVIDER,
    &kCatImmersiveSupport,
    &kCatSystraySupport,
    &kCatUIElementEnabled,
    &kCatComless,
    &kCatSecureMode,
};

}  // namespace

STDAPI DllRegisterServer() {
  const std::wstring path = ModulePath();
  if (path.empty()) return E_FAIL;

  // Register explicitly under HKLM\Software\Classes (never HKCR, which can redirect to HKCU).
  std::wstring clsid = L"Software\\Classes\\CLSID\\" + GuidString(c_clsidZhuin);
  LONG r = SetString(HKEY_LOCAL_MACHINE, clsid, nullptr, ZHUIN_PROFILE_NAME);
  if (r != ERROR_SUCCESS) return HRESULT_FROM_WIN32(r);
  r = SetString(HKEY_LOCAL_MACHINE, clsid + L"\\InprocServer32", nullptr, path);
  if (r != ERROR_SUCCESS) return HRESULT_FROM_WIN32(r);
  r = SetString(HKEY_LOCAL_MACHINE, clsid + L"\\InprocServer32", L"ThreadingModel", L"Apartment");
  if (r != ERROR_SUCCESS) return HRESULT_FROM_WIN32(r);

  HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  HRESULT hr = E_FAIL;

  ITfInputProcessorProfileMgr* mgr = nullptr;
  if (SUCCEEDED(CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
                                 IID_ITfInputProcessorProfileMgr, reinterpret_cast<void**>(&mgr)))) {
    hr = mgr->RegisterProfile(c_clsidZhuin, kLangId, c_guidProfile, ZHUIN_PROFILE_NAME,
                              static_cast<ULONG>(wcslen(ZHUIN_PROFILE_NAME)), path.c_str(),
                              static_cast<ULONG>(path.size()), 0, nullptr, 0, TRUE, 0);
    mgr->Release();
  }

  if (SUCCEEDED(hr)) {
    ITfCategoryMgr* cat = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER, IID_ITfCategoryMgr,
                                   reinterpret_cast<void**>(&cat)))) {
      cat->UnregisterCategory(c_clsidZhuin, kCatOldMistyped, c_clsidZhuin);
      for (const GUID* c : kCategories) {
        HRESULT catHr = cat->RegisterCategory(c_clsidZhuin, *c, c_clsidZhuin);
        if (FAILED(catHr)) {
          hr = catHr;
          break;
        }
      }
      cat->Release();
    } else {
      hr = E_FAIL;
    }
  }

  if (SUCCEEDED(init)) CoUninitialize();
  if (FAILED(hr)) DllUnregisterServer();
  return hr;
}

STDAPI DllUnregisterServer() {
  HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  HRESULT hr = S_OK;

  ITfInputProcessorProfileMgr* mgr = nullptr;
  if (SUCCEEDED(CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
                                 IID_ITfInputProcessorProfileMgr, reinterpret_cast<void**>(&mgr)))) {
    mgr->UnregisterProfile(c_clsidZhuin, kLangId, c_guidProfile, 0);
    mgr->Release();
  }
  ITfCategoryMgr* cat = nullptr;
  if (SUCCEEDED(CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER, IID_ITfCategoryMgr,
                                 reinterpret_cast<void**>(&cat)))) {
    for (const GUID* c : kCategories) cat->UnregisterCategory(c_clsidZhuin, *c, c_clsidZhuin);
    cat->UnregisterCategory(c_clsidZhuin, kCatOldMistyped, c_clsidZhuin);
    cat->Release();
  }
  if (SUCCEEDED(init)) CoUninitialize();

  std::wstring clsid = L"Software\\Classes\\CLSID\\" + GuidString(c_clsidZhuin);
  LONG r1 = RegDeleteKeyW(HKEY_LOCAL_MACHINE, (clsid + L"\\InprocServer32").c_str());
  if (r1 != ERROR_SUCCESS && r1 != ERROR_FILE_NOT_FOUND) hr = HRESULT_FROM_WIN32(r1);
  LONG r2 = RegDeleteKeyW(HKEY_LOCAL_MACHINE, clsid.c_str());
  if (r2 != ERROR_SUCCESS && r2 != ERROR_FILE_NOT_FOUND && SUCCEEDED(hr)) hr = HRESULT_FROM_WIN32(r2);
  return hr;
}
