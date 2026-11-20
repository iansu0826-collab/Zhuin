#include "text_service.h"
#include <shellapi.h>
#include <new>

namespace {

// Runs a lambda as a TSF edit session.
class EditSession : public ITfEditSession {
 public:
  explicit EditSession(std::function<HRESULT(TfEditCookie)> fn) : fn_(std::move(fn)) {}
  virtual ~EditSession() = default;
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_ITfEditSession) {
      *ppv = static_cast<ITfEditSession*>(this);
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
  STDMETHODIMP DoEditSession(TfEditCookie ec) override { return fn_(ec); }

 private:
  LONG refs_ = 1;
  std::function<HRESULT(TfEditCookie)> fn_;
};

template <typename T>
void SafeRelease(T*& p) {
  if (p) {
    p->Release();
    p = nullptr;
  }
}

bool KeyDown(int vk) { return (GetKeyState(vk) & 0x8000) != 0; }

wchar_t ToFull(wchar_t c) {
  if (c == L' ') return 0x3000;
  if (c >= 0x21 && c <= 0x7e) return static_cast<wchar_t>(c + 0xFEE0);
  return c;
}

bool FileExists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

}  // namespace

HRESULT CreateTextService(IUnknown*, REFIID riid, void** ppv) {
  auto* ts = new (std::nothrow) TextService();
  if (!ts) return E_OUTOFMEMORY;
  HRESULT hr = ts->QueryInterface(riid, ppv);
  ts->Release();
  return hr;
}

TextService::TextService() { InterlockedIncrement(&g_dllRefCount); }

TextService::~TextService() { InterlockedDecrement(&g_dllRefCount); }

// ---------------------------------------------------------------- IUnknown

STDMETHODIMP TextService::QueryInterface(REFIID riid, void** ppv) {
  if (!ppv) return E_POINTER;
  *ppv = nullptr;
  if (riid == IID_IUnknown || riid == IID_ITfTextInputProcessor || riid == IID_ITfTextInputProcessorEx) {
    *ppv = static_cast<ITfTextInputProcessorEx*>(this);
  } else if (riid == IID_ITfThreadMgrEventSink) {
    *ppv = static_cast<ITfThreadMgrEventSink*>(this);
  } else if (riid == IID_ITfKeyEventSink) {
    *ppv = static_cast<ITfKeyEventSink*>(this);
  } else if (riid == IID_ITfCompositionSink) {
    *ppv = static_cast<ITfCompositionSink*>(this);
  } else if (riid == IID_ITfDisplayAttributeProvider) {
    *ppv = static_cast<ITfDisplayAttributeProvider*>(this);
  } else {
    return E_NOINTERFACE;
  }
  AddRef();
  return S_OK;
}

STDMETHODIMP_(ULONG) TextService::AddRef() { return InterlockedIncrement(&refs_); }

STDMETHODIMP_(ULONG) TextService::Release() {
  LONG r = InterlockedDecrement(&refs_);
  if (r == 0) delete this;
  return r;
}

// ------------------------------------------------------------- activation

STDMETHODIMP TextService::Activate(ITfThreadMgr* ptim, TfClientId tid) { return ActivateEx(ptim, tid, 0); }

STDMETHODIMP TextService::ActivateEx(ITfThreadMgr* ptim, TfClientId tid, DWORD) {
  threadMgr_ = ptim;
  threadMgr_->AddRef();
  clientId_ = tid;

  settings_ = LoadSettings();
  settingsStamp_ = FileStamp(SettingsPath());
  resetPicks_ = settings_.resetPicks;
  resetSentences_ = settings_.resetSentences;
  chinese_ = settings_.startChinese;
  fullWidthZh_ = settings_.startFullWidth;
  fullWidthEn_ = settings_.startFullWidthEnglish;
  engine_.SetFullWidth(fullWidthZh_);
  window_.SetFontSize(settings_.fontSize);
  window_.SetOnPick([this](int row) { OnPick(row); });
  window_.SetOnPage([this](int delta) { OnPage(delta); });
  window_.SetOnMenu([this](int row) { OnCandidateMenu(row); });
  window_.SetOnExpand([this] {
    if (engine_.ToggleGrid()) UpdateCandidates();
  });
  window_.SetStyle(WindowStyle(settings_));

  ITfKeystrokeMgr* keyMgr = nullptr;
  if (SUCCEEDED(threadMgr_->QueryInterface(IID_ITfKeystrokeMgr, reinterpret_cast<void**>(&keyMgr)))) {
    keyMgr->AdviseKeyEventSink(clientId_, static_cast<ITfKeyEventSink*>(this), TRUE);
    keyMgr->Release();
  }
  ITfSource* source = nullptr;
  if (SUCCEEDED(threadMgr_->QueryInterface(IID_ITfSource, reinterpret_cast<void**>(&source)))) {
    source->AdviseSink(IID_ITfThreadMgrEventSink, static_cast<ITfThreadMgrEventSink*>(this), &threadMgrSinkCookie_);
    source->Release();
  }
  ITfCategoryMgr* cat = nullptr;
  if (SUCCEEDED(CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER, IID_ITfCategoryMgr,
                                 reinterpret_cast<void**>(&cat)))) {
    cat->RegisterGUID(c_guidDisplayAttr, &displayAttrAtom_);
    cat->Release();
  }

  // Language-bar button (中/英 indicator + menu).
  langBar_ = new (std::nothrow) LangBarButton(this);
  if (langBar_) {
    ITfLangBarItemMgr* lb = nullptr;
    if (SUCCEEDED(threadMgr_->QueryInterface(IID_ITfLangBarItemMgr, reinterpret_cast<void**>(&lb)))) {
      lb->AddItem(langBar_);
      lb->Release();
    }
  }
  return S_OK;
}

STDMETHODIMP TextService::Deactivate() {
  AbortAndReset();
  window_.Hide();

  if (threadMgr_) {
    if (langBar_) {
      ITfLangBarItemMgr* lb = nullptr;
      if (SUCCEEDED(threadMgr_->QueryInterface(IID_ITfLangBarItemMgr, reinterpret_cast<void**>(&lb)))) {
        lb->RemoveItem(langBar_);
        lb->Release();
      }
    }
    ITfSource* source = nullptr;
    if (threadMgrSinkCookie_ != TF_INVALID_COOKIE &&
        SUCCEEDED(threadMgr_->QueryInterface(IID_ITfSource, reinterpret_cast<void**>(&source)))) {
      source->UnadviseSink(threadMgrSinkCookie_);
      source->Release();
    }
    threadMgrSinkCookie_ = TF_INVALID_COOKIE;
    ITfKeystrokeMgr* keyMgr = nullptr;
    if (SUCCEEDED(threadMgr_->QueryInterface(IID_ITfKeystrokeMgr, reinterpret_cast<void**>(&keyMgr)))) {
      keyMgr->UnadviseKeyEventSink(clientId_);
      keyMgr->Release();
    }
  }
  if (langBar_) {
    langBar_->Detach();
    SafeRelease(langBar_);
  }
  SafeRelease(threadMgr_);
  clientId_ = TF_CLIENTID_NULL;
  return S_OK;
}

STDMETHODIMP TextService::OnSetFocus(ITfDocumentMgr* focus, ITfDocumentMgr* prev) {
  if (focus != prev) {
    if (engine_.Composing()) AbortAndReset();
    CheckReload();
  }
  return S_OK;
}

// ------------------------------------------------------------ key handling

bool TextService::TranslateKey(WPARAM vk, KeyInfo* out) {
  KeyInfo k;
  if (vk >= 'A' && vk <= 'Z') {
    k.code = static_cast<unsigned>(vk - 'A' + 'a');
  } else if (vk >= '0' && vk <= '9') {
    k.code = static_cast<unsigned>(vk);
  } else {
    switch (vk) {
      case VK_OEM_COMMA: k.code = ','; break;
      case VK_OEM_PERIOD: k.code = '.'; break;
      case VK_OEM_2: k.code = '/'; break;
      case VK_OEM_1: k.code = ';'; break;
      case VK_OEM_MINUS: k.code = '-'; break;
      case VK_OEM_4: k.code = '['; break;
      case VK_OEM_6: k.code = ']'; break;
      case VK_OEM_5: k.code = '\\'; break;
      case VK_OEM_3: k.code = '`'; break;
      case VK_OEM_7: k.code = '\''; break;
      case VK_SPACE: k.code = ' '; break;
      case VK_RETURN: k.code = ZHUIN_KEY_ENTER; break;
      case VK_ESCAPE: k.code = ZHUIN_KEY_ESC; break;
      case VK_BACK: k.code = ZHUIN_KEY_BACKSPACE; break;
      case VK_DELETE: k.code = ZHUIN_KEY_DELETE; break;
      case VK_LEFT: k.code = ZHUIN_KEY_LEFT; break;
      case VK_RIGHT: k.code = ZHUIN_KEY_RIGHT; break;
      case VK_UP: k.code = ZHUIN_KEY_UP; break;
      case VK_DOWN: k.code = ZHUIN_KEY_DOWN; break;
      case VK_HOME: k.code = ZHUIN_KEY_HOME; break;
      case VK_END: k.code = ZHUIN_KEY_END; break;
      case VK_PRIOR: k.code = ZHUIN_KEY_PAGEUP; break;
      case VK_NEXT: k.code = ZHUIN_KEY_PAGEDOWN; break;
      case VK_TAB: k.code = ZHUIN_KEY_TAB; break;
      default: return false;
    }
  }
  k.shift = KeyDown(VK_SHIFT);
  *out = k;
  return true;
}

wchar_t TextService::ToChar(WPARAM vk, LPARAM lp) {
  BYTE state[256];
  if (!GetKeyboardState(state)) return 0;
  WCHAR buf[8] = {};
  UINT scan = static_cast<UINT>((lp >> 16) & 0xff);
  int n = ToUnicodeEx(static_cast<UINT>(vk), scan, state, buf, 8, 0x4, GetKeyboardLayout(0));
  return n == 1 ? buf[0] : 0;
}

// Decides what a key press means, without side effects (used by both Test and Down).
TextService::Act TextService::Decide(WPARAM vk, LPARAM lp, KeyInfo* key, wchar_t* wide) {
  bool ctrl = KeyDown(VK_CONTROL), alt = KeyDown(VK_MENU);
  bool win = KeyDown(VK_LWIN) || KeyDown(VK_RWIN), shift = KeyDown(VK_SHIFT);

  if (shift && !ctrl && !alt && !win && vk == VK_SPACE) return Act::ToggleWidth;
  // Ctrl(+Shift)+punctuation key: Chinese punctuation (ASUS Smart Input style).
  if (chinese_ && ctrl && !alt && !win) {
    KeyInfo k;
    if (TranslateKey(vk, &k) && k.code >= 0x20 && k.code < 0x7f && engine_.WouldHandleCtrl(k.code, k.shift)) {
      *key = k;
      return Act::CtrlPunct;
    }
    return Act::None;
  }
  if (ctrl || alt || win) return Act::None;

  if (!chinese_) {
    if (fullWidthEn_) {
      wchar_t ch = ToChar(vk, lp);
      if (ch >= 0x20 && ch <= 0x7e) {
        *wide = ToFull(ch);
        return Act::WidthChar;
      }
    }
    return Act::None;
  }

  KeyInfo k;
  if (!TranslateKey(vk, &k)) return Act::None;
  if (engine_.WouldHandle(k.code, k.shift)) {
    *key = k;
    return Act::Engine;
  }
  return Act::None;
}

STDMETHODIMP TextService::OnTestKeyDown(ITfContext*, WPARAM wp, LPARAM lp, BOOL* eaten) {
  if (!eaten) return E_INVALIDARG;
  KeyInfo k;
  wchar_t w = 0;
  *eaten = (wp != VK_SHIFT && Decide(wp, lp, &k, &w) != Act::None) ? TRUE : FALSE;
  return S_OK;
}

STDMETHODIMP TextService::OnKeyDown(ITfContext* ctx, WPARAM wp, LPARAM lp, BOOL* eaten) {
  if (!eaten) return E_INVALIDARG;
  *eaten = FALSE;
  shiftAlone_ = (wp == VK_SHIFT);
  if (wp == VK_SHIFT || wp == VK_CONTROL || wp == VK_MENU) return S_OK;

  CheckReload();
  KeyInfo k;
  wchar_t wide = 0;
  switch (Decide(wp, lp, &k, &wide)) {
    case Act::None:
      // A key the IME does not take while associated phrases are shown: close the list.
      if (engine_.Choosing() && !engine_.Composing()) {
        engine_.Reset();
        window_.Hide();
      }
      return S_OK;
    case Act::CtrlPunct: {
      bool handled = engine_.CtrlKey(k.code, k.shift);
      ApplyResult(ctx);
      *eaten = handled ? TRUE : FALSE;
      return S_OK;
    }
    case Act::ToggleWidth:
      ToggleFullWidth();
      *eaten = TRUE;
      return S_OK;
    case Act::WidthChar:
      InsertText(ctx, std::wstring(1, wide));
      *eaten = TRUE;
      return S_OK;
    case Act::Engine: {
      bool handled = engine_.Key(k.code, k.shift);
      ApplyResult(ctx);
      *eaten = handled ? TRUE : FALSE;
      return S_OK;
    }
  }
  return S_OK;
}

STDMETHODIMP TextService::OnTestKeyUp(ITfContext*, WPARAM, LPARAM, BOOL* eaten) {
  if (eaten) *eaten = FALSE;
  return S_OK;
}

STDMETHODIMP TextService::OnKeyUp(ITfContext*, WPARAM wp, LPARAM, BOOL* eaten) {
  if (eaten) *eaten = FALSE;
  if (wp == VK_SHIFT && shiftAlone_) {
    shiftAlone_ = false;  // a lone Shift tap toggles Chinese / English
    ToggleChinese();
  }
  return S_OK;
}

// ----------------------------------------------------------------- modes

void TextService::ToggleChinese() {
  if (engine_.Composing()) AbortAndReset();
  if (engine_.Choosing()) {  // associated phrases
    engine_.Reset();
    window_.Hide();
  }
  chinese_ = !chinese_;
  if (langBar_) langBar_->Update();
}

void TextService::TogglePunct() {
  settings_.chinesePunct = !settings_.chinesePunct;
  engine_.ApplySettings(settings_);
  if (langBar_) langBar_->Update();
}

void TextService::ToggleFullWidth() {
  // Each mode has its own width: toggle the one in use.
  if (chinese_) {
    fullWidthZh_ = !fullWidthZh_;
    engine_.SetFullWidth(fullWidthZh_);
  } else {
    fullWidthEn_ = !fullWidthEn_;
  }
  if (langBar_) langBar_->Update();
}

void TextService::OpenSettings() {
  // Already open: bring it to the front instead of opening a second window.
  if (HWND w = FindWindowW(L"ZhuinSettings", nullptr)) {
    if (IsIconic(w)) ShowWindow(w, SW_RESTORE);
    SetForegroundWindow(w);
    return;
  }
  std::wstring dir = ModuleDir();
  std::wstring exe = dir + L"\\zhuin_settings.exe";
  if (!FileExists(exe)) exe = dir + L"\\..\\x64\\zhuin_settings.exe";
  ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void TextService::OpenUserWords() { OpenUserWordsFile(); }

void TextService::CheckReload() {
  unsigned long long st = FileStamp(SettingsPath());
  if (st != settingsStamp_) {
    settingsStamp_ = st;
    settings_ = LoadSettings();
    window_.SetFontSize(settings_.fontSize);
    window_.SetStyle(WindowStyle(settings_));
    engine_.ApplySettings(settings_);
    // The settings program cleared learning data: forget it in this process too.
    const bool picks = settings_.resetPicks != resetPicks_, sentences = settings_.resetSentences != resetSentences_;
    if (picks || sentences) engine_.ResetLearning(picks, sentences);
    resetPicks_ = settings_.resetPicks;
    resetSentences_ = settings_.resetSentences;
  }
  unsigned long long wt = FileStamp(UserWordsPath());
  if (wt != wordsStamp_) {
    wordsStamp_ = wt;
    engine_.ReloadUserWords();
  }
}

// -------------------------------------------------------------- rendering

namespace {
void CopyToClipboard(const std::wstring& text) {
  if (!OpenClipboard(nullptr)) return;
  EmptyClipboard();
  size_t bytes = (text.size() + 1) * sizeof(wchar_t);
  if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
    if (void* p = GlobalLock(mem)) {
      memcpy(p, text.c_str(), bytes);
      GlobalUnlock(mem);
      if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
    } else {
      GlobalFree(mem);
    }
  }
  CloseClipboard();
}
}  // namespace

void TextService::ApplyResult(ITfContext* ctx) {
  std::wstring clip = engine_.Clipboard();  // "copy" from a candidate's right-click actions
  if (!clip.empty()) CopyToClipboard(clip);
  std::wstring commit = engine_.TakeCommit();
  bool composing = engine_.Composing();

  if (!commit.empty()) {
    Run(ctx, [this, ctx, commit](TfEditCookie ec) { return EndCompositionWith(ec, ctx, &commit); });
  }
  if (composing) {
    std::wstring pre = engine_.Preedit();
    unsigned caret = engine_.Cursor();
    Run(ctx, [this, ctx, pre, caret](TfEditCookie ec) { return SetCompositionText(ec, ctx, pre, caret); });
  } else if (commit.empty() && composition_) {
    std::wstring empty;
    Run(ctx, [this, ctx, empty](TfEditCookie ec) { return EndCompositionWith(ec, ctx, &empty); });
  }
  UpdateCandidates();
}

void TextService::UpdateCandidates() {
  if (engine_.Choosing()) {
    EngineHost::Page pg = engine_.GetPage();
    CandidateList list;
    list.rows = std::move(pg.rows);
    list.infos = std::move(pg.infos);
    list.selected = static_cast<int>(pg.selected);
    list.page = static_cast<int>(pg.page);
    list.pages = static_cast<int>(pg.pages);
    list.gridCols = static_cast<int>(pg.gridCols);
    list.title = std::move(pg.title);
    list.reading = std::move(pg.reading);
    window_.Show(anchor_, list);
  } else {
    window_.Hide();
  }
}

void TextService::InsertText(ITfContext* ctx, const std::wstring& text) {
  Run(ctx, [this, ctx, text](TfEditCookie ec) { return EndCompositionWith(ec, ctx, &text); });
}

ITfContext* TextService::FocusContext() {
  if (composingCtx_) {
    composingCtx_->AddRef();
    return composingCtx_;
  }
  if (!threadMgr_) return nullptr;
  ITfDocumentMgr* dim = nullptr;
  ITfContext* ctx = nullptr;
  if (SUCCEEDED(threadMgr_->GetFocus(&dim)) && dim) {
    dim->GetTop(&ctx);
    dim->Release();
  }
  return ctx;
}

void TextService::OnPick(int row) {
  ITfContext* ctx = FocusContext();
  if (!ctx) return;
  engine_.SelectRow(static_cast<unsigned>(row));
  // We are in a window message, not a key event: the document is not locked, so edits are async.
  asyncEdit_ = true;
  ApplyResult(ctx);
  asyncEdit_ = false;
  ctx->Release();
}

CandidateWindow::Style TextService::WindowStyle(const ZhuinSettings& s) {
  CandidateWindow::Style st;
  st.horizontal = s.layout == 1;
  st.showReading = s.showReading;
  st.groups = s.groups;
  st.markers = s.markers;
  st.zoom = s.zoom;
  st.theme = s.theme == 1 ? CandidateWindow::Theme::Light
             : s.theme == 2 ? CandidateWindow::Theme::Dark
                            : CandidateWindow::Theme::Auto;
  return st;
}

void TextService::OnPage(int delta) {
  if (engine_.TurnPage(delta)) UpdateCandidates();  // only the list changes
}

void TextService::OnCandidateMenu(int row) {
  if (engine_.CandidateMenu(static_cast<unsigned>(row))) UpdateCandidates();
}

void TextService::AbortAndReset() {
  // Focus moved or the IME is going away: keep what the user typed.
  engine_.Flush();
  std::wstring text = engine_.TakeCommit();
  window_.Hide();
  if (composition_ && composingCtx_) {
    ITfContext* ctx = composingCtx_;
    ctx->AddRef();
    Run(ctx, [this, ctx, text](TfEditCookie ec) { return EndCompositionWith(ec, ctx, &text); });
    ctx->Release();
  }
  SafeRelease(composition_);
  SafeRelease(composingCtx_);
}

STDMETHODIMP TextService::OnCompositionTerminated(TfEditCookie, ITfComposition*) {
  // The application ended our composition (e.g. the user clicked elsewhere).
  engine_.Reset();
  window_.Hide();
  SafeRelease(composition_);
  SafeRelease(composingCtx_);
  return S_OK;
}

// ------------------------------------------------------------ TSF plumbing

HRESULT TextService::Run(ITfContext* ctx, std::function<HRESULT(TfEditCookie)> fn) {
  if (!ctx) return E_INVALIDARG;
  DWORD flags = TF_ES_SYNC | TF_ES_READWRITE;
  if (asyncEdit_) {
    // Runs later (or now if possible): keep the context alive until then.
    flags = TF_ES_ASYNCDONTCARE | TF_ES_READWRITE;
    ctx->AddRef();
    fn = [inner = std::move(fn), ctx](TfEditCookie ec) {
      HRESULT r = inner(ec);
      ctx->Release();
      return r;
    };
  }
  auto* session = new (std::nothrow) EditSession(std::move(fn));
  if (!session) return E_OUTOFMEMORY;
  HRESULT sessionHr = E_FAIL;
  HRESULT hr = ctx->RequestEditSession(clientId_, session, flags, &sessionHr);
  session->Release();
  return SUCCEEDED(hr) ? sessionHr : hr;
}

HRESULT TextService::SetCompositionText(TfEditCookie ec, ITfContext* ctx, const std::wstring& text, unsigned caret) {
  HRESULT hr = S_OK;
  ITfRange* range = nullptr;

  if (!composition_) {
    ITfInsertAtSelection* insert = nullptr;
    hr = ctx->QueryInterface(IID_ITfInsertAtSelection, reinterpret_cast<void**>(&insert));
    if (FAILED(hr)) return hr;
    hr = insert->InsertTextAtSelection(ec, TF_IAS_QUERYONLY, nullptr, 0, &range);
    insert->Release();
    if (FAILED(hr) || !range) return FAILED(hr) ? hr : E_FAIL;

    ITfContextComposition* cc = nullptr;
    hr = ctx->QueryInterface(IID_ITfContextComposition, reinterpret_cast<void**>(&cc));
    if (SUCCEEDED(hr)) {
      hr = cc->StartComposition(ec, range, static_cast<ITfCompositionSink*>(this), &composition_);
      cc->Release();
    }
    range->Release();
    range = nullptr;
    if (FAILED(hr) || !composition_) return FAILED(hr) ? hr : E_FAIL;
    composingCtx_ = ctx;
    composingCtx_->AddRef();
  }

  hr = composition_->GetRange(&range);
  if (FAILED(hr) || !range) return FAILED(hr) ? hr : E_FAIL;

  hr = range->SetText(ec, 0, text.c_str(), static_cast<LONG>(text.size()));
  if (SUCCEEDED(hr)) {
    // Underline the composition.
    ITfProperty* prop = nullptr;
    if (displayAttrAtom_ != TF_INVALID_GUIDATOM && SUCCEEDED(ctx->GetProperty(GUID_PROP_ATTRIBUTE, &prop))) {
      VARIANT v;
      VariantInit(&v);
      v.vt = VT_I4;
      v.lVal = static_cast<LONG>(displayAttrAtom_);
      prop->SetValue(ec, range, &v);
      prop->Release();
    }
    // Caret inside the composition.
    ITfRange* pos = nullptr;
    if (SUCCEEDED(range->Clone(&pos)) && pos) {
      pos->Collapse(ec, TF_ANCHOR_START);
      if (caret > 0) {
        LONG moved = 0;
        pos->ShiftEnd(ec, static_cast<LONG>(caret), &moved, nullptr);
        pos->Collapse(ec, TF_ANCHOR_END);
      }
      TF_SELECTION sel = {};
      sel.range = pos;
      sel.style.ase = TF_AE_NONE;
      sel.style.fInterimChar = FALSE;
      ctx->SetSelection(ec, 1, &sel);
      pos->Release();
    }
    // Where the candidate window should go.
    ITfContextView* view = nullptr;
    if (SUCCEEDED(ctx->GetActiveView(&view)) && view) {
      RECT rc = {};
      BOOL clipped = FALSE;
      if (SUCCEEDED(view->GetTextExt(ec, range, &rc, &clipped))) anchor_ = rc;
      view->Release();
    }
  }
  range->Release();
  return hr;
}

// Replaces the composition text with *finalText (if given), clears the underline and ends the composition.
HRESULT TextService::EndCompositionWith(TfEditCookie ec, ITfContext* ctx, const std::wstring* finalText) {
  if (!composition_) {
    // Not composing (e.g. direct punctuation): insert at the selection.
    if (finalText && !finalText->empty()) {
      ITfInsertAtSelection* insert = nullptr;
      if (SUCCEEDED(ctx->QueryInterface(IID_ITfInsertAtSelection, reinterpret_cast<void**>(&insert)))) {
        ITfRange* range = nullptr;
        insert->InsertTextAtSelection(ec, 0, finalText->c_str(), static_cast<LONG>(finalText->size()), &range);
        SafeRelease(range);
        insert->Release();
      }
    }
    return S_OK;
  }

  ITfRange* range = nullptr;
  if (SUCCEEDED(composition_->GetRange(&range)) && range) {
    if (finalText) range->SetText(ec, 0, finalText->c_str(), static_cast<LONG>(finalText->size()));
    ITfProperty* prop = nullptr;
    if (SUCCEEDED(ctx->GetProperty(GUID_PROP_ATTRIBUTE, &prop))) {
      prop->Clear(ec, range);
      prop->Release();
    }
    // Move the caret after the committed text.
    ITfRange* end = nullptr;
    if (SUCCEEDED(range->Clone(&end)) && end) {
      end->Collapse(ec, TF_ANCHOR_END);
      TF_SELECTION sel = {};
      sel.range = end;
      sel.style.ase = TF_AE_NONE;
      sel.style.fInterimChar = FALSE;
      ctx->SetSelection(ec, 1, &sel);
      end->Release();
    }
    range->Release();
  }
  composition_->EndComposition(ec);
  SafeRelease(composition_);
  SafeRelease(composingCtx_);
  return S_OK;
}
