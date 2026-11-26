#include "engine_host.h"
#include "globals.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>

namespace {

std::string ToUtf8(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}

std::wstring FromUtf8(const char* s) {
  if (!s) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
  if (n <= 1) return {};
  std::wstring w(n - 1, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s, -1, w.data(), n);
  return w;
}

template <typename T>
bool Load(HMODULE lib, const char* name, T& out) {
  out = reinterpret_cast<T>(GetProcAddress(lib, name));
  return out != nullptr;
}

// ---- The process-wide engine

// The C ABI, loaded once.
struct Api {
#define ZHUIN_FN(name) decltype(&name) name##_ = nullptr;
  ZHUIN_FN(zhuin_abi_version)
  ZHUIN_FN(zhuin_open)
  ZHUIN_FN(zhuin_close)
  ZHUIN_FN(zhuin_reload_user_words)
  ZHUIN_FN(zhuin_session_new)
  ZHUIN_FN(zhuin_session_free)
  ZHUIN_FN(zhuin_session_set_options)
  ZHUIN_FN(zhuin_session_set_full_width)
  ZHUIN_FN(zhuin_set_learning)
  ZHUIN_FN(zhuin_session_set_emoji)
  ZHUIN_FN(zhuin_session_set_mixed_english)
  ZHUIN_FN(zhuin_session_would_handle)
  ZHUIN_FN(zhuin_session_key)
  ZHUIN_FN(zhuin_session_ctrl_key)
  ZHUIN_FN(zhuin_session_would_handle_ctrl)
  ZHUIN_FN(zhuin_session_title)
  ZHUIN_FN(zhuin_session_flush)
  ZHUIN_FN(zhuin_session_reset)
  ZHUIN_FN(zhuin_session_commit)
  ZHUIN_FN(zhuin_session_caret_move)
  ZHUIN_FN(zhuin_session_selection)
  ZHUIN_FN(zhuin_session_notice)
  ZHUIN_FN(zhuin_session_composing)
  ZHUIN_FN(zhuin_session_preedit)
  ZHUIN_FN(zhuin_session_cursor)
  ZHUIN_FN(zhuin_session_choosing)
  ZHUIN_FN(zhuin_session_candidate_count)
  ZHUIN_FN(zhuin_session_candidate_text)
  ZHUIN_FN(zhuin_session_candidate_label)
  ZHUIN_FN(zhuin_session_candidate_selected)
  ZHUIN_FN(zhuin_session_select_row)
  ZHUIN_FN(zhuin_session_page)
  ZHUIN_FN(zhuin_session_page_count)
  ZHUIN_FN(zhuin_session_turn_page)
  ZHUIN_FN(zhuin_session_candidate_menu)
  ZHUIN_FN(zhuin_session_clipboard)
  ZHUIN_FN(zhuin_session_candidate_info)
  ZHUIN_FN(zhuin_session_reading)
  ZHUIN_FN(zhuin_session_grid_cols)
  ZHUIN_FN(zhuin_session_toggle_grid)
  ZHUIN_FN(zhuin_session_set_numbers)
  ZHUIN_FN(zhuin_session_set_assoc)
  ZHUIN_FN(zhuin_set_light_tone_lenient)
  ZHUIN_FN(zhuin_reset_learning)
  ZHUIN_FN(zhuin_reload_learning)
  ZHUIN_FN(zhuin_session_set_option)
  ZHUIN_FN(zhuin_session_reload_quick_text)
  ZHUIN_FN(zhuin_session_set_context)
  ZHUIN_FN(zhuin_session_reconvert)
  ZHUIN_FN(zhuin_session_cursor_word)  // optional: newer than ABI 14
#undef ZHUIN_FN
};
Api g;

// The engine: written once by the loader, then only read (the pointer). Published by g_ready.
ZhuinEngine* g_engine = nullptr;

// Every call into the engine or a session holds this lock: the text services of different
// threads share the engine, which is not thread-safe.
std::mutex g_call;

// Loading: started at most once; g_ready is set (manual reset) when it has finished, whether
// or not the engine could be opened.
std::once_flag g_started;
HANDLE g_ready = nullptr;

// Loads zhuin_ffi.dll of `dir` into `api` and opens its model. nullptr if anything is missing or
// the library's ABI is not the one this DLL was built for.
ZhuinEngine* OpenFrom(const std::wstring& dir, Api& api) {
  HMODULE lib = LoadLibraryW((dir + L"\\zhuin_ffi.dll").c_str());
  if (!lib) return nullptr;
  Api& g = api;  // the loads below fill `api`
  bool ok = true;
#define ZHUIN_LOAD(name) ok &= Load(lib, #name, g.name##_);
  ZHUIN_LOAD(zhuin_abi_version)
  ZHUIN_LOAD(zhuin_open)
  ZHUIN_LOAD(zhuin_close)
  ZHUIN_LOAD(zhuin_reload_user_words)
  ZHUIN_LOAD(zhuin_session_new)
  ZHUIN_LOAD(zhuin_session_free)
  ZHUIN_LOAD(zhuin_session_set_options)
  ZHUIN_LOAD(zhuin_session_set_full_width)
  ZHUIN_LOAD(zhuin_set_learning)
  ZHUIN_LOAD(zhuin_session_set_emoji)
  ZHUIN_LOAD(zhuin_session_set_mixed_english)
  ZHUIN_LOAD(zhuin_session_would_handle)
  ZHUIN_LOAD(zhuin_session_key)
  ZHUIN_LOAD(zhuin_session_ctrl_key)
  ZHUIN_LOAD(zhuin_session_would_handle_ctrl)
  ZHUIN_LOAD(zhuin_session_title)
  ZHUIN_LOAD(zhuin_session_flush)
  ZHUIN_LOAD(zhuin_session_reset)
  ZHUIN_LOAD(zhuin_session_commit)
  ZHUIN_LOAD(zhuin_session_caret_move)
  ZHUIN_LOAD(zhuin_session_selection)
  ZHUIN_LOAD(zhuin_session_notice)
  ZHUIN_LOAD(zhuin_session_composing)
  ZHUIN_LOAD(zhuin_session_preedit)
  ZHUIN_LOAD(zhuin_session_cursor)
  ZHUIN_LOAD(zhuin_session_choosing)
  ZHUIN_LOAD(zhuin_session_candidate_count)
  ZHUIN_LOAD(zhuin_session_candidate_text)
  ZHUIN_LOAD(zhuin_session_candidate_label)
  ZHUIN_LOAD(zhuin_session_candidate_selected)
  ZHUIN_LOAD(zhuin_session_select_row)
  ZHUIN_LOAD(zhuin_session_page)
  ZHUIN_LOAD(zhuin_session_page_count)
  ZHUIN_LOAD(zhuin_session_turn_page)
  ZHUIN_LOAD(zhuin_session_candidate_menu)
  ZHUIN_LOAD(zhuin_session_clipboard)
  ZHUIN_LOAD(zhuin_session_candidate_info)
  ZHUIN_LOAD(zhuin_session_reading)
  ZHUIN_LOAD(zhuin_session_grid_cols)
  ZHUIN_LOAD(zhuin_session_toggle_grid)
  ZHUIN_LOAD(zhuin_session_set_numbers)
  ZHUIN_LOAD(zhuin_session_set_assoc)
  ZHUIN_LOAD(zhuin_set_light_tone_lenient)
  ZHUIN_LOAD(zhuin_reset_learning)
  ZHUIN_LOAD(zhuin_reload_learning)
  ZHUIN_LOAD(zhuin_session_set_option)
  ZHUIN_LOAD(zhuin_session_reload_quick_text)
  ZHUIN_LOAD(zhuin_session_set_context)
  ZHUIN_LOAD(zhuin_session_reconvert)
#undef ZHUIN_LOAD
  Load(lib, "zhuin_session_cursor_word", g.zhuin_session_cursor_word_);  // optional (an older engine lacks it)
  if (!ok || g.zhuin_abi_version_() != ZHUIN_ABI_VERSION) return nullptr;  // (the library stays loaded)
  // Model: <dll dir>\model, else the shared <dll dir>\..\model (x64/x86 side by side).
  std::wstring model = dir + L"\\model";
  if (GetFileAttributesW((model + L"\\model.bin").c_str()) == INVALID_FILE_ATTRIBUTES) model = dir + L"\\..\\model";
  const std::string user = ToUtf8(UserDataDir() + L"\\user.tsv");
  return g.zhuin_open_(ToUtf8(model).c_str(), user.c_str());
}

bool HasZlmRerank(const std::wstring& dir) {
  if (dir.empty()) return false;
  std::wstring model = dir + L"\\model";
  if (GetFileAttributesW((model + L"\\model.bin").c_str()) == INVALID_FILE_ATTRIBUTES) model = dir + L"\\..\\model";
  return GetFileAttributesW((model + L"\\rerank\\rerank.zlm").c_str()) != INVALID_FILE_ATTRIBUTES;
}

// The folder of the IME DLL registered now (after an upgrade: the new version's), "" if unknown.
std::wstring RegisteredDir() {
  wchar_t key[128], path[MAX_PATH * 2] = {};
  wchar_t clsid[64] = {};
  StringFromGUID2(c_clsidZhuin, clsid, 64);
  swprintf_s(key, L"CLSID\\%s\\InprocServer32", clsid);
  DWORD size = sizeof(path);
  if (RegGetValueW(HKEY_CLASSES_ROOT, key, nullptr, RRF_RT_REG_SZ, nullptr, path, &size) != ERROR_SUCCESS) return {};
  std::wstring p(path);
  const size_t slash = p.find_last_of(L'\\');
  return slash == std::wstring::npos ? std::wstring() : p.substr(0, slash);
}

// The folder the running engine came from.
std::wstring g_dir;

// Loads the engine. Runs once, on the preload thread or at the first key: the newest installed
// version's engine when its ABI is this DLL's (a program started before an upgrade), else the
// one next to this DLL.
void LoadEngine() {
  const std::wstring mine = ModuleDir(), reg = RegisteredDir();
  if (!reg.empty() && _wcsicmp(reg.c_str(), mine.c_str()) != 0) {
    Api api;
    if (ZhuinEngine* e = OpenFrom(reg, api)) {
      g = api;
      g_engine = e;
      g_dir = reg;
      return;
    }
  }
  g_engine = OpenFrom(mine, g);
  g_dir = mine;
}

DWORD WINAPI LoaderThread(LPVOID) {
  LoadEngine();
  SetEvent(g_ready);
  return 0;
}

// Starts loading (once per process). `background`: on a new thread; otherwise here and now.
void StartLoading(bool background) {
  std::call_once(g_started, [background] {
    // The engine lives as long as the process, and the loader thread runs code of this DLL:
    // never unload it (the engine DLL is never unloaded either).
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(&LoaderThread), &self);
    g_ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE t = background && g_ready ? CreateThread(nullptr, 0, LoaderThread, nullptr, 0, nullptr) : nullptr;
    if (t) {
      CloseHandle(t);
    } else {
      LoadEngine();
      if (g_ready) SetEvent(g_ready);
    }
  });
}

// The engine, once loaded; waits up to `ms` for a load in progress. nullptr if unavailable (yet).
ZhuinEngine* WaitEngine(DWORD ms) {
  StartLoading(false);
  if (g_ready && WaitForSingleObject(g_ready, ms) != WAIT_OBJECT_0) return nullptr;
  return g_engine;
}

// ---- After an upgrade: the new version's engine, without restarting the program
//
// A program keeps the IME DLL it loaded (this one) until it ends, but this DLL can load the
// engine (zhuin_ffi.dll and the model) of the newly installed version: when the registered
// IME DLL is in another folder and that folder's engine has this DLL's ABI, it is opened in the
// background; once no text service of the process is composing, every session is closed and
// opened again on the new engine (and the old engine closed; its library stays loaded).

std::vector<EngineHost*> g_hosts;    // text services with a session (under g_call)
std::atomic<bool> g_checking{false};  // a new engine is being opened
DWORD g_lastCheck = 0;
std::wstring g_failedDir;            // a folder whose engine could not be used
Api g_next;
ZhuinEngine* g_nextEngine = nullptr;  // opened, waiting for an idle moment (under g_call)
std::wstring g_nextDir;

DWORD WINAPI UpgradeThread(LPVOID p) {
  std::unique_ptr<std::wstring> dir(static_cast<std::wstring*>(p));
  Api api;
  ZhuinEngine* e = OpenFrom(*dir, api);
  {
    std::lock_guard<std::mutex> lock(g_call);
    if (e) {
      g_next = api;
      g_nextEngine = e;
      g_nextDir = *dir;
    } else {
      g_failedDir = *dir;
    }
  }
  g_checking = false;
  return 0;
}

}  // namespace

// Called with g_call held: switches every session to the waiting new engine if none is composing.
bool EngineHost::SwapEngineIfIdle() {
  if (!g_nextEngine) return false;
  for (EngineHost* h : g_hosts)
    if (h->session_ && (g.zhuin_session_composing_(h->session_) || g.zhuin_session_choosing_(h->session_))) return false;
  for (EngineHost* h : g_hosts) {
    if (h->session_) g.zhuin_session_free_(h->session_);
    h->session_ = nullptr;
    h->tried_ = false;  // the next key opens a session on the new engine
  }
  g_hosts.clear();
  if (g_engine) g.zhuin_close_(g_engine);
  g = g_next;
  g_engine = g_nextEngine;
  g_dir = g_nextDir;
  g_nextEngine = nullptr;
  return true;
}

void EngineHost::CheckUpgrade() {
  if (!g_engine && !g_nextEngine) return;  // not loaded yet: loading takes the newest version
  {
    std::lock_guard<std::mutex> lock(g_call);
    if (g_nextEngine) {
      SwapEngineIfIdle();
      return;
    }
  }
  const DWORD now = GetTickCount();
  if (g_checking || now - g_lastCheck < 2000) return;
  g_lastCheck = now;
  const std::wstring dir = RegisteredDir();
  if (dir.empty() || _wcsicmp(dir.c_str(), g_dir.c_str()) == 0 || _wcsicmp(dir.c_str(), g_failedDir.c_str()) == 0) return;
  if (GetFileAttributesW((dir + L"\\zhuin_ffi.dll").c_str()) == INVALID_FILE_ATTRIBUTES) return;
  g_checking = true;
  HANDLE t = CreateThread(nullptr, 0, UpgradeThread, new std::wstring(dir), 0, nullptr);
  if (t) CloseHandle(t);
  else g_checking = false;
}

EngineHost::~EngineHost() {
  // Only this session goes; the engine stays for the process (it saves what it learns at once).
  std::lock_guard<std::mutex> lock(g_call);
  g_hosts.erase(std::remove(g_hosts.begin(), g_hosts.end(), this), g_hosts.end());
  if (session_) g.zhuin_session_free_(session_);
}

void EngineHost::Preload() { StartLoading(true); }

bool EngineHost::Ensure() {
  if (session_) return true;
  // A key press: wait for the engine (usually loaded in the background long ago), but not
  // forever: until it is there, keys pass through as on a plain keyboard.
  ZhuinEngine* engine = WaitEngine(10000);
  if (!engine) return false;
  if (tried_) return false;
  tried_ = true;
  {
    std::lock_guard<std::mutex> lock(g_call);
    (void)engine;
    session_ = g_engine ? g.zhuin_session_new_(g_engine) : nullptr;  // the current engine (it may have been upgraded)
    if (!session_) return false;
    g_hosts.push_back(this);
    g.zhuin_session_set_full_width_(session_, fullWidth_ ? 1 : 0);
  }
  ApplySettings(LoadSettings());
  return true;
}

// Learning is a setting of the shared engine, but a private field is one thread's: set it for
// this text service before each call that may learn. Call with g_call held.
void EngineHost::Sync() { g.zhuin_set_learning_(g_engine, learn_ && !private_ ? 1 : 0); }

void EngineHost::ApplySettings(const ZhuinSettings& s) {
  learn_ = s.learn;
  if (!session_) return;
  std::lock_guard<std::mutex> lock(g_call);
  g.zhuin_session_set_options_(session_, ToUtf8(s.selectKeys).c_str(), static_cast<uint32_t>(s.perPage),
                               s.commitOnPunct ? 1 : 0, s.chinesePunct ? 1 : 0);
  Sync();
  g.zhuin_session_set_emoji_(session_, s.emoji ? 1 : 0);
  g.zhuin_session_set_mixed_english_(session_, s.mixedEnglish ? 1 : 0);
  g.zhuin_session_set_numbers_(session_, s.numbers ? 1 : 0);
  g.zhuin_session_set_option_(session_, "numbers_first", s.numbersFirst ? 1 : 0);
  g.zhuin_session_set_assoc_(session_, s.assoc ? 1 : 0);
  g.zhuin_set_light_tone_lenient_(g_engine, s.lightTone ? 1 : 0);
  g.zhuin_session_set_option_(session_, "toneless", s.toneless ? 1 : 0);
  g.zhuin_session_set_option_(session_, "auto_pair", s.autoPair ? 1 : 0);
  g.zhuin_session_set_option_(session_, "tai", s.tai ? 1 : 0);
  // ZLM1 (~10 MB mmap, < 1 MB private) runs everywhere including sandboxed AppContainer apps.
  // Legacy ONNX GPT2 (~500 MB private per process) is skipped inside AppContainer.
  g.zhuin_session_set_option_(session_, "rerank", s.rerank && (HasZlmRerank(g_dir) || !InAppContainer()) ? 1 : 0);
  // Sandboxed programs (Start search) cannot write user_words.tsv.
  g.zhuin_session_set_option_(session_, "select_to_word", s.selectToWord && !InAppContainer() ? 1 : 0);
  g.zhuin_session_set_option_(session_, "simplified", s.simplified ? 1 : 0);
  g.zhuin_session_set_option_(session_, "fuzzy_en_eng", s.fuzzyEnEng ? 1 : 0);
  g.zhuin_session_set_option_(session_, "fuzzy_zh_z", s.fuzzyZhZ ? 1 : 0);
  g.zhuin_session_set_option_(session_, "fuzzy_ch_c", s.fuzzyChC ? 1 : 0);
  g.zhuin_session_set_option_(session_, "fuzzy_sh_s", s.fuzzyShS ? 1 : 0);
  g.zhuin_session_set_option_(session_, "typo_adjacent", s.typoAdjacent ? 1 : 0);
  g.zhuin_session_set_option_(session_, "emoji_unnumbered", s.emojiUnnumbered ? 1 : 0);
  g.zhuin_session_set_option_(session_, "half_width_full_punct", s.halfWidthFullPunct ? 1 : 0);
}

// The engine-wide reloads below are asked for by every text service that notices the change;
// doing them again is harmless.
void EngineHost::ReloadQuickText() {
  if (!session_) return;
  std::lock_guard<std::mutex> lock(g_call);
  g.zhuin_session_reload_quick_text_(session_);
}

void EngineHost::ReloadLearning() {
  if (!session_) return;
  std::lock_guard<std::mutex> lock(g_call);
  g.zhuin_reload_learning_(g_engine);
}

void EngineHost::SetPrivate(bool on) { private_ = on; }

void EngineHost::SetFullWidth(bool on) {
  fullWidth_ = on;
  if (!session_) return;
  std::lock_guard<std::mutex> lock(g_call);
  g.zhuin_session_set_full_width_(session_, on ? 1 : 0);
}

bool EngineHost::ReloadUserWords() {
  if (!session_) return false;
  std::lock_guard<std::mutex> lock(g_call);
  return g.zhuin_reload_user_words_(g_engine) >= 0;
}

void EngineHost::ResetLearning(bool picks, bool sentences) {
  if (!session_) return;
  std::lock_guard<std::mutex> lock(g_call);
  g.zhuin_reset_learning_(g_engine, picks ? 1 : 0, sentences ? 1 : 0);
}

#define LOCKED std::lock_guard<std::mutex> lock(g_call)
bool EngineHost::WouldHandle(unsigned key, bool shift) {
  if (!Ensure()) return false;
  LOCKED;
  return g.zhuin_session_would_handle_(session_, key, shift ? 1 : 0) != 0;
}
bool EngineHost::Key(unsigned key, bool shift) {
  if (!Ensure()) return false;
  LOCKED;
  Sync();
  return g.zhuin_session_key_(session_, key, shift ? 1 : 0) != 0;
}
bool EngineHost::WouldHandleCtrl(unsigned key, bool shift) {
  if (!Ensure()) return false;
  LOCKED;
  return g.zhuin_session_would_handle_ctrl_(session_, key, shift ? 1 : 0) != 0;
}
bool EngineHost::CtrlKey(unsigned key, bool shift) {
  if (!Ensure()) return false;
  LOCKED;
  Sync();
  return g.zhuin_session_ctrl_key_(session_, key, shift ? 1 : 0) != 0;
}
bool EngineHost::SelectRow(unsigned row) {
  if (!session_) return false;
  LOCKED;
  Sync();
  return g.zhuin_session_select_row_(session_, row) != 0;
}
bool EngineHost::TurnPage(int delta) {
  if (!session_) return false;
  LOCKED;
  return g.zhuin_session_turn_page_(session_, delta) != 0;
}
bool EngineHost::CandidateMenu(unsigned row) {
  if (!session_) return false;
  LOCKED;
  Sync();
  return g.zhuin_session_candidate_menu_(session_, row) != 0;
}
bool EngineHost::ToggleGrid() {
  if (!session_) return false;
  LOCKED;
  return g.zhuin_session_toggle_grid_(session_) != 0;
}
std::wstring EngineHost::Clipboard() {
  if (!session_) return {};
  LOCKED;
  return FromUtf8(g.zhuin_session_clipboard_(session_));
}
void EngineHost::SetContext(const std::wstring& before) {
  if (!session_) return;
  LOCKED;
  g.zhuin_session_set_context_(session_, ToUtf8(before).c_str());
}
bool EngineHost::Reconvert(const std::wstring& text) {
  if (!Ensure()) return false;
  LOCKED;
  return g.zhuin_session_reconvert_(session_, ToUtf8(text).c_str()) != 0;
}
void EngineHost::Flush() {
  if (!session_) return;
  LOCKED;
  Sync();
  g.zhuin_session_flush_(session_);
}
void EngineHost::Reset() {
  if (!session_) return;
  LOCKED;
  g.zhuin_session_reset_(session_);
}
std::wstring EngineHost::TakeCommit(int* caretMove) {
  if (caretMove) *caretMove = 0;
  if (!session_) return {};
  LOCKED;
  std::wstring text = FromUtf8(g.zhuin_session_commit_(session_));
  int move = g.zhuin_session_caret_move_(session_);
  if (caretMove) *caretMove = move;
  return text;
}
std::pair<unsigned, unsigned> EngineHost::Selection() {
  if (!session_) return {0, 0};
  LOCKED;
  uint32_t a = 0, b = 0;
  if (!g.zhuin_session_selection_(session_, &a, &b)) return {0, 0};
  return {a, b};
}
std::pair<unsigned, unsigned> EngineHost::CursorWord() {
  if (!session_) return {0, 0};
  LOCKED;
  uint32_t a = 0, b = 0;
  if (!g.zhuin_session_cursor_word_ || !g.zhuin_session_cursor_word_(session_, &a, &b)) return {0, 0};
  return {a, b};
}
std::wstring EngineHost::Notice() {
  if (!session_) return {};
  LOCKED;
  return FromUtf8(g.zhuin_session_notice_(session_));
}
bool EngineHost::Composing() {
  if (!session_) return false;
  LOCKED;
  return g.zhuin_session_composing_(session_) != 0;
}
std::wstring EngineHost::Preedit() {
  if (!session_) return {};
  LOCKED;
  return FromUtf8(g.zhuin_session_preedit_(session_));
}
unsigned EngineHost::Cursor() {
  if (!session_) return 0;
  LOCKED;
  return g.zhuin_session_cursor_(session_);
}
bool EngineHost::Choosing() {
  if (!session_) return false;
  LOCKED;
  return g.zhuin_session_choosing_(session_) != 0;
}

EngineHost::Page EngineHost::GetPage() {
  Page p;
  if (!session_) return p;
  LOCKED;
  unsigned n = g.zhuin_session_candidate_count_(session_);
  for (unsigned i = 0; i < n; ++i) {
    p.rows.emplace_back(FromUtf8(g.zhuin_session_candidate_label_(session_, i)),
                        FromUtf8(g.zhuin_session_candidate_text_(session_, i)));
  }
  p.selected = g.zhuin_session_candidate_selected_(session_);
  p.page = g.zhuin_session_page_(session_);
  p.pages = g.zhuin_session_page_count_(session_);
  p.title = FromUtf8(g.zhuin_session_title_(session_));
  p.reading = FromUtf8(g.zhuin_session_reading_(session_));
  for (unsigned i = 0; i < n; ++i) p.infos.push_back(g.zhuin_session_candidate_info_(session_, i));
  p.gridCols = g.zhuin_session_grid_cols_(session_);
  return p;
}
#undef LOCKED
