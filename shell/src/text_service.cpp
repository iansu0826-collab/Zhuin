#include "text_service.h"
#include <new>

namespace {

// Runs a lambda as a TSF edit session.
class EditSession : public ITfEditSession {
 public:
  explicit EditSession(std::function<HRESULT(TfEditCookie)> fn) : fn_(std::move(fn)) {}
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

constexpr unsigned kNBest = 9;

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

  // Key events.
  ITfKeystrokeMgr* keyMgr = nullptr;
  if (SUCCEEDED(threadMgr_->QueryInterface(IID_ITfKeystrokeMgr, reinterpret_cast<void**>(&keyMgr)))) {
    keyMgr->AdviseKeyEventSink(clientId_, static_cast<ITfKeyEventSink*>(this), TRUE);
    keyMgr->Release();
  }
  // Focus changes.
  ITfSource* source = nullptr;
  if (SUCCEEDED(threadMgr_->QueryInterface(IID_ITfSource, reinterpret_cast<void**>(&source)))) {
    source->AdviseSink(IID_ITfThreadMgrEventSink, static_cast<ITfThreadMgrEventSink*>(this), &threadMgrSinkCookie_);
    source->Release();
  }
  // Atom for our display attribute (underline).
  ITfCategoryMgr* cat = nullptr;
  if (SUCCEEDED(CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER, IID_ITfCategoryMgr,
                                 reinterpret_cast<void**>(&cat)))) {
    cat->RegisterGUID(c_guidDisplayAttr, &displayAttrAtom_);
    cat->Release();
  }
  return S_OK;
}

STDMETHODIMP TextService::Deactivate() {
  AbortAndReset();
  HideCandidates();

  if (threadMgr_) {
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
  SafeRelease(threadMgr_);
  clientId_ = TF_CLIENTID_NULL;
  return S_OK;
}

STDMETHODIMP TextService::OnSetFocus(ITfDocumentMgr* focus, ITfDocumentMgr* prev) {
  if (focus != prev && Composing()) AbortAndReset();
  return S_OK;
}

// ------------------------------------------------------------ key mapping

// Standard (Dachen) layout: the key *position* determines the symbol, so we
// translate virtual keys to the US-QWERTY character the engine expects.
char TextService::KeyToChar(WPARAM vk) {
  if (vk >= 'A' && vk <= 'Z') return static_cast<char>(vk - 'A' + 'a');
  if (vk >= '0' && vk <= '9') return static_cast<char>(vk);
  switch (vk) {
    case VK_OEM_COMMA: return ',';
    case VK_OEM_PERIOD: return '.';
    case VK_OEM_2: return '/';
    case VK_OEM_1: return ';';
    case VK_OEM_MINUS: return '-';
  }
  return 0;
}

bool TextService::WouldEat(WPARAM vk) const {
  if (!chinese_) return false;
  if (KeyDown(VK_CONTROL) || KeyDown(VK_MENU) || KeyDown(VK_LWIN) || KeyDown(VK_RWIN)) return false;
  bool shift = KeyDown(VK_SHIFT);
  if (!Composing()) {
    // Idle: only start composing on a plain Bopomofo key.
    return !shift && KeyToChar(vk) != 0;
  }
  if (KeyToChar(vk) != 0) return true;  // shift+key while composing is handled in Handle()
  switch (vk) {
    case VK_SPACE:
    case VK_RETURN:
    case VK_ESCAPE:
    case VK_BACK:
    case VK_UP:
    case VK_DOWN:
    case VK_LEFT:
    case VK_RIGHT:
      return true;
  }
  return false;
}

STDMETHODIMP TextService::OnTestKeyDown(ITfContext*, WPARAM wp, LPARAM, BOOL* eaten) {
  if (!eaten) return E_INVALIDARG;
  *eaten = WouldEat(wp) ? TRUE : FALSE;
  return S_OK;
}

STDMETHODIMP TextService::OnKeyDown(ITfContext* ctx, WPARAM wp, LPARAM, BOOL* eaten) {
  if (!eaten) return E_INVALIDARG;
  shiftAlone_ = (wp == VK_SHIFT);
  *eaten = FALSE;
  if (wp == VK_SHIFT || !WouldEat(wp)) return S_OK;
  *eaten = TRUE;
  Handle(ctx, wp);
  return S_OK;
}

STDMETHODIMP TextService::OnTestKeyUp(ITfContext*, WPARAM, LPARAM, BOOL* eaten) {
  if (eaten) *eaten = FALSE;
  return S_OK;
}

STDMETHODIMP TextService::OnKeyUp(ITfContext* ctx, WPARAM wp, LPARAM, BOOL* eaten) {
  if (eaten) *eaten = FALSE;
  if (wp == VK_SHIFT && shiftAlone_) {
    // A lone Shift tap toggles Chinese / English.
    shiftAlone_ = false;
    if (Composing()) Commit(ctx, 0);
    chinese_ = !chinese_;
  }
  return S_OK;
}

// ------------------------------------------------------------- key actions

void TextService::Handle(ITfContext* ctx, WPARAM vk) {
  char ch = KeyToChar(vk);

  if (candMode_) {
    int n = static_cast<int>(cands_.size());
    if (ch >= '1' && ch <= '9') {
      int idx = ch - '1';
      if (idx < n) Commit(ctx, idx);
      return;
    }
    switch (vk) {
      case VK_SPACE:
      case VK_DOWN:
      case VK_RIGHT:
        sel_ = (sel_ + 1) % n;
        ShowCandidates();
        return;
      case VK_UP:
      case VK_LEFT:
        sel_ = (sel_ + n - 1) % n;
        ShowCandidates();
        return;
      case VK_RETURN:
        Commit(ctx, sel_);
        return;
      case VK_ESCAPE:
        candMode_ = false;
        HideCandidates();
        return;
      case VK_BACK:
        candMode_ = false;
        HideCandidates();
        break;  // fall through to ordinary Backspace handling below
      default:
        if (ch) {  // typing on: accept the highlighted candidate, start a new one
          Commit(ctx, sel_);
          keys_.push_back(ch);
          Refresh(ctx);
        }
        return;
    }
  }

  if (vk == VK_BACK) {
    if (!keys_.empty()) keys_.pop_back();
    if (keys_.empty()) {
      Cancel(ctx);
    } else {
      Refresh(ctx);
    }
    return;
  }
  if (vk == VK_ESCAPE) {
    Cancel(ctx);
    return;
  }
  if (vk == VK_RETURN) {
    if (!cands_.empty()) Commit(ctx, 0);
    return;
  }
  if (vk == VK_SPACE) {
    if (engine_.Pending(keys_)) {
      keys_.push_back(' ');  // Space = first tone
      Refresh(ctx);
    } else if (!cands_.empty()) {
      candMode_ = true;
      sel_ = cands_.size() > 1 ? 1 : 0;
      ShowCandidates();
    }
    return;
  }
  if (vk == VK_DOWN) {
    if (!cands_.empty()) {
      candMode_ = true;
      sel_ = 0;
      ShowCandidates();
    }
    return;
  }
  if (ch) {
    if (KeyDown(VK_SHIFT)) {  // Shift+key while composing: commit, then let it type normally
      Commit(ctx, 0);
      return;
    }
    keys_.push_back(ch);
    Refresh(ctx);
  }
}

void TextService::Refresh(ITfContext* ctx) {
  cands_ = engine_.Convert(keys_, kNBest);
  if (cands_.empty()) {
    // Engine unavailable: show the raw keys so the user is not left blind.
    cands_.push_back(std::wstring(keys_.begin(), keys_.end()));
  }
  sel_ = 0;
  candMode_ = false;
  HideCandidates();
  std::wstring text = cands_[0];
  Run(ctx, [this, ctx, text](TfEditCookie ec) { return SetCompositionText(ec, ctx, text); });
}

void TextService::Commit(ITfContext* ctx, int index) {
  if (index < 0 || index >= static_cast<int>(cands_.size())) index = 0;
  if (cands_.empty()) return;
  std::wstring text = cands_[index];
  engine_.Commit(static_cast<unsigned>(index));
  keys_.clear();
  cands_.clear();
  candMode_ = false;
  HideCandidates();
  Run(ctx, [this, ctx, text](TfEditCookie ec) { return EndCompositionWith(ec, ctx, &text); });
}

void TextService::Cancel(ITfContext* ctx) {
  keys_.clear();
  cands_.clear();
  candMode_ = false;
  HideCandidates();
  std::wstring empty;
  Run(ctx, [this, ctx, empty](TfEditCookie ec) { return EndCompositionWith(ec, ctx, &empty); });
}

void TextService::AbortAndReset() {
  // Focus moved or the IME is going away: keep what is on screen, end the composition.
  keys_.clear();
  cands_.clear();
  candMode_ = false;
  HideCandidates();
  if (composition_ && composingCtx_) {
    ITfContext* ctx = composingCtx_;
    ctx->AddRef();
    Run(ctx, [this, ctx](TfEditCookie ec) { return EndCompositionWith(ec, ctx, nullptr); });
    ctx->Release();
  }
  SafeRelease(composition_);
  SafeRelease(composingCtx_);
}

void TextService::ShowCandidates() { window_.Show(anchor_, cands_, sel_); }

void TextService::HideCandidates() { window_.Hide(); }

STDMETHODIMP TextService::OnCompositionTerminated(TfEditCookie, ITfComposition*) {
  // The application ended our composition (e.g. the user clicked elsewhere).
  keys_.clear();
  cands_.clear();
  candMode_ = false;
  HideCandidates();
  SafeRelease(composition_);
  SafeRelease(composingCtx_);
  return S_OK;
}

// ------------------------------------------------------------ TSF plumbing

HRESULT TextService::Run(ITfContext* ctx, std::function<HRESULT(TfEditCookie)> fn) {
  if (!ctx) return E_INVALIDARG;
  auto* session = new (std::nothrow) EditSession(std::move(fn));
  if (!session) return E_OUTOFMEMORY;
  HRESULT sessionHr = E_FAIL;
  HRESULT hr = ctx->RequestEditSession(clientId_, session, TF_ES_SYNC | TF_ES_READWRITE, &sessionHr);
  session->Release();
  return SUCCEEDED(hr) ? sessionHr : hr;
}

HRESULT TextService::SetCompositionText(TfEditCookie ec, ITfContext* ctx, const std::wstring& text) {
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
    // Caret at the end of the composition.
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
    // Remember where the candidate window should go.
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
    // Not composing (e.g. committing with nothing on screen): insert directly.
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
