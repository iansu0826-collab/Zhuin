#pragma once
#include "globals.h"
#include <functional>
#include <string>
#include <vector>

// ITfCandidateListUIElement(Behavior), declared here with the documented method order and IIDs
// because not every SDK header set (MinGW) has them.
struct ZCandidateListUIElement : public ITfUIElement {
  virtual HRESULT STDMETHODCALLTYPE GetUpdatedFlags(DWORD* flags) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetDocumentMgr(ITfDocumentMgr** dim) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetCount(UINT* count) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetSelection(UINT* index) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetString(UINT index, BSTR* str) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetPageIndex(UINT* index, UINT size, UINT* pageCount) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetPageIndex(UINT* index, UINT pageCount) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetCurrentPage(UINT* page) = 0;
};
struct ZCandidateListUIElementBehavior : public ZCandidateListUIElement {
  virtual HRESULT STDMETHODCALLTYPE SetSelection(UINT index) = 0;
  virtual HRESULT STDMETHODCALLTYPE Finalize() = 0;
  virtual HRESULT STDMETHODCALLTYPE Abort() = 0;
};

// The candidate list as a TSF UI element. Programs that draw candidates themselves (full-screen
// games, the touch keyboard, some immersive hosts) ask for it to be hidden ("UI-less mode") and
// read the rows from here; everywhere else the element says "shown" and the IME draws its window.
class CandidateUIElement : public ZCandidateListUIElementBehavior {
 public:
  struct Callbacks {
    std::function<void(bool)> show;  // the program wants our window shown / hidden
    std::function<void(int)> pick;   // Finalize: the program picked this row
    std::function<void()> abort;     // Abort: the program closed the list
  };
  CandidateUIElement() = default;

  // IUnknown
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
  STDMETHODIMP_(ULONG) AddRef() override;
  STDMETHODIMP_(ULONG) Release() override;
  // ITfUIElement
  STDMETHODIMP GetDescription(BSTR* description) override;
  STDMETHODIMP GetGUID(GUID* guid) override;
  STDMETHODIMP Show(BOOL show) override;
  STDMETHODIMP IsShown(BOOL* show) override;
  // ITfCandidateListUIElement
  STDMETHODIMP GetUpdatedFlags(DWORD* flags) override;
  STDMETHODIMP GetDocumentMgr(ITfDocumentMgr** dim) override;
  STDMETHODIMP GetCount(UINT* count) override;
  STDMETHODIMP GetSelection(UINT* index) override;
  STDMETHODIMP GetString(UINT index, BSTR* str) override;
  STDMETHODIMP GetPageIndex(UINT* index, UINT size, UINT* pageCount) override;
  STDMETHODIMP SetPageIndex(UINT* index, UINT pageCount) override;
  STDMETHODIMP GetCurrentPage(UINT* page) override;
  // ITfCandidateListUIElementBehavior
  STDMETHODIMP SetSelection(UINT index) override;
  STDMETHODIMP Finalize() override;
  STDMETHODIMP Abort() override;

  void SetCallbacks(Callbacks cb) { cb_ = std::move(cb); }
  // The list opened or changed: tells TSF (BeginUIElement / UpdateUIElement). Returns whether the
  // IME should draw its own window.
  bool Update(ITfThreadMgr* tm, std::vector<std::wstring> rows, unsigned selected);
  void End(ITfThreadMgr* tm);  // the list closed
  bool Active() const { return active_; }
  bool Drawn() const { return drawn_; }

 private:
  virtual ~CandidateUIElement();
  LONG refs_ = 1;
  Callbacks cb_;
  std::vector<std::wstring> rows_;
  unsigned selected_ = 0;
  DWORD id_ = 0, flags_ = 0;
  bool active_ = false, drawn_ = true;
  ITfDocumentMgr* dim_ = nullptr;
};
