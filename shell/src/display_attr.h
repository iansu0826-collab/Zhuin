#pragma once
#include "globals.h"

// Display attribute provider: draws the composition underlined, the word at the cursor with a
// thick accent line, and a selection inside it highlighted.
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

// kind 0: the composition (thin underline); 1: the selection inside it (Shift+arrows); 2: the
// word at the cursor (thick underline in the accent colour).
HRESULT CreateDisplayAttributeInfo(ITfDisplayAttributeInfo** out, int kind);
