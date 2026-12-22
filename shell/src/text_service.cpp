#include "text_service.h"
#include "keyboard_ipc.h"
#include "trace.h"
#include <inputscope.h>
#include <shellapi.h>
#include <memory>
#include <new>
#include <vector>

namespace {

// Runs a lambda as a TSF edit session; keeps DLL refcount, optional owner and context alive until released.
class EditSession : public ITfEditSession {
 public:
  EditSession(std::function<HRESULT(TfEditCookie)> fn, IUnknown* holdOwner = nullptr, ITfContext* holdCtx = nullptr)
      : fn_(std::move(fn)), holdOwner_(holdOwner), holdCtx_(holdCtx) {
    InterlockedIncrement(&g_dllRefCount);
    if (holdOwner_) holdOwner_->AddRef();
    if (holdCtx_) holdCtx_->AddRef();
  }
  virtual ~EditSession() {
    if (holdCtx_) holdCtx_->Release();
    if (holdOwner_) holdOwner_->Release();
    InterlockedDecrement(&g_dllRefCount);
  }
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
  IUnknown* holdOwner_ = nullptr;
  ITfContext* holdCtx_ = nullptr;
};

// From msctf itself: in a program that never initialised COM, CoCreateInstance fails.
ITfCategoryMgr* CreateCategoryMgr() {
  ITfCategoryMgr* cat = nullptr;
  using Create = HRESULT(WINAPI*)(ITfCategoryMgr**);
  HMODULE ctf = GetModuleHandleW(L"msctf.dll");
  auto create = ctf ? reinterpret_cast<Create>(reinterpret_cast<void*>(GetProcAddress(ctf, "TF_CreateCategoryMgr"))) : nullptr;
  if (create && SUCCEEDED(create(&cat)) && cat) return cat;
  cat = nullptr;
  if (FAILED(CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER, IID_ITfCategoryMgr,
                              reinterpret_cast<void**>(&cat))))
    return nullptr;
  return cat;
}

void CaretAtEnd(TfEditCookie ec, ITfContext* ctx, ITfRange* range) {
  ITfRange* end = nullptr;
  if (FAILED(range->Clone(&end)) || !end) return;
  end->Collapse(ec, TF_ANCHOR_END);
  TF_SELECTION sel = {};
  sel.range = end;
  sel.style.ase = TF_AE_NONE;
  sel.style.fInterimChar = FALSE;
  ctx->SetSelection(ec, 1, &sel);
  end->Release();
}

bool SameObject(IUnknown* a, IUnknown* b) {
  if (!a || !b) return a == b;
  IUnknown *ua = nullptr, *ub = nullptr;
  a->QueryInterface(IID_IUnknown, reinterpret_cast<void**>(&ua));
  b->QueryInterface(IID_IUnknown, reinterpret_cast<void**>(&ub));
  const bool same = ua == ub;
  if (ua) ua->Release();
  if (ub) ub->Release();
  return same;
}

// Removes the underline: a program that ends the composition itself keeps the text as it is.
void ClearUnderline(TfEditCookie ec, ITfContext* ctx, ITfRange* range) {
  ITfProperty* prop = nullptr;
  if (ctx && SUCCEEDED(ctx->GetProperty(GUID_PROP_ATTRIBUTE, &prop)) && prop) {
    prop->Clear(ec, range);
    prop->Release();
  }
}

bool IsProcessElevatedOrSystem() {
  static const bool restricted = []() -> bool {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return true;
    bool res = false;
    TOKEN_ELEVATION elev = {};
    DWORD sz = sizeof(elev);
    if (GetTokenInformation(tok, TokenElevation, &elev, sizeof(elev), &sz) && elev.TokenIsElevated) res = true;
    if (!res) {
      BYTE sidBuf[SECURITY_MAX_SID_SIZE];
      DWORD sidSize = sizeof(sidBuf);
      if (CreateWellKnownSid(WinLocalSystemSid, nullptr, sidBuf, &sidSize)) {
        BYTE userBuf[256];
        DWORD userSz = sizeof(userBuf);
        if (GetTokenInformation(tok, TokenUser, userBuf, sizeof(userBuf), &userSz)) {
          auto* tu = reinterpret_cast<TOKEN_USER*>(userBuf);
          if (tu->User.Sid && EqualSid(tu->User.Sid, sidBuf)) res = true;
        }
      }
    }
    CloseHandle(tok);
    return res;
  }();
  return restricted;
}

bool IsDefaultDesktop() {
  HDESK desk = GetThreadDesktop(GetCurrentThreadId());
  if (!desk) return false;
  wchar_t name[128] = {};
  DWORD needed = 0;
  if (!GetUserObjectInformationW(desk, UOI_NAME, name, sizeof(name), &needed)) return false;
  return _wcsicmp(name, L"Default") == 0;
}

template <typename T>
void SafeRelease(T*& p) {
  if (p) {
    p->Release();
    p = nullptr;
  }
}

bool KeyDown(int vk) { return (GetKeyState(vk) & 0x8000) != 0; }

const ULONG_PTR kInjectedArrow = 0x5A48494E;  // "ZHIN": our own arrow presses (see PressArrows)
bool Injected() { return GetMessageExtraInfo() == static_cast<LPARAM>(kInjectedArrow); }

// English mode auto-pairing: the closing partner of an opening bracket or double quote (also
// full width), or 0.
wchar_t EnglishCloser(wchar_t c) {
  switch (c) {
    case L'(': return L')';
    case L'[': return L']';
    case L'{': return L'}';
    case L'"': return L'"';
    case 0xFF08: return 0xFF09;  // （）
    case 0xFF3B: return 0xFF3D;  // ［］
    case 0xFF5B: return 0xFF5D;  // ｛｝
    case 0xFF02: return 0xFF02;  // ＂
    default: return 0;
  }
}

bool IsEnglishClosing(wchar_t c) {
  return c == L')' || c == L']' || c == L'}' || c == L'"' || c == 0xFF09 || c == 0xFF3D || c == 0xFF5D || c == 0xFF02;
}

wchar_t ToFull(wchar_t c) {
  if (c == L' ') return 0x3000;
  if (c >= 0x21 && c <= 0x7e) return static_cast<wchar_t>(c + 0xFEE0);
  return c;
}

bool FileExists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

// Defined here because not every SDK header set (MinGW) has them.
const GUID kGuidPropInputScope = {0x1713DD5A, 0x68E7, 0x4A5B, {0x9A, 0xF6, 0x59, 0x2A, 0x59, 0x5C, 0x77, 0x8D}};
const IID kIidInputScope = {0xFDE1EAEE, 0x6924, 0x4CDF, {0x91, 0xE7, 0xDA, 0x38, 0xCF, 0xF5, 0x55, 0x9D}};
// Ctrl+Alt+R (reconversion), registered with the keystroke manager: key event sinks do not see
// Alt combinations reliably.
const GUID kGuidReconvertKey = {0xec7f8083, 0xca83, 0x40db, {0xaf, 0x49, 0x06, 0x8a, 0x44, 0x91, 0xfe, 0x50}};
const TF_PRESERVEDKEY kReconvertKey = {'R', TF_MOD_CONTROL | TF_MOD_ALT};
const GUID kGuidTouchKeyboardKey = {0x4a8c3d92, 0x71e4, 0x4b12, {0x9c, 0x35, 0x18, 0x4f, 0x9b, 0x20, 0x7e, 0x11}};
const TF_PRESERVEDKEY kTouchKeyboardKey = {'K', TF_MOD_CONTROL | TF_MOD_ALT};
const GUID kCompartmentKeyboardDisabled = {0x71A5B253, 0x1951, 0x466B, {0x9F, 0xBC, 0x9C, 0x88, 0x08, 0xFA, 0x84, 0xF2}};
const GUID kCompartmentEmptyContext = {0xD7487DBF, 0x804E, 0x41C5, {0x89, 0x4D, 0xAD, 0x96, 0xFD, 0x4E, 0xEA, 0x13}};

// InputScope values (inputscope.h): passwords/PINs, private fields, and English-first fields (E1).
constexpr int kScopeUrl = 1, kScopeFullFilePath = 2, kScopeEmailUser = 4, kScopeEmailSmtp = 5, kScopeLoginName = 6;
constexpr int kScopePassword = 31, kScopePrivate = 61, kScopeNumericPassword = 63, kScopeNumericPin = 64,
              kScopeAlphanumericPin = 65, kScopeAlphanumericPinSet = 66;

bool CompartmentOn(IUnknown* owner, REFGUID guid) {
  ITfCompartmentMgr* mgr = nullptr;
  if (FAILED(owner->QueryInterface(IID_ITfCompartmentMgr, reinterpret_cast<void**>(&mgr))) || !mgr) return false;
  bool on = false;
  ITfCompartment* c = nullptr;
  if (SUCCEEDED(mgr->GetCompartment(guid, &c)) && c) {
    VARIANT v;
    VariantInit(&v);
    if (SUCCEEDED(c->GetValue(&v)) && v.vt == VT_I4 && v.lVal != 0) on = true;
    VariantClear(&v);
    c->Release();
  }
  mgr->Release();
  return on;
}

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
  } else if (riid == IID_ITfThreadFocusSink) {
    *ppv = static_cast<ITfThreadFocusSink*>(this);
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

bool TextService::ComputeRestrictedContext() const {
  if ((activateFlags_ & TF_TMAE_SECUREMODE) != 0) return true;
  if (InAppContainer()) return true;
  if (!IsDefaultDesktop()) return true;
  if (IsProcessElevatedOrSystem()) return true;
  return false;
}

STDMETHODIMP TextService::Activate(ITfThreadMgr* ptim, TfClientId tid) { return ActivateEx(ptim, tid, 0); }

STDMETHODIMP TextService::ActivateEx(ITfThreadMgr* ptim, TfClientId tid, DWORD flags) {
  threadMgr_ = ptim;
  threadMgr_->AddRef();
  clientId_ = tid;
  activateFlags_ = flags;
  restrictedContext_ = ComputeRestrictedContext();
  immersive_ = false;
  ITfThreadMgrEx* ex = nullptr;
  if (SUCCEEDED(threadMgr_->QueryInterface(IID_ITfThreadMgrEx, reinterpret_cast<void**>(&ex))) && ex) {
    DWORD activeFlags = 0;
    if (SUCCEEDED(ex->GetActiveFlags(&activeFlags))) immersive_ = (activeFlags & TF_TMF_IMMERSIVEMODE) != 0;
    ex->Release();
  }

  settings_ = LoadSettings();
  settingsStamp_ = FileStamp(SettingsPath());
  wordsStamp_ = FileStamp(UserWordsPath());
  quickStamp_ = FileStamp(QuickTextPath());
  lastReloadCheck_ = GetTickCount64();
  resetPicks_ = settings_.resetPicks;
  resetSentences_ = settings_.resetSentences;
  reloadLearning_ = settings_.reloadLearning;
  exe_ = CurrentExeName();
  excel_ = _wcsicmp(exe_.c_str(), L"excel.exe") == 0;
  chinese_ = settings_.startChinese;
  if (settings_.appModes) {  // this program's own mode, remembered or English for terminals / editors
    const int mode = LoadAppMode(exe_);
    if (mode >= 0) chinese_ = mode == 1;
    else if (EnglishByDefault(exe_)) chinese_ = false;
  }
  fullWidthZh_ = settings_.startFullWidth;
  fullWidthEn_ = settings_.startFullWidthEnglish;
  engine_.SetFullWidth(fullWidthZh_);
  if (restrictedContext_) engine_.SetPrivate(true);
  window_.SetFontSize(settings_.fontSize);
  window_.SetOnPick([this](int row) { OnPick(row); });
  window_.SetOnPage([this](int delta) { OnPage(delta); });
  window_.SetOnMenu([this](int row) { OnCandidateMenu(row); });
  window_.SetOnExpand([this] {
    if (engine_.ToggleGrid()) UpdateCandidates();
  });
  window_.SetStyle(WindowStyle(settings_));
  uiElement_ = new (std::nothrow) CandidateUIElement();
  if (uiElement_) {
    CandidateUIElement::Callbacks cb;
    cb.show = [this](bool on) {
      if (on && engine_.Choosing()) {
        window_.SetOwner(Immersive() ? viewWnd_ : nullptr);
        window_.Show(anchor_, shownList_);
      }
      else window_.Hide();
    };
    cb.pick = [this](int row) { OnPick(row); };
    cb.abort = [this] { OnListAbort(); };
    uiElement_->SetCallbacks(std::move(cb));
  }

  ITfKeystrokeMgr* keyMgr = nullptr;
  if (SUCCEEDED(threadMgr_->QueryInterface(IID_ITfKeystrokeMgr, reinterpret_cast<void**>(&keyMgr)))) {
    keyMgr->AdviseKeyEventSink(clientId_, static_cast<ITfKeyEventSink*>(this), TRUE);
    static const wchar_t kDesc[] = L"\x91CD\x65B0\x8F49\x63DB";  // 重新轉換
    keyMgr->PreserveKey(clientId_, kGuidReconvertKey, &kReconvertKey, kDesc, static_cast<ULONG>(wcslen(kDesc)));
    static const wchar_t kKbDesc[] = L"\x89F8\x63A7\x9375\x76E4";  // 觸控鍵盤
    keyMgr->PreserveKey(clientId_, kGuidTouchKeyboardKey, &kTouchKeyboardKey, kKbDesc, static_cast<ULONG>(wcslen(kKbDesc)));
    keyMgr->Release();
  }
  ITfSource* source = nullptr;
  if (SUCCEEDED(threadMgr_->QueryInterface(IID_ITfSource, reinterpret_cast<void**>(&source)))) {
    source->AdviseSink(IID_ITfThreadMgrEventSink, static_cast<ITfThreadMgrEventSink*>(this), &threadMgrSinkCookie_);
    source->AdviseSink(IID_ITfThreadFocusSink, static_cast<ITfThreadFocusSink*>(this), &threadFocusSinkCookie_);
    source->Release();
  }
  if (ITfCategoryMgr* cat = CreateCategoryMgr()) {
    cat->RegisterGUID(c_guidDisplayAttr, &displayAttrAtom_);
    cat->RegisterGUID(c_guidDisplayAttrSel, &displayAttrSelAtom_);
    cat->RegisterGUID(c_guidDisplayAttrWord, &displayAttrWordAtom_);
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
  if (!restrictedContext_) EngineHost::WarmFileCache();
  SchedulePreload();  // activated with the caret already in a field: no focus change will come for it
  return S_OK;
}

STDMETHODIMP TextService::Deactivate() {
  CancelPreload();
  CancelResume();
  AbortAndReset();
  HideCandidates();
  if (uiElement_) {
    uiElement_->SetCallbacks({});
    SafeRelease(uiElement_);
  }

  if (threadMgr_) {
    if (langBar_) {
      ITfLangBarItemMgr* lb = nullptr;
      if (SUCCEEDED(threadMgr_->QueryInterface(IID_ITfLangBarItemMgr, reinterpret_cast<void**>(&lb)))) {
        lb->RemoveItem(langBar_);
        lb->Release();
      }
    }
    ITfSource* source = nullptr;
    if (SUCCEEDED(threadMgr_->QueryInterface(IID_ITfSource, reinterpret_cast<void**>(&source)))) {
      if (threadMgrSinkCookie_ != TF_INVALID_COOKIE) source->UnadviseSink(threadMgrSinkCookie_);
      if (threadFocusSinkCookie_ != TF_INVALID_COOKIE) source->UnadviseSink(threadFocusSinkCookie_);
      source->Release();
    }
    threadMgrSinkCookie_ = TF_INVALID_COOKIE;
    threadFocusSinkCookie_ = TF_INVALID_COOKIE;
    ITfKeystrokeMgr* keyMgr = nullptr;
    if (SUCCEEDED(threadMgr_->QueryInterface(IID_ITfKeystrokeMgr, reinterpret_cast<void**>(&keyMgr)))) {
      keyMgr->UnpreserveKey(kGuidReconvertKey, &kReconvertKey);
      keyMgr->UnpreserveKey(kGuidTouchKeyboardKey, &kTouchKeyboardKey);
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

STDMETHODIMP TextService::OnSetThreadFocus() {
  // In a window that has just opened this can come after the first keys (see OnCompositionTerminated).
  threadFocusTick_ = GetTickCount64();
  return S_OK;
}

STDMETHODIMP TextService::OnKillThreadFocus() {
  shiftAlone_ = false;
  autoClosed_ = 0;
  if (engine_.Composing() || engine_.Choosing()) {
    AbortAndReset();
  } else {
    HideCandidates();
  }
  SyncTouchKeyboard(false);
  return S_OK;
}

STDMETHODIMP TextService::OnSetFocus(ITfDocumentMgr* focus, ITfDocumentMgr* prev) {
  if (focus != prev) {
    // carried_ with nothing in the document: the editor announced by the last change is here.
    const bool entering = EnteringEdit() || (carried_ && !composition_ && compKeys_ == 1 && engine_.Composing());
    Trace(L"focus change composing=%d keys=%u comp=%p entering=%d", engine_.Composing() ? 1 : 0, compKeys_,
          static_cast<void*>(composition_), entering ? 1 : 0);
    if (entering) {
      carried_ = true;
      DropComposition(L"");
      HideCandidates();
      ITfContext* top = nullptr;
      if (focus && SUCCEEDED(focus->GetTop(&top)) && top) {
        RefreshField(top);
        if (field_ == Field::Secure) engine_.Reset();
        MaybePreload(top);
        ContinueIn(top);
        top->Release();
      }
      return S_OK;
    }
    if (engine_.Composing() || engine_.Choosing()) AbortAndReset();
    engine_.ClearHistory();
    field_ = Field::Normal;  // checked again on focus context and with the next key
    fieldOverride_ = false;
    autoClosed_ = 0;
    lastFieldCtx_ = nullptr;
    readableCtx_ = nullptr;
    Trace(L"focus %p immersive=%d", static_cast<void*>(focus), Immersive() ? 1 : 0);
    engine_.SetPrivate(restrictedContext_);
    CheckReload(true);
    if (focus) {
      ITfContext* top = nullptr;
      if (SUCCEEDED(focus->GetTop(&top)) && top) {
        RefreshField(top);
        PreloadFocused(top);
        top->Release();
      } else {
        SchedulePreload();
      }
      SyncTouchKeyboard(true);
    } else {
      CancelPreload();
      if (langBar_) langBar_->Update();
      SyncTouchKeyboard(false);
    }
    EngineHost::CheckUpgrade();  // a newer version was installed: its engine, without a restart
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
      case VK_OEM_PLUS: k.code = '='; break;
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
  if (field_ == Field::Secure) return Act::None;  // password: every key as typed

  if (shift && !ctrl && !alt && !win && vk == VK_SPACE) return Act::ToggleWidth;
  const bool zh = IsChinese();
  // Ctrl(+Shift)+punctuation key: Chinese punctuation (ASUS Smart Input style).
  if (zh && ctrl && !alt && !win) {
    KeyInfo k;
    if (TranslateKey(vk, &k) && k.code >= 0x20 && k.code < 0x7f && engine_.WouldHandleCtrl(k.code, k.shift)) {
      *key = k;
      return Act::CtrlPunct;
    }
    return Act::None;
  }
  if (ctrl || alt || win) return Act::None;

  if (!zh) {
    // Brackets and double quotes in pairs, like the Chinese mode's（）「」: ( [ { " and their
    // full-width forms. Not ' (the apostrophe of don't), not in IMM32 programs.
    if (settings_.autoPair && !transitory_) {
      wchar_t ch = ToChar(vk, lp);
      if (fullWidthEn_ && ch >= 0x20 && ch <= 0x7e) ch = ToFull(ch);
      // A closing one may step over the partner added before (" is both).
      if (autoClosed_ > 0 && IsEnglishClosing(ch)) {
        *wide = ch;
        return Act::EnglishClose;
      }
      if (EnglishCloser(ch)) {
        *wide = ch;
        return Act::EnglishPair;
      }
    }
    if (fullWidthEn_) {
      wchar_t ch = ToChar(vk, lp);
      if (ch >= 0x20 && ch <= 0x7e) {
        *wide = ToFull(ch);
        return Act::WidthChar;
      }
    }
    return Act::None;
  }

  if (vk == VK_PACKET) {
    if (engine_.Composing() || engine_.Choosing()) return Act::FlushPass;
    return Act::None;
  }
  KeyInfo k;
  if (!TranslateKey(vk, &k)) {
    // Another printable key (numeric keypad, keys of other layouts): in full-width Chinese mode
    // printable ASCII becomes full-width; otherwise while composing, commit first and let the
    // program type it after the text (not inside the composition).
    wchar_t ch = ToChar(vk, lp);
    if (ch >= 0x20 && ch != 0x7f) {
      if (fullWidthZh_ && ch <= 0x7e) {
        *wide = ToFull(ch);
        return Act::WidthChar;
      }
      if (engine_.Composing() || engine_.Choosing()) return Act::FlushPass;
    }
    return Act::None;
  }
  if (engine_.WouldHandle(k.code, k.shift)) {
    *key = k;
    return Act::Engine;
  }
  return Act::None;
}

STDMETHODIMP TextService::OnTestKeyDown(ITfContext* ctx, WPARAM wp, LPARAM lp, BOOL* eaten) {
  if (!eaten) return E_INVALIDARG;
  if (Injected()) {  // our own arrow presses (and the Shift put back around them): the program's
    *eaten = FALSE;
    shiftAlone_ = false;
    return S_OK;
  }
  transitory_ = Transitory(ctx);
  // The caret moved away from the pairs inserted before: closing keys type as usual again.
  if ((wp >= VK_PRIOR && wp <= VK_DOWN) || wp == VK_RETURN || wp == VK_TAB || wp == VK_ESCAPE) autoClosed_ = 0;
  // Re-check InputScope between words (covers password fields and switching between HTML inputs
  // such as <input type="email"> -> <textarea> within the same ITfDocumentMgr).
  if (field_ == Field::Secure || field_ == Field::English || (!engine_.Composing() && !engine_.Choosing())) {
    RefreshField(ctx);
    lastFieldCtx_ = ctx;
    lastFieldTick_ = GetTickCount64();
  }
  KeyInfo k;
  wchar_t w = 0;
  *eaten = (wp != VK_SHIFT && Decide(wp, lp, &k, &w) != Act::None) ? TRUE : FALSE;
  if (!*eaten) EndParagraph(wp);  // most programs send no OnKeyDown for a key not eaten here
  // Programs with their own TSF key handling (WPF, XAML, Start search) only pass on keys that
  // were eaten here, so a lone Shift is watched in the test calls too (OnTestKeyUp).
  shiftAlone_ = (wp == VK_SHIFT && field_ != Field::Secure && !KeyDown(VK_CONTROL) && !KeyDown(VK_MENU) &&
                 !KeyDown(VK_LWIN) && !KeyDown(VK_RWIN) && !KeyDown(VK_LBUTTON) && !KeyDown(VK_RBUTTON) &&
                 !KeyDown(VK_MBUTTON));
  return S_OK;
}

STDMETHODIMP TextService::OnKeyDown(ITfContext* ctx, WPARAM wp, LPARAM lp, BOOL* eaten) {
  if (!eaten) return E_INVALIDARG;
  *eaten = FALSE;
  if (Injected()) {
    shiftAlone_ = false;
    return S_OK;
  }
  shiftAlone_ = (wp == VK_SHIFT && field_ != Field::Secure && !KeyDown(VK_CONTROL) && !KeyDown(VK_MENU) &&
                 !KeyDown(VK_LWIN) && !KeyDown(VK_RWIN) && !KeyDown(VK_LBUTTON) && !KeyDown(VK_RBUTTON) &&
                 !KeyDown(VK_MBUTTON));
  if (wp == VK_SHIFT || wp == VK_CONTROL || wp == VK_MENU) return S_OK;

  CheckReload();
  transitory_ = Transitory(ctx);
  const bool fresh = !engine_.Composing() && !engine_.Choosing();
  if (fresh) EngineHost::CheckUpgrade();  // switches to a newly installed engine between words
  if (fresh && (ctx != lastFieldCtx_ || GetTickCount64() - lastFieldTick_ >= 50)) {  // avoid duplicate COM check right after OnTestKeyDown
    RefreshField(ctx);
    lastFieldCtx_ = ctx;
    lastFieldTick_ = GetTickCount64();
  }
  KeyInfo k;
  wchar_t wide = 0;
  const Act act = Decide(wp, lp, &k, &wide);
  Trace(L"key %02x act=%d composing=%d choosing=%d", static_cast<unsigned>(wp), static_cast<int>(act), engine_.Composing() ? 1 : 0,
        engine_.Choosing() ? 1 : 0);
  // The words typed next continue the text before the caret (it may have moved since the last
  // commit). Only when the key starts a composition, and never in a password field.
  std::wstring before;
  if (fresh && act == Act::Engine && field_ != Field::Secure && TextBeforeCaret(ctx, &before)) engine_.SetContext(before);
  switch (act) {
    case Act::None:
      EndParagraph(wp);
      // A key the IME does not take while associated phrases are shown: close the list.
      if (engine_.Choosing() && !engine_.Composing()) {
        engine_.Reset();
        HideCandidates();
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
      if (engine_.Composing() || engine_.Choosing()) {
        engine_.Flush();
        ApplyResult(ctx);
      }
      InsertText(ctx, std::wstring(1, wide));
      *eaten = TRUE;
      return S_OK;
    case Act::EnglishPair:
      *eaten = InsertPair(ctx, wide) ? TRUE : FALSE;
      return S_OK;
    case Act::EnglishClose:
      if (StepOver(ctx, wide)) {
        *eaten = TRUE;
      } else if (EnglishCloser(wide)) {  // " with nothing to step over: a new pair
        *eaten = InsertPair(ctx, wide) ? TRUE : FALSE;
      } else {
        autoClosed_ = 0;
        if (fullWidthEn_) {  // nothing to step over: type it as usual
          InsertText(ctx, std::wstring(1, wide));
          *eaten = TRUE;
        }
      }
      return S_OK;
    case Act::FlushPass:
      engine_.Flush();
      ApplyResult(ctx);
      *eaten = FALSE;  // the program types the key after the committed text
      return S_OK;
    case Act::Engine: {
      if (!engine_.Composing()) {
        compKeys_ = 0;
        compStart_ = GetTickCount64();
        carried_ = false;
      }
      ++compKeys_;
      bool handled = engine_.Key(k.code, k.shift);
      ApplyResult(ctx);
      *eaten = handled ? TRUE : FALSE;
      return S_OK;
    }
  }
  return S_OK;
}

STDMETHODIMP TextService::OnPreservedKey(ITfContext* ctx, REFGUID guid, BOOL* eaten) {
  if (!eaten) return E_INVALIDARG;
  *eaten = FALSE;
  if (IsEqualGUID(guid, kGuidTouchKeyboardKey)) {
    if (settings_.touchKeyboardHotkey && !restrictedContext_) {
      ToggleTouchKeyboard();
      *eaten = TRUE;
    }
    return S_OK;
  }
  if (!IsEqualGUID(guid, kGuidReconvertKey) || engine_.Composing() || !ctx) return S_OK;
  if (engine_.Choosing()) {  // associated phrases
    engine_.Reset();
    HideCandidates();
  }
  CheckReload();
  field_ = CheckField(ctx);
  engine_.SetPrivate(field_ == Field::Private || field_ == Field::Secure || restrictedContext_);
  *eaten = StartReconversion(ctx) ? TRUE : FALSE;
  return S_OK;
}

STDMETHODIMP TextService::OnTestKeyUp(ITfContext*, WPARAM wp, LPARAM, BOOL* eaten) {
  if (eaten) *eaten = FALSE;
  if (wp == VK_SHIFT && shiftAlone_ && field_ != Field::Secure && !KeyDown(VK_CONTROL) && !KeyDown(VK_MENU) &&
      !KeyDown(VK_LWIN) && !KeyDown(VK_RWIN) && !KeyDown(VK_LBUTTON) && !KeyDown(VK_RBUTTON) && !KeyDown(VK_MBUTTON)) {
    shiftAlone_ = false;  // a lone Shift tap toggles Chinese / English (once: OnKeyUp may follow)
    ToggleChinese();
  }
  return S_OK;
}

STDMETHODIMP TextService::OnKeyUp(ITfContext*, WPARAM wp, LPARAM, BOOL* eaten) {
  if (eaten) *eaten = FALSE;
  if (wp == VK_SHIFT && shiftAlone_ && field_ != Field::Secure && !KeyDown(VK_CONTROL) && !KeyDown(VK_MENU) &&
      !KeyDown(VK_LWIN) && !KeyDown(VK_RWIN) && !KeyDown(VK_LBUTTON) && !KeyDown(VK_RBUTTON) && !KeyDown(VK_MBUTTON)) {
    shiftAlone_ = false;  // a lone Shift tap toggles Chinese / English
    ToggleChinese();
  }
  return S_OK;
}

// ----------------------------------------------------------------- modes

void TextService::ToggleChinese() {
  if (field_ == Field::English) {
    SetChinese(!fieldOverride_, false);
    return;
  }
  SetChinese(!chinese_, true);
}

void TextService::SetChinese(bool on, bool remember) {
  if (engine_.Composing()) AbortAndReset(true);
  if (engine_.Choosing()) {  // associated phrases
    engine_.Reset();
    HideCandidates();
  }
  if (field_ == Field::English) {
    fieldOverride_ = on;
  } else {
    chinese_ = on;
    if (remember && settings_.appModes && !restrictedContext_) SaveAppMode(exe_, on);
  }
  if (on) {
    if (ITfContext* ctx = FocusContext()) {
      MaybePreload(ctx);
      ctx->Release();
    }
  }
  if (langBar_) langBar_->Update();
  SyncTouchKeyboard(true);
}

void TextService::ToggleSimplified() {
  // Saved, so every program switches (they read settings.ini again with their next key).
  settings_.simplified = !settings_.simplified;
  if (!restrictedContext_) {
    WritePrivateProfileStringW(L"Zhuin", L"Simplified", settings_.simplified ? L"1" : L"0", SettingsPath().c_str());
    settingsStamp_ = FileStamp(SettingsPath());
  }
  engine_.ApplySettings(settings_);
  if (langBar_) langBar_->Update();
  SyncTouchKeyboard(true);
}

TextService::Field TextService::CheckField(ITfContext* ctx) {
  fieldKnown_ = false;
  if (!ctx) return field_;
  if (CompartmentOn(ctx, kCompartmentKeyboardDisabled) || CompartmentOn(ctx, kCompartmentEmptyContext)) return Field::Secure;
  ITfReadOnlyProperty* prop = nullptr;
  if (FAILED(ctx->GetAppProperty(kGuidPropInputScope, &prop)) || !prop) return Field::Normal;
  Field found = Field::Normal;
  bool ran = false;
  auto* session = new (std::nothrow) EditSession([&](TfEditCookie ec) -> HRESULT {
    ran = true;
    ITfRange* range = nullptr;
    TF_SELECTION sel = {};
    ULONG got = 0;
    if (SUCCEEDED(ctx->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &sel, &got)) && got == 1) range = sel.range;
    if (!range && FAILED(ctx->GetStart(ec, &range))) range = nullptr;
    if (!range) return S_OK;
    VARIANT v;
    VariantInit(&v);
    if (SUCCEEDED(prop->GetValue(ec, range, &v)) && v.vt == VT_UNKNOWN && v.punkVal) {
      ITfInputScope* scope = nullptr;
      if (SUCCEEDED(v.punkVal->QueryInterface(kIidInputScope, reinterpret_cast<void**>(&scope))) && scope) {
        InputScope* list = nullptr;
        UINT n = 0;
        if (SUCCEEDED(scope->GetInputScopes(&list, &n)) && list) {
          for (UINT i = 0; i < n; ++i) {
            const int x = static_cast<int>(list[i]);
            if (x == kScopePassword || x == kScopeNumericPassword || x == kScopeNumericPin || x == kScopeAlphanumericPin ||
                x == kScopeAlphanumericPinSet)
              found = Field::Secure;
            else if (x == kScopePrivate && found == Field::Normal)
              found = Field::Private;
            else if ((x == kScopeUrl || x == kScopeFullFilePath || x == kScopeEmailUser || x == kScopeEmailSmtp ||
                      x == kScopeLoginName) &&
                     found == Field::Normal)
              found = Field::English;
          }
          CoTaskMemFree(list);
        }
        scope->Release();
      }
    }
    VariantClear(&v);
    range->Release();
    return S_OK;
  });
  if (session) {
    HRESULT sessionHr = E_FAIL;
    ctx->RequestEditSession(clientId_, session, TF_ES_SYNC | TF_ES_READ, &sessionHr);
    session->Release();
  }
  prop->Release();
  fieldKnown_ = ran;
  return ran ? found : field_;
}

void TextService::RefreshField(ITfContext* ctx) {
  const Field prev = field_;
  const bool prevZh = IsChinese();
  field_ = CheckField(ctx);
  if (field_ != prev) {
    fieldOverride_ = false;
    if (field_ == Field::Secure) engine_.ClearHistory();
  }
  engine_.SetPrivate(field_ == Field::Private || field_ == Field::Secure || restrictedContext_);
  if (IsChinese() != prevZh && langBar_) langBar_->Update();
}

// Only where Chinese can be typed now: a loaded engine takes about 27 MB of each program's memory,
// so programs in English mode, password fields and read-only documents do without.
void TextService::MaybePreload(ITfContext* ctx) {
  if (!ctx || !IsChinese() || field_ == Field::Secure) return;
  TF_STATUS st = {};
  if (SUCCEEDED(ctx->GetStatus(&st)) && (st.dwDynamicFlags & TF_SD_READONLY) != 0) return;
  EngineHost::Preload();
}

namespace {
thread_local TextService* t_timers = nullptr;  // whose timers run on this thread
}

// While a window opens, the focus often passes through a general context before it reaches the
// field (WPF), which may be a password box. That context is a transitory one, a text field of the
// program is not: preload at once in a field whose kind is known, else when the focus has settled.
// A key typed before that loads the engine at once (EngineHost::Ensure).
void TextService::PreloadFocused(ITfContext* ctx) {
  if (fieldKnown_ && !Transitory(ctx)) {
    CancelPreload();
    MaybePreload(ctx);
  } else {
    SchedulePreload();
  }
}

void TextService::SchedulePreload() {
  CancelPreload();
  preloadTimer_ = SetTimer(nullptr, 0, 100, OnTimer);
  t_timers = this;
}

void TextService::CancelPreload() {
  if (preloadTimer_) KillTimer(nullptr, preloadTimer_);
  preloadTimer_ = 0;
  if (t_timers == this && !resumeTimer_) t_timers = nullptr;
}

void TextService::ScheduleResume() {
  CancelResume();
  resumeTimer_ = SetTimer(nullptr, 0, 10, OnTimer);
  t_timers = this;
}

void TextService::CancelResume() {
  if (resumeTimer_) KillTimer(nullptr, resumeTimer_);
  resumeTimer_ = 0;
  if (t_timers == this && !preloadTimer_) t_timers = nullptr;
}

void CALLBACK TextService::OnTimer(HWND, UINT, UINT_PTR id, DWORD) {
  KillTimer(nullptr, id);
  TextService* self = t_timers;
  if (!self) return;
  if (id == self->resumeTimer_) {
    self->CancelResume();
    if (self->composition_) return;  // the next key has put it back already
    if (ITfContext* ctx = self->FocusContext()) {
      self->ContinueIn(ctx);
      ctx->Release();
    }
    return;
  }
  if (id != self->preloadTimer_) return;
  self->CancelPreload();
  if (self->engine_.Composing()) return;  // typed already: loaded
  if (ITfContext* ctx = self->FocusContext()) {
    self->RefreshField(ctx);
    self->MaybePreload(ctx);
    ctx->Release();
  }
}

bool TextService::Transitory(ITfContext* ctx) {
  TF_STATUS st = {};
  return ctx && SUCCEEDED(ctx->GetStatus(&st)) && (st.dwStaticFlags & TS_SS_TRANSITORY) != 0;
}

bool TextService::InsertPair(ITfContext* ctx, wchar_t open) {
  const wchar_t pair[2] = {open, EnglishCloser(open)};
  bool ok = false;
  Run(ctx, [&](TfEditCookie ec) -> HRESULT {
    ITfInsertAtSelection* insert = nullptr;
    if (FAILED(ctx->QueryInterface(IID_ITfInsertAtSelection, reinterpret_cast<void**>(&insert))) || !insert) return E_FAIL;
    ITfRange* range = nullptr;
    HRESULT hr = insert->InsertTextAtSelection(ec, 0, pair, 2, &range);
    insert->Release();
    if (FAILED(hr) || !range) return FAILED(hr) ? hr : E_FAIL;
    // The caret after the two (then Left puts it between: see PressArrows).
    range->Collapse(ec, TF_ANCHOR_END);
    TF_SELECTION sel = {};
    sel.range = range;
    sel.style.ase = TF_AE_NONE;
    ctx->SetSelection(ec, 1, &sel);
    ok = true;
    range->Release();
    return S_OK;
  });
  if (ok) {
    PressArrows(VK_LEFT, 1);
    ++autoClosed_;
  }
  return ok;
}

bool TextService::CheckNextCharInSession(TfEditCookie ec, ITfContext* ctx, wchar_t close) {
  TF_SELECTION sel = {};
  ULONG got = 0;
  if (FAILED(ctx->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &sel, &got)) || got != 1 || !sel.range) return false;
  ITfRange* r = sel.range;
  BOOL empty = FALSE;
  r->IsEmpty(ec, &empty);
  LONG moved = 0;
  wchar_t next = 0;
  ULONG n = 0;
  bool ok = empty && SUCCEEDED(r->ShiftEnd(ec, 1, &moved, nullptr)) && moved == 1 && SUCCEEDED(r->GetText(ec, 0, &next, 1, &n)) &&
            n == 1 && next == close;
  r->Release();
  return ok;
}

bool TextService::StepOver(ITfContext* ctx, wchar_t close) {
  bool ok = false;
  Run(ctx, [&](TfEditCookie ec) -> HRESULT {
    ok = CheckNextCharInSession(ec, ctx, close);
    return S_OK;
  });
  if (ok) {
    PressArrows(VK_RIGHT, 1);
    if (autoClosed_ > 0) --autoClosed_;
  }
  return ok;
}

void TextService::PressArrows(WORD vk, int times) {
  if (times <= 0) return;
  // A Shift still held (the bracket was typed with Shift) would turn the arrow into a selection:
  // released around the presses and pressed again after.
  const bool lshift = (GetAsyncKeyState(VK_LSHIFT) & 0x8000) != 0, rshift = (GetAsyncKeyState(VK_RSHIFT) & 0x8000) != 0;
  std::vector<INPUT> in;
  auto key = [&](WORD k, bool up, bool extended) {
    INPUT i = {};
    i.type = INPUT_KEYBOARD;
    i.ki.wVk = k;
    i.ki.wScan = static_cast<WORD>(MapVirtualKeyW(k, MAPVK_VK_TO_VSC));
    i.ki.dwFlags = (up ? KEYEVENTF_KEYUP : 0) | (extended ? KEYEVENTF_EXTENDEDKEY : 0);
    i.ki.dwExtraInfo = kInjectedArrow;
    in.push_back(i);
  };
  if (lshift) key(VK_LSHIFT, true, false);
  if (rshift) key(VK_RSHIFT, true, true);
  for (int t = 0; t < times; ++t) {
    key(vk, false, true);
    key(vk, true, true);
  }
  if (lshift) key(VK_LSHIFT, false, false);
  if (rshift) key(VK_RSHIFT, false, true);
  SendInput(static_cast<UINT>(in.size()), in.data(), sizeof(INPUT));
}

void TextService::AnchorAtCaretInSession(TfEditCookie ec, ITfContext* ctx) {
  TF_SELECTION sel = {};
  ULONG got = 0;
  if (FAILED(ctx->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &sel, &got)) || got != 1 || !sel.range) return;
  ITfContextView* view = nullptr;
  if (SUCCEEDED(ctx->GetActiveView(&view)) && view) {
    RECT rc = {};
    BOOL clipped = FALSE;
    if (SUCCEEDED(view->GetTextExt(ec, sel.range, &rc, &clipped)) && (rc.left || rc.top || rc.right || rc.bottom)) anchor_ = rc;
    HWND w = nullptr;
    if (SUCCEEDED(view->GetWnd(&w))) viewWnd_ = w;
    view->Release();
  }
  sel.range->Release();
}

void TextService::AnchorAtCaret(ITfContext* ctx) {
  Run(ctx, [this, ctx](TfEditCookie ec) -> HRESULT {
    AnchorAtCaretInSession(ec, ctx);
    return S_OK;
  });
}

// Chat programs empty the box on Enter, so the document cannot show that the message ended: without
// this the next message would be converted as the continuation of the one just sent.
void TextService::EndParagraph(WPARAM vk) {
  if (vk != VK_RETURN || engine_.Composing()) return;
  engine_.ClearHistory();
  Trace(L"context cleared: Enter passed to the program");
}

bool TextService::TextBeforeCaret(ITfContext* ctx, std::wstring* out) {
  bool ok = false;
  auto* session = new (std::nothrow) EditSession([&](TfEditCookie ec) -> HRESULT {
    TF_SELECTION sel = {};
    ULONG got = 0;
    if (FAILED(ctx->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &sel, &got)) || got != 1 || !sel.range) return S_OK;
    ITfRange* r = sel.range;
    r->Collapse(ec, TF_ANCHOR_START);
    LONG moved = 0;
    if (SUCCEEDED(r->ShiftStart(ec, -64, &moved, nullptr))) {
      wchar_t buf[65] = {};
      ULONG n = 0;
      // moved == 0: the caret is at the start, or (IMM32 programs such as the classic Notepad:
      // TSF sees only the composition) the text cannot be read. Where text has been read before
      // it is the start (a message sent with the mouse): nothing before the caret. Otherwise keep
      // the context the engine has from the last commit.
      if (moved < 0 && SUCCEEDED(r->GetText(ec, 0, buf, 64, &n))) {
        out->assign(buf, n);
        ok = true;
        if (n > 0) readableCtx_ = ctx;
      } else if (moved == 0 && ctx == readableCtx_ && !transitory_) {
        out->clear();
        ok = true;
      }
    }
    r->Release();
    return S_OK;
  });
  if (!session) return false;
  HRESULT hr = E_FAIL;
  ctx->RequestEditSession(clientId_, session, TF_ES_SYNC | TF_ES_READ, &hr);
  session->Release();
  return ok;
}

namespace {
bool IsHan(wchar_t c) { return (c >= 0x3400 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xD800 && c <= 0xDFFF); }
// Printable ASCII keys, or the same keys typed in full-width English mode (ｓｕ３ｃｌ３, U+3000 space).
bool IsRescuableAscii(wchar_t c) { return (c >= 0x20 && c <= 0x7E) || (c >= 0xFF01 && c <= 0xFF5E) || c == 0x3000; }
bool IsKeySpace(wchar_t c) { return c == L' ' || c == 0x3000; }
}  // namespace

bool TextService::StartReconversion(ITfContext* ctx) {
  if (field_ == Field::Secure || !engine_.Ensure()) return false;
  // First read what to reconvert without mutating document selection: the selection (at most 32
  // Chinese characters or 120 ASCII keys), or else the run of Chinese characters (up to 8)
  // or printable ASCII / full-width ASCII keys (up to 120) right before the caret.
  std::wstring text;
  bool scannedBackward = false;
  auto* readSession = new (std::nothrow) EditSession([&](TfEditCookie ec) -> HRESULT {
    TF_SELECTION sel = {};
    ULONG got = 0;
    if (FAILED(ctx->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &sel, &got)) || got != 1 || !sel.range) return S_OK;
    ITfRange* r = sel.range;
    BOOL empty = TRUE;
    r->IsEmpty(ec, &empty);
    wchar_t buf[124] = {};
    ULONG n = 0;
    if (!empty) {
      if (SUCCEEDED(r->GetText(ec, 0, buf, 121, &n)) && n > 0 && n <= 120) {
        bool hasHan = false;
        for (ULONG i = 0; i < n; ++i) {
          if (IsHan(buf[i])) {
            hasHan = true;
            break;
          }
        }
        if (!hasHan || n <= 32) text.assign(buf, n);
      }
    } else {
      LONG moved = 0;
      if (SUCCEEDED(r->ShiftStart(ec, -120, &moved, nullptr)) && moved < 0 && SUCCEEDED(r->GetText(ec, 0, buf, 120, &n)) && n > 0) {
        if (IsHan(buf[n - 1])) {
          ULONG minK = n > 8 ? n - 8 : 0;
          ULONG k = n;
          while (k > minK && IsHan(buf[k - 1])) --k;
          // Never start inside a surrogate pair: advance past an orphaned leading low surrogate.
          if (k < n && buf[k] >= 0xDC00 && buf[k] <= 0xDFFF) ++k;
          if (k < n) {
            text.assign(buf + k, n - k);
            scannedBackward = true;
          }
        } else if (IsRescuableAscii(buf[n - 1])) {
          ULONG k = n;
          while (k > 0 && IsRescuableAscii(buf[k - 1])) {
            if (IsKeySpace(buf[k - 1]) && k >= 2 && IsKeySpace(buf[k - 2])) break;
            --k;
          }
          while (k < n && IsKeySpace(buf[k])) ++k;
          if (k < n) {
            text.assign(buf + k, n - k);
            scannedBackward = true;
          }
        }
      }
    }
    r->Release();
    return S_OK;
  });
  if (!readSession) return false;
  HRESULT hr = E_FAIL;
  ctx->RequestEditSession(clientId_, readSession, TF_ES_SYNC | TF_ES_READ, &hr);
  readSession->Release();
  if (text.empty() || !engine_.Reconvert(text)) return false;
  bool hadHan = false;
  for (wchar_t c : text) {
    if (IsHan(c)) {
      hadHan = true;
      break;
    }
  }
  // If we rescued ASCII keys while in English mode, switch cleanly into Chinese mode without
  // aborting the freshly created composition.
  if (!IsChinese()) {
    if (field_ == Field::English) {
      fieldOverride_ = true;
    } else {
      chinese_ = true;
      if (settings_.appModes && !restrictedContext_) SaveAppMode(exe_, true);
    }
    if (langBar_) langBar_->Update();
    SyncTouchKeyboard(true);
  }
  // Reconversion succeeded: now expand selection over the backward-scanned run so the composition replaces it.
  if (scannedBackward) {
    const LONG chars = static_cast<LONG>(text.size());
    Run(ctx, [ctx, chars](TfEditCookie ec) -> HRESULT {
      TF_SELECTION sel = {};
      ULONG got = 0;
      if (FAILED(ctx->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &sel, &got)) || got != 1 || !sel.range) return S_OK;
      LONG moved = 0;
      if (SUCCEEDED(sel.range->ShiftStart(ec, -chars, &moved, nullptr)) && moved == -chars) {
        sel.style.ase = TF_AE_NONE;
        sel.style.fInterimChar = FALSE;
        ctx->SetSelection(ec, 1, &sel);
      }
      sel.range->Release();
      return S_OK;
    });
  }
  if (hadHan) engine_.Key(ZHUIN_KEY_DOWN, false);  // candidates of the first word right away
  ApplyResult(ctx);
  return true;
}

void TextService::TogglePunct() {
  settings_.chinesePunct = !settings_.chinesePunct;
  engine_.ApplySettings(settings_);
  if (langBar_) langBar_->Update();
  SyncTouchKeyboard(true);
}

void TextService::ToggleFullWidth() {
  // Each mode has its own width: toggle the one in use.
  if (IsChinese()) {
    fullWidthZh_ = !fullWidthZh_;
    engine_.SetFullWidth(fullWidthZh_);
  } else {
    fullWidthEn_ = !fullWidthEn_;
  }
  if (langBar_) langBar_->Update();
  SyncTouchKeyboard(true);
}

void TextService::OpenSettings() {
  if (restrictedContext_) return;
  // Already open: bring it to the front instead of opening a second window.
  if (HWND w = FindWindowW(L"ZhuinSettings", nullptr)) {
    if (IsIconic(w)) ShowWindow(w, SW_RESTORE);
    SetForegroundWindow(w);
    return;
  }
  std::wstring dir = ModuleDir();
  if (dir.empty()) return;
  std::wstring exe = dir + L"\\zhuin_settings.exe";
  if (!FileExists(exe)) exe = dir + L"\\..\\x64\\zhuin_settings.exe";
  if (!FileExists(exe)) return;
  ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void TextService::OpenUserWords() {
  if (restrictedContext_) return;
  OpenUserWordsFile();
}

void TextService::LaunchTouchKeyboard(const wchar_t* arg) {
  if (restrictedContext_) return;
  std::wstring dir = ModuleDir();
  if (dir.empty()) return;
  std::wstring exe = dir + L"\\zhuin_keyboard.exe";
  if (!FileExists(exe)) exe = dir + L"\\..\\x64\\zhuin_keyboard.exe";
  if (!FileExists(exe)) return;
  ShellExecuteW(nullptr, L"open", exe.c_str(), arg, nullptr, SW_SHOWNORMAL);
}

void TextService::ToggleTouchKeyboard() {
  if (restrictedContext_) return;
  if (HWND host = FindWindowW(kTouchKeyboardHostClass, nullptr)) {
    PostMessageW(host, MsgTouchKeyboardCmd(), kKbCmdToggle, 0);
    SyncTouchKeyboard(true);
    return;
  }
  LaunchTouchKeyboard(L"/toggle");
}

void TextService::SyncTouchKeyboard(bool hasFocus) {
  HWND host = FindWindowW(kTouchKeyboardHostClass, nullptr);
  if (!host && hasFocus && !restrictedContext_ && field_ != Field::Secure) {
    if (settings_.touchKeyboardAuto) LaunchTouchKeyboard(L"/show");
    else if (settings_.touchKeyboardFab) LaunchTouchKeyboard(L"/fab");
    return;
  }
  if (!host) return;
  WPARAM flags = 0;
  if (IsChinese()) flags |= kKbStateChinese;
  if (IsFullWidth()) flags |= kKbStateFullWidth;
  if (IsSimplified()) flags |= kKbStateSimplified;
  if (IsChinesePunct()) flags |= kKbStateChinesePunct;
  if (hasFocus) flags |= kKbStateHasFocus;
  if (field_ == Field::Secure) flags |= kKbStateSecure;
  PostMessageW(host, MsgTouchKeyboardSync(), flags, static_cast<LPARAM>(GetCurrentProcessId()));
}

void TextService::CheckReload(bool force) {
  const ULONGLONG now = GetTickCount64();
  if (!force && now - lastReloadCheck_ < 500) return;
  lastReloadCheck_ = now;
  unsigned long long st = FileStamp(SettingsPath());
  if (st != settingsStamp_) {
    settingsStamp_ = st;
    const ZhuinSettings prev = settings_;
    settings_ = LoadSettings();
    window_.SetFontSize(settings_.fontSize);
    window_.SetStyle(WindowStyle(settings_));
    bool updateBar = false;
    if (settings_.startFullWidth != prev.startFullWidth) {
      fullWidthZh_ = settings_.startFullWidth;
      engine_.SetFullWidth(fullWidthZh_);
      updateBar = true;
    }
    if (settings_.startFullWidthEnglish != prev.startFullWidthEnglish) {
      fullWidthEn_ = settings_.startFullWidthEnglish;
      updateBar = true;
    }
    if (settings_.simplified != prev.simplified || settings_.chinesePunct != prev.chinesePunct) {
      updateBar = true;
    }
    if (updateBar && langBar_) langBar_->Update();
    engine_.ApplySettings(settings_);
    // The settings program cleared learning data: forget it in this process too.
    const bool picks = settings_.resetPicks != resetPicks_, sentences = settings_.resetSentences != resetSentences_;
    if (picks || sentences) engine_.ResetLearning(picks, sentences);
    resetPicks_ = settings_.resetPicks;
    resetSentences_ = settings_.resetSentences;
    if (!restrictedContext_) ShareWithSandboxedApps(settings_.appWords);
  }
  unsigned long long wt = FileStamp(UserWordsPath());
  // Only marked as seen once loaded: a change while the model is still loading (or while the
  // settings program rewrites the file) is picked up at the next key, not lost.
  if (wt != wordsStamp_ && engine_.ReloadUserWords()) {
    wordsStamp_ = wt;
    // A rewritten list (a word added from the candidate menu) loses the sharing: set it again.
    if (!restrictedContext_) ShareWithSandboxedApps(settings_.appWords);
  }
  unsigned long long qt = FileStamp(QuickTextPath());
  if (qt != quickStamp_) {
    // The session read the file when it was created: only a change after that needs a reload.
    if (quickStamp_ != ~0ULL) engine_.ReloadQuickText();
    quickStamp_ = qt;
  }
  if (settings_.reloadLearning != reloadLearning_) {  // user data were imported
    reloadLearning_ = settings_.reloadLearning;
    engine_.ReloadLearning();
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

void TextService::FinishNoticeAndHint(bool composing, const std::wstring& notice, const std::wstring& hint) {
  UpdateCandidates();
  if (!notice.empty() && !engine_.Choosing()) {
    window_.SetOwner(Immersive() ? viewWnd_ : nullptr);
    window_.ShowNotice(anchor_, notice);
  } else if (composing && !engine_.Choosing() && !hint.empty()) {
    window_.SetOwner(Immersive() ? viewWnd_ : nullptr);
    window_.ShowNotice(anchor_, hint, false);
  }
}

void TextService::ApplyResult(ITfContext* ctx, bool async) {
  std::wstring clip = engine_.Clipboard();  // "copy" from a candidate's right-click actions
  if (!clip.empty()) CopyToClipboard(clip);
  int move = 0;
  std::wstring commit = engine_.TakeCommit(&move);
  const bool composing = engine_.Composing();
  const bool choosing = engine_.Choosing();
  std::wstring pre;
  unsigned caret = 0;
  std::pair<unsigned, unsigned> sel = {0, 0};
  std::pair<unsigned, unsigned> word = {0, 0};
  if (composing) {
    pre = engine_.Preedit();
    caret = engine_.Cursor();
    sel = engine_.Selection();
    word = engine_.CursorWord();
  }
  std::wstring notice = engine_.Notice();
  std::wstring hint = (composing && !choosing) ? SelectionHint(pre, sel) : std::wstring();

  const bool needEdit = !commit.empty() || composing || composition_ != nullptr || (!composing && choosing);
  if (!needEdit) {
    FinishNoticeAndHint(composing, notice, hint);
    return;
  }

  // Run the entire commit + preedit + anchor update in one self-contained edit session so async
  // execution (from mouse clicks / UI-less Abort) cannot suffer stack UAR or ordering bugs.
  struct ApplyState {
    std::wstring commit;
    int move = 0;
    bool composing = false;
    bool choosing = false;
    std::wstring pre;
    unsigned caret = 0;
    std::pair<unsigned, unsigned> sel = {0, 0};
    std::pair<unsigned, unsigned> word = {0, 0};
    std::wstring notice;
    std::wstring hint;
  };
  ApplyState st{std::move(commit), move, composing, choosing, std::move(pre), caret, sel, word, std::move(notice),
                std::move(hint)};
  const unsigned seq = ++applySeq_;
  auto edit = [this, ctx, st, seq](TfEditCookie ec) -> HRESULT {
    // Run late, after another key: what that key showed is newer.
    if (seq != applySeq_ && st.commit.empty()) return S_OK;
    int arrowVk = 0, arrowTimes = 0;
    if (!st.commit.empty()) {
      const bool stepped =
          st.move > 0 && !composition_ && st.commit.size() == 1 && CheckNextCharInSession(ec, ctx, st.commit[0]);
      if (stepped) {
        arrowVk = VK_RIGHT;
        arrowTimes = 1;
      } else {
        EndCompositionWith(ec, ctx, &st.commit);
        if (st.move < 0) {
          arrowVk = VK_LEFT;
          arrowTimes = -st.move;
        }
      }
    }
    if (st.composing && seq == applySeq_) {
      SetCompositionText(ec, ctx, st.pre, st.caret, st.sel, st.word);
    } else if (!st.composing && st.commit.empty() && composition_) {
      std::wstring empty;
      EndCompositionWith(ec, ctx, &empty);
    }
    if (!st.composing && st.choosing) AnchorAtCaretInSession(ec, ctx);
    if (arrowTimes > 0) PressArrows(static_cast<WORD>(arrowVk), arrowTimes);
    FinishNoticeAndHint(st.composing, st.notice, st.hint);
    return S_OK;
  };
  HRESULT hr = Run(ctx, edit, async);
  // A program busy with the key itself may refuse an edit right now; the text must not get lost.
  if (!async && hr == TF_E_SYNCHRONOUS) hr = Run(ctx, edit, true);
  if (FAILED(hr)) {
    Trace(L"edit failed %08lx", static_cast<unsigned long>(hr));
    FinishNoticeAndHint(st.composing, st.notice, st.hint);
  }
}

std::wstring TextService::SelectionHint(const std::wstring& preedit, std::pair<unsigned, unsigned> sel) {
  if (sel.first >= sel.second || sel.second > preedit.size()) return {};
  const std::wstring text = preedit.substr(sel.first, sel.second - sel.first);
  // As the engine checks on Enter: Chinese characters only, at most 12 of them.
  unsigned count = 0;
  bool han = true;
  for (size_t i = 0; i < text.size(); ++i) {
    unsigned cp = text[i];
    if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < text.size()) {
      cp = 0x10000 + ((cp - 0xD800) << 10) + (text[i + 1] - 0xDC00);
      ++i;
    }
    ++count;
    if (!((cp >= 0x3400 && cp <= 0x4DBF) || (cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0xF900 && cp <= 0xFAFF) ||
          (cp >= 0x20000 && cp <= 0x3134F)))
      han = false;
  }
  if (!han) return L"選取：" + text + L"（只有中文字能加入自訂詞彙）";
  if (count > 12) return L"選取：" + text + L"（最多 12 個字）";
  return L"選取：" + text + L"　Enter 加入自訂詞彙";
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
    std::vector<std::wstring> texts;
    for (const auto& row : list.rows) texts.push_back(row.second);
    // Assign shownList_ before BeginUIElement/UpdateUIElement so synchronous cb.show sees the new list.
    shownList_ = list;
    // Programs that draw candidates themselves (UI-less mode) ask us not to show the window.
    const bool draw = uiElement_ ? uiElement_->Update(threadMgr_, std::move(texts), static_cast<unsigned>(list.selected)) : true;
    Trace(L"candidates rows=%zu draw=%d immersive=%d view=%p anchor=%ld,%ld,%ld,%ld", list.rows.size(), draw ? 1 : 0,
          Immersive() ? 1 : 0, static_cast<void*>(viewWnd_), anchor_.left, anchor_.top, anchor_.right, anchor_.bottom);
    if (draw) {
      window_.SetOwner(Immersive() ? viewWnd_ : nullptr);
      const double t0 = TraceMs();
      window_.Show(anchor_, list);
      Trace(L"candidate window shown in %.1f ms", TraceMs() - t0);
    }
    else window_.Hide();
  } else {
    HideCandidates();
  }
}

void TextService::HideCandidates() {
  window_.Hide();
  if (uiElement_) uiElement_->End(threadMgr_);
}

void TextService::OnListAbort() {
  ITfContext* ctx = FocusContext();
  if (!ctx) return;
  engine_.Key(ZHUIN_KEY_ESC, false);
  ApplyResult(ctx, true);
  ctx->Release();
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
  if (!engine_.SelectRow(static_cast<unsigned>(row))) return;
  ITfContext* ctx = FocusContext();
  if (!ctx) return;
  // We are in a window message, not a key event: the document is not locked, so edits are async.
  ApplyResult(ctx, true);
  ctx->Release();
}

CandidateWindow::Style TextService::WindowStyle(const ZhuinSettings& s) { return CandidateStyle(s); }

void TextService::OnPage(int delta) {
  if (engine_.TurnPage(delta)) UpdateCandidates();  // only the list changes
}

void TextService::OnCandidateMenu(int row) {
  if (engine_.CandidateMenu(static_cast<unsigned>(row))) UpdateCandidates();
}

void TextService::AbortAndReset(bool keepInside) {
  // Focus moved or the IME is going away: keep what the user typed.
  engine_.Flush();
  int move = 0;
  std::wstring text = engine_.TakeCommit(&move);
  const int back = (keepInside && move < 0) ? -move : 0;  // ended inside a bracket pair: the caret stays inside
  HideCandidates();
  DropComposition(text, back);
}

// Ends the composition in the document with `text`. It is let go of at once: an edit session that
// runs later works on that very composition, never on one the next keys have started.
void TextService::DropComposition(const std::wstring& text, int back) {
  ++applySeq_;  // an update still on its way belongs to it
  if (!composition_ || !composingCtx_) {
    SafeRelease(composition_);
    SafeRelease(composingCtx_);
    return;
  }
  auto release = [](IUnknown* p) { p->Release(); };
  std::shared_ptr<ITfComposition> comp(composition_, release);
  std::shared_ptr<ITfContext> ctx(composingCtx_, release);
  composition_ = nullptr;
  composingCtx_ = nullptr;
  auto finish = [comp, ctx, text, back](TfEditCookie ec) {
    FinishComposition(ec, ctx.get(), comp.get(), &text);
    if (back > 0) PressArrows(VK_LEFT, back);
    return S_OK;
  };
  HRESULT hr = Run(ctx.get(), finish);
  // Outside a key event (focus loss, language bar) the document may only be edited later.
  if (hr == TF_E_SYNCHRONOUS) hr = Run(ctx.get(), finish, true);
  if (FAILED(hr)) {
    // No edit session at all: the composition is at least ended, and OnCompositionTerminated
    // takes its underline away.
    Trace(L"drop composition failed %08lx", static_cast<unsigned long>(hr));
    ITfContextOwnerCompositionServices* own = nullptr;
    if (SUCCEEDED(ctx->QueryInterface(IID_ITfContextOwnerCompositionServices, reinterpret_cast<void**>(&own))) && own) {
      own->TerminateComposition(nullptr);
      own->Release();
    }
  }
}

bool TextService::EnteringEdit() {
  return excel_ && !carried_ && composition_ && compKeys_ == 1 && engine_.Composing() && GetTickCount64() - compStart_ < 1500;
}

void TextService::ContinueIn(ITfContext* ctx) {
  Trace(L"continue in %p composing=%d", static_cast<void*>(ctx), engine_.Composing() ? 1 : 0);
  if (engine_.Composing()) ApplyResult(ctx, true);
}

STDMETHODIMP TextService::OnCompositionTerminated(TfEditCookie ec, ITfComposition* comp) {
  // The application ended our composition (e.g. the user clicked elsewhere).
  const bool current = composition_ && (!comp || SameObject(comp, composition_));
  const bool entering = current && EnteringEdit();
  // WPF focuses the same field again when its thread gets the focus, which ends the composition.
  // In a new window that comes up to 0.2 s after the field can be typed in: go on with the text
  // there, or the first syllable would be cut in two.
  const bool refocused = current && !entering && engine_.Composing() && GetTickCount64() - threadFocusTick_ < 50;
  Trace(L"terminated current=%d composing=%d keys=%u entering=%d refocused=%d", current ? 1 : 0,
        engine_.Composing() ? 1 : 0, compKeys_, entering ? 1 : 0, refocused ? 1 : 0);
  ITfComposition* ended = comp ? comp : composition_;
  ITfRange* range = nullptr;
  if (ended && SUCCEEDED(ended->GetRange(&range)) && range) {
    ITfContext* ctx = nullptr;
    range->GetContext(&ctx);
    if (entering || refocused) range->SetText(ec, 0, L"", 0);  // typed again: in the cell's editor, or here
    ClearUnderline(ec, ctx, range);
    SafeRelease(ctx);
    range->Release();
  }
  if (!current) return S_OK;  // one we had let go of already
  ++applySeq_;
  SafeRelease(composition_);
  SafeRelease(composingCtx_);
  HideCandidates();
  if (refocused) {
    ScheduleResume();  // no composition can be started while the focus is being set
    return S_OK;
  }
  if (entering) {
    carried_ = true;
    if (ITfContext* ctx = FocusContext()) {
      ContinueIn(ctx);
      ctx->Release();
    }
    return S_OK;
  }
  engine_.Reset();
  return S_OK;
}

// ------------------------------------------------------------ TSF plumbing

HRESULT TextService::Run(ITfContext* ctx, std::function<HRESULT(TfEditCookie)> fn, bool async) {
  if (!ctx) return E_INVALIDARG;
  DWORD flags = async ? (TF_ES_ASYNCDONTCARE | TF_ES_READWRITE) : (TF_ES_SYNC | TF_ES_READWRITE);
  auto* session = new (std::nothrow) EditSession(std::move(fn),
                                                 async ? static_cast<ITfTextInputProcessorEx*>(this) : nullptr,
                                                 async ? ctx : nullptr);
  if (!session) return E_OUTOFMEMORY;
  HRESULT sessionHr = E_FAIL;
  HRESULT hr = ctx->RequestEditSession(clientId_, session, flags, &sessionHr);
  session->Release();
  return SUCCEEDED(hr) ? sessionHr : hr;
}

HRESULT TextService::SetCompositionText(TfEditCookie ec, ITfContext* ctx, const std::wstring& text, unsigned caret,
                                        std::pair<unsigned, unsigned> sel, std::pair<unsigned, unsigned> word) {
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
    Trace(L"start composition ctx=%p hr=%08lx comp=%p keys=%u", static_cast<void*>(ctx), static_cast<unsigned long>(hr),
          static_cast<void*>(composition_), compKeys_);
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
      // Part of the composition with another attribute: [first, second) in UTF-16 units.
      auto mark = [&](std::pair<unsigned, unsigned> span, TfGuidAtom atom) {
        ITfRange* part = nullptr;
        if (span.first >= span.second || span.second > text.size() || atom == TF_INVALID_GUIDATOM ||
            FAILED(range->Clone(&part)) || !part)
          return false;
        LONG moved = 0;
        part->Collapse(ec, TF_ANCHOR_START);
        part->ShiftEnd(ec, static_cast<LONG>(span.second), &moved, nullptr);
        part->ShiftStart(ec, static_cast<LONG>(span.first), &moved, nullptr);
        v.lVal = static_cast<LONG>(atom);
        prop->SetValue(ec, part, &v);
        part->Release();
        return true;
      };
      // The selection (Shift+arrows), highlighted; else the word at the cursor, underlined thick.
      if (!mark(sel, displayAttrSelAtom_)) mark(word, displayAttrWordAtom_);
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
      TF_SELECTION tfSel = {};
      tfSel.range = pos;
      tfSel.style.ase = TF_AE_NONE;
      tfSel.style.fInterimChar = FALSE;
      ctx->SetSelection(ec, 1, &tfSel);
      pos->Release();
    }
    // Where the candidate window should go.
    ITfContextView* view = nullptr;
    if (SUCCEEDED(ctx->GetActiveView(&view)) && view) {
      RECT rc = {};
      BOOL clipped = FALSE;
      if (SUCCEEDED(view->GetTextExt(ec, range, &rc, &clipped))) anchor_ = rc;
      HWND w = nullptr;
      if (SUCCEEDED(view->GetWnd(&w))) viewWnd_ = w;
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
        if (SUCCEEDED(insert->InsertTextAtSelection(ec, 0, finalText->c_str(), static_cast<LONG>(finalText->size()), &range)) &&
            range)
          CaretAtEnd(ec, ctx, range);  // Word leaves the caret before the inserted text (，。、 typed alone)
        SafeRelease(range);
        insert->Release();
      }
    }
    return S_OK;
  }

  FinishComposition(ec, ctx, composition_, finalText);
  SafeRelease(composition_);
  SafeRelease(composingCtx_);
  return S_OK;
}

// The same for a composition that may not be the current one any more.
void TextService::FinishComposition(TfEditCookie ec, ITfContext* ctx, ITfComposition* comp, const std::wstring* finalText) {
  ITfRange* range = nullptr;
  if (SUCCEEDED(comp->GetRange(&range)) && range) {
    if (finalText) range->SetText(ec, 0, finalText->c_str(), static_cast<LONG>(finalText->size()));
    ClearUnderline(ec, ctx, range);
    CaretAtEnd(ec, ctx, range);  // after the committed text
    range->Release();
  }
  comp->EndComposition(ec);
}
