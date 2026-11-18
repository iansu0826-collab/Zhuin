#pragma once
#include "globals.h"
#include "candidate_window.h"
#include "display_attr.h"
#include "engine_host.h"
#include <functional>
#include <string>
#include <vector>

// The text input processor (TIP): one instance per thread that uses the IME.
//
// Behaviour (standard/Dachen Bopomofo keyboard):
//   * letters/digits/, . / ; -  type Bopomofo; the best converted sentence is shown
//     as an underlined composition.
//   * Space: first tone if a syllable is pending, otherwise opens the candidate list.
//   * Down: open the candidate list. Up/Down/Space move, 1-9 select, Enter commits.
//   * Enter commits the best sentence. Esc cancels. Backspace deletes a key.
//   * Shift (tapped alone) toggles Chinese / English.
class TextService : public ITfTextInputProcessorEx,
                    public ITfThreadMgrEventSink,
                    public ITfKeyEventSink,
                    public ITfCompositionSink,
                    public DisplayAttributeProvider {
 public:
  TextService();

  // IUnknown (shared by every interface above)
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
  STDMETHODIMP_(ULONG) AddRef() override;
  STDMETHODIMP_(ULONG) Release() override;

  // ITfTextInputProcessor(Ex)
  STDMETHODIMP Activate(ITfThreadMgr* ptim, TfClientId tid) override;
  STDMETHODIMP Deactivate() override;
  STDMETHODIMP ActivateEx(ITfThreadMgr* ptim, TfClientId tid, DWORD flags) override;

  // ITfThreadMgrEventSink
  STDMETHODIMP OnInitDocumentMgr(ITfDocumentMgr*) override { return S_OK; }
  STDMETHODIMP OnUninitDocumentMgr(ITfDocumentMgr*) override { return S_OK; }
  STDMETHODIMP OnSetFocus(ITfDocumentMgr* focus, ITfDocumentMgr* prev) override;
  STDMETHODIMP OnPushContext(ITfContext*) override { return S_OK; }
  STDMETHODIMP OnPopContext(ITfContext*) override { return S_OK; }

  // ITfKeyEventSink
  STDMETHODIMP OnSetFocus(BOOL) override { return S_OK; }
  STDMETHODIMP OnTestKeyDown(ITfContext* ctx, WPARAM wp, LPARAM lp, BOOL* eaten) override;
  STDMETHODIMP OnKeyDown(ITfContext* ctx, WPARAM wp, LPARAM lp, BOOL* eaten) override;
  STDMETHODIMP OnTestKeyUp(ITfContext* ctx, WPARAM wp, LPARAM lp, BOOL* eaten) override;
  STDMETHODIMP OnKeyUp(ITfContext* ctx, WPARAM wp, LPARAM lp, BOOL* eaten) override;
  STDMETHODIMP OnPreservedKey(ITfContext*, REFGUID, BOOL* eaten) override {
    if (eaten) *eaten = FALSE;
    return S_OK;
  }

  // ITfCompositionSink
  STDMETHODIMP OnCompositionTerminated(TfEditCookie ec, ITfComposition* comp) override;

 private:
  ~TextService();

  // key handling
  bool WouldEat(WPARAM vk) const;
  void Handle(ITfContext* ctx, WPARAM vk);
  static char KeyToChar(WPARAM vk);

  // composition state
  void Refresh(ITfContext* ctx);          // reconvert keys_, update composition text
  void Commit(ITfContext* ctx, int index);  // commit candidate `index`
  void Cancel(ITfContext* ctx);           // drop the composition and its text
  void AbortAndReset();                   // focus lost / deactivate: keep text, reset
  void ShowCandidates();
  void HideCandidates();
  bool Composing() const { return !keys_.empty(); }

  HRESULT Run(ITfContext* ctx, std::function<HRESULT(TfEditCookie)> fn);
  HRESULT SetCompositionText(TfEditCookie ec, ITfContext* ctx, const std::wstring& text);
  HRESULT EndCompositionWith(TfEditCookie ec, ITfContext* ctx, const std::wstring* finalText);

  ITfThreadMgr* threadMgr_ = nullptr;
  TfClientId clientId_ = TF_CLIENTID_NULL;
  DWORD threadMgrSinkCookie_ = TF_INVALID_COOKIE;
  TfGuidAtom displayAttrAtom_ = TF_INVALID_GUIDATOM;

  ITfComposition* composition_ = nullptr;
  ITfContext* composingCtx_ = nullptr;

  EngineHost engine_;
  CandidateWindow window_;
  std::string keys_;
  std::vector<std::wstring> cands_;
  int sel_ = 0;
  bool candMode_ = false;
  bool chinese_ = true;
  bool shiftAlone_ = false;
  RECT anchor_ = {};
};
