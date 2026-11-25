#pragma once
#include <windows.h>
#include <msctf.h>

extern HINSTANCE g_hInst;
extern LONG g_dllRefCount;

// COM identity of the text service and its language profile.
extern const CLSID c_clsidZhuin;
extern const GUID c_guidProfile;
extern const GUID c_guidDisplayAttr;
extern const GUID c_guidDisplayAttrSel;
extern const GUID c_guidDisplayAttrWord;  // the word at the cursor
extern const GUID c_guidLangBarItem;

constexpr LANGID kLangId = 0x0404;  // zh-TW
// "注音 (Zhuin)"
#define ZHUIN_PROFILE_NAME L"注音 (Zhuin)"

#include <string>
// Directory that contains this DLL.
std::wstring ModuleDir();

HRESULT CreateTextService(IUnknown* outer, REFIID riid, void** ppv);
