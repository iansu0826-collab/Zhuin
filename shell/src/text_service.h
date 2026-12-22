#pragma once
#include "globals.h"
#include "candidate_window.h"
#include "display_attr.h"
#include "engine_host.h"
#include "lang_bar.h"
#include "settings.h"
#include "ui_element.h"
#include <functional>
#include <string>

// The text input processor (TIP): one instance per thread that uses the IME.
//
// All editing logic (typing, cursor, per-word choice, paging, punctuation) lives
// in the Rust session; this class translates Windows key events for it and
// renders its state (underlined composition with caret, candidate window).
//
// Keys (standard/Dachen layout):
//   letters/digits/, . / ; -   Bopomofo        Space   first tone, or open candidates
//   Down                       open candidates  Left/Right/Home/End  move in the buffer
//   1-9 (or custom keys)       pick a candidate PageUp/PageDown       change page
//   Enter commit, Esc cancel, Backspace/Delete edit
//   Ctrl+, . ' ; [ ]  and Ctrl+Shift+: ? ! { } ( ) _   Chinese punctuation (same as ASUS Smart Input)
//   `  (the grave-accent key)   symbol menu: Tab/PageUp/PageDown change category, arrows move, Enter picks
//   Shift (tap)  Chinese/English     Shift+Space  full/half width (default half)
//   Full width: every printable key (Space, symbols, punctuation, Shift+letters, mixed English,
//   numbers) is full-width. Half width: Space, symbol keys and the symbol menu are half-width,
//   while Ctrl Chinese punctuation stays full-width unless HalfWidthFullPunct is turned off.
class TextService : public ITfTextInputProcessorEx,
                    public ITfThreadMgrEventSink,
                    public ITfThreadFocusSink,
                    public ITfKeyEventSink,
                    public ITfCompositionSink,
                    public DisplayAttributeProvider,
                    public ModeController {
 public:
  TextService();

  // IUnknown (shared by every COM interface above)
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

  // ITfThreadFocusSink
  STDMETHODIMP OnSetThreadFocus() override;
  STDMETHODIMP OnKillThreadFocus() override;

  // ITfKeyEventSink
  STDMETHODIMP OnSetFocus(BOOL) override { return S_OK; }
  STDMETHODIMP OnTestKeyDown(ITfContext* ctx, WPARAM wp, LPARAM lp, BOOL* eaten) override;
  STDMETHODIMP OnKeyDown(ITfContext* ctx, WPARAM wp, LPARAM lp, BOOL* eaten) override;
  STDMETHODIMP OnTestKeyUp(ITfContext* ctx, WPARAM wp, LPARAM lp, BOOL* eaten) override;
  STDMETHODIMP OnKeyUp(ITfContext* ctx, WPARAM wp, LPARAM lp, BOOL* eaten) override;
  STDMETHODIMP OnPreservedKey(ITfContext* ctx, REFGUID guid, BOOL* eaten) override;

  // ITfCompositionSink
  STDMETHODIMP OnCompositionTerminated(TfEditCookie ec, ITfComposition* comp) override;

  // ModeController (language-bar menu and hotkeys)
  bool IsChinese() const override { return field_ == Field::English ? fieldOverride_ : chinese_; }
  bool IsChinesePunct() const override { return settings_.chinesePunct; }
  bool IsFullWidth() const override { return IsChinese() ? fullWidthZh_ : fullWidthEn_; }
  void ToggleChinese() override;
  void TogglePunct() override;
  void ToggleFullWidth() override;
  void OpenSettings() override;
  void OpenUserWords() override;
  void ToggleTouchKeyboard() override;
  bool IsSimplified() const override { return settings_.simplified; }
  void ToggleSimplified() override;
  bool AllowExternalApps() const override { return !restrictedContext_; }

 private:
  ~TextService();

  enum class Act { None, ToggleWidth, WidthChar, Engine, CtrlPunct, EnglishPair, EnglishClose, FlushPass };
  struct KeyInfo {
    unsigned code = 0;
    bool shift = false;
  };
  Act Decide(WPARAM vk, LPARAM lp, KeyInfo* key, wchar_t* wide);
  static bool TranslateKey(WPARAM vk, KeyInfo* out);
  static wchar_t ToChar(WPARAM vk, LPARAM lp);

  void ApplyResult(ITfContext* ctx, bool async = false);  // render session state: commit text, preedit, candidates
  void UpdateCandidates();
  void FinishNoticeAndHint(bool composing, const std::wstring& notice, const std::wstring& hint);
  // "選取：…　Enter 加入自訂詞彙" for a Shift+arrows selection in the composition; "" if none.
  static std::wstring SelectionHint(const std::wstring& preedit, std::pair<unsigned, unsigned> sel);
  // Focus lost / deactivate / mode switch: commit what is there. keepInside: a commit that ends
  // inside a bracket pair leaves the caret there (not when the focus moved away).
  void AbortAndReset(bool keepInside = false);
  void CheckReload(bool force = false);  // settings / user words changed on disk?
  void InsertText(ITfContext* ctx, const std::wstring& text);
  void OnPick(int row);                // mouse click on a candidate / symbol row
  void OnPage(int delta);              // mouse wheel / page arrows on the candidate window
  void OnCandidateMenu(int row);       // right click on a candidate
  static CandidateWindow::Style WindowStyle(const ZhuinSettings& s);
  ITfContext* FocusContext();          // AddRef'd context to edit outside a key event, or nullptr
  void HideCandidates();               // close the candidate window and its UI element
  void OnListAbort();                  // the program closed the list (UI-less mode)
  // Password/PIN fields get every key as typed; Private fields (IS_PRIVATE) are not learned from;
  // English fields (E1: URL, Email, Login, full file path) default to English until Shift overrides.
  enum class Field { Normal, Secure, Private, English };
  Field CheckField(ITfContext* ctx);
  void RefreshField(ITfContext* ctx);
  void MaybePreload(ITfContext* ctx);  // Chinese is likely to be typed here: load the engine in the background
  void SchedulePreload();              // the same for the focused field, once the focus has settled
  void PreloadFocused(ITfContext* ctx);  // on a focus change: at once in a real field, else SchedulePreload
  void CancelPreload();
  void ScheduleResume();               // the text goes back into the document (OnCompositionTerminated)
  void CancelResume();
  static void CALLBACK OnTimer(HWND, UINT, UINT_PTR id, DWORD);
  UINT_PTR preloadTimer_ = 0;
  bool TextBeforeCaret(ITfContext* ctx, std::wstring* out);  // up to 64 characters; false if unreadable
  void EndParagraph(WPARAM vk);  // Enter the program gets (send, new line): the next text starts afresh
  bool StartReconversion(ITfContext* ctx);        // Ctrl+Alt+R: the selection (or last word) back into the composition
  void SetChinese(bool on, bool remember);

  HRESULT Run(ITfContext* ctx, std::function<HRESULT(TfEditCookie)> fn, bool async = false);
  // sel: [first, second) highlighted (Shift+arrows), or first == second for none.
  HRESULT SetCompositionText(TfEditCookie ec, ITfContext* ctx, const std::wstring& text, unsigned caret,
                             std::pair<unsigned, unsigned> sel = {0, 0}, std::pair<unsigned, unsigned> word = {0, 0});
  HRESULT EndCompositionWith(TfEditCookie ec, ITfContext* ctx, const std::wstring* finalText);
  void DropComposition(const std::wstring& text, int back = 0);
  static void FinishComposition(TfEditCookie ec, ITfContext* ctx, ITfComposition* comp, const std::wstring* finalText);
  // Excel starts editing a cell with the first key: it ends the composition or moves the focus to
  // the cell's editor. That is no end of input: the keys go on in a new composition there.
  bool EnteringEdit();
  void ContinueIn(ITfContext* ctx);    // show the composition kept by EnteringEdit in `ctx`
  void AnchorAtCaretInSession(TfEditCookie ec, ITfContext* ctx);
  bool CheckNextCharInSession(TfEditCookie ec, ITfContext* ctx, wchar_t close);
  bool ComputeRestrictedContext() const;
  void SyncTouchKeyboard(bool hasFocus);
  void LaunchTouchKeyboard(const wchar_t* arg);

  ITfThreadMgr* threadMgr_ = nullptr;
  TfClientId clientId_ = TF_CLIENTID_NULL;
  DWORD activateFlags_ = 0;
  DWORD threadMgrSinkCookie_ = TF_INVALID_COOKIE;
  DWORD threadFocusSinkCookie_ = TF_INVALID_COOKIE;
  TfGuidAtom displayAttrAtom_ = TF_INVALID_GUIDATOM;
  TfGuidAtom displayAttrSelAtom_ = TF_INVALID_GUIDATOM;
  TfGuidAtom displayAttrWordAtom_ = TF_INVALID_GUIDATOM;
  LangBarButton* langBar_ = nullptr;

  ITfComposition* composition_ = nullptr;
  ITfContext* composingCtx_ = nullptr;
  unsigned applySeq_ = 0;              // ApplyResult calls, to drop display updates that come late
  bool excel_ = false;
  unsigned compKeys_ = 0;              // keys of the current composition
  ULONGLONG compStart_ = 0;            // when its first key came
  bool carried_ = false;               // EnteringEdit happened: at most once per composition

  EngineHost engine_;
  CandidateWindow window_;
  ZhuinSettings settings_;
  unsigned long long settingsStamp_ = ~0ULL, wordsStamp_ = ~0ULL, quickStamp_ = ~0ULL;
  ULONGLONG lastReloadCheck_ = 0;
  ITfContext* lastFieldCtx_ = nullptr;
  ULONGLONG lastFieldTick_ = 0;
  int resetPicks_ = 0, resetSentences_ = 0;  // learning-reset counters already applied
  int reloadLearning_ = 0;
  CandidateUIElement* uiElement_ = nullptr;
  CandidateList shownList_;                  // what the candidate window shows (for UI element Show)
  Field field_ = Field::Normal;
  UINT_PTR resumeTimer_ = 0;
  bool fieldKnown_ = false;            // the last CheckField could read the field's kind
  ULONGLONG threadFocusTick_ = 0;      // when this thread last got the focus
  bool fieldOverride_ = false;  // user manually tapped Shift to type Chinese inside a Field::English input
  std::wstring exe_;                         // this program, for the per-program Chinese / English
  bool chinese_ = true;
  bool fullWidthZh_ = false;  // Chinese mode: all printable keys full-width
  bool fullWidthEn_ = false;  // English mode: every printable key
  bool shiftAlone_ = false;
  // English mode, auto-pairing: closing brackets / quotes inserted with their opening one and not
  // typed over yet; and whether the focused document is a "transitory" one (an IMM32 program
  // seen through TSF: the caret cannot be placed reliably, so nothing is paired there).
  int autoClosed_ = 0;
  bool transitory_ = false;
  ITfContext* readableCtx_ = nullptr;  // text before the caret was read here (compared only, not AddRef'd)
  static bool Transitory(ITfContext* ctx);
  bool InsertPair(ITfContext* ctx, wchar_t open);  // "()" with the caret between
  bool StepOver(ITfContext* ctx, wchar_t close);   // the next character is `close`: move past it
  // Moves the caret with arrow key presses (Left / Right), as the user would: programs that
  // ignore an input method's caret placement after a commit (Chromium, terminals) follow them.
  static void PressArrows(WORD vk, int times);
  // A list opened with nothing composed (symbol menu, Ctrl+[, associated phrases): the candidate
  // window goes under the caret.
  void AnchorAtCaret(ITfContext* ctx);
  RECT anchor_ = {};
  HWND viewWnd_ = nullptr;  // the document's window (owner of the candidate window in immersive mode)
  bool immersive_ = false;
  bool restrictedContext_ = false;  // secure mode, non-Default desktop, SYSTEM, AppContainer, or elevated
  bool Immersive() const { return immersive_; }
};
