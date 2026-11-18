#pragma once
#include "globals.h"

// What the language-bar button needs from the text service.
struct ModeController {
  virtual bool IsChinese() const = 0;
  virtual bool IsChinesePunct() const = 0;
  virtual bool IsFullWidth() const = 0;
  virtual void ToggleChinese() = 0;
  virtual void TogglePunct() = 0;
  virtual void ToggleFullWidth() = 0;
  virtual void OpenSettings() = 0;
  virtual void OpenUserWords() = 0;

 protected:
  ~ModeController() = default;
};

// A language-bar button showing 中/英 with a menu (mode, punctuation, width, settings).
class LangBarButton : public ITfLangBarItemButton, public ITfSource {
 public:
  explicit LangBarButton(ModeController* owner);

  // IUnknown
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
  STDMETHODIMP_(ULONG) AddRef() override;
  STDMETHODIMP_(ULONG) Release() override;

  // ITfLangBarItem
  STDMETHODIMP GetInfo(TF_LANGBARITEMINFO* pInfo) override;
  STDMETHODIMP GetStatus(DWORD* pdwStatus) override;
  STDMETHODIMP Show(BOOL fShow) override;
  STDMETHODIMP GetTooltipString(BSTR* pbstrToolTip) override;

  // ITfLangBarItemButton
  STDMETHODIMP OnClick(TfLBIClick click, POINT pt, const RECT* prcArea) override;
  STDMETHODIMP InitMenu(ITfMenu* pMenu) override;
  STDMETHODIMP OnMenuSelect(UINT wID) override;
  STDMETHODIMP GetIcon(HICON* phIcon) override;
  STDMETHODIMP GetText(BSTR* pbstrText) override;

  // ITfSource
  STDMETHODIMP AdviseSink(REFIID riid, IUnknown* punk, DWORD* pdwCookie) override;
  STDMETHODIMP UnadviseSink(DWORD dwCookie) override;

  void Detach();  // the owner is going away
  void Update();  // mode changed: refresh icon/tooltip

 private:
  ~LangBarButton();
  LONG refs_ = 1;
  ModeController* owner_;
  ITfLangBarItemSink* sink_ = nullptr;
};
