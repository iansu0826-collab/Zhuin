#pragma once
#include "globals.h"

// Display attribute provider: draws the composition with a dotted underline.
class DisplayAttributeProvider : public ITfDisplayAttributeProvider {
 public:
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
  STDMETHODIMP_(ULONG) AddRef() override;
  STDMETHODIMP_(ULONG) Release() override;
  STDMETHODIMP EnumDisplayAttributeInfo(IEnumTfDisplayAttributeInfo** ppEnum) override;
  STDMETHODIMP GetDisplayAttributeInfo(REFGUID guid, ITfDisplayAttributeInfo** ppInfo) override;

 protected:
  virtual ~DisplayAttributeProvider() = default;
  LONG refs_ = 1;
};

HRESULT CreateDisplayAttributeInfo(ITfDisplayAttributeInfo** out);
