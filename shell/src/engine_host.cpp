#include "engine_host.h"
#include "globals.h"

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

// Loads the library and the model. Runs once, on the preload thread or at the first key.
void LoadEngine() {
  const std::wstring dir = ModuleDir();
  HMODULE lib = LoadLibraryW((dir + L"\\zhuin_ffi.dll").c_str());
  if (!lib) return;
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
  if (!ok || g.zhuin_abi_version_() != ZHUIN_ABI_VERSION) return;
  // Model: <dll dir>\model, else the shared <dll dir>\..\model (x64/x86 side by side).
  std::wstring model = dir + L"\\model";
  if (GetFileAttributesW((model + L"\\model.bin").c_str()) == INVALID_FILE_ATTRIBUTES) model = dir + L"\\..\\model";
  const std::string user = ToUtf8(UserDataDir() + L"\\user.tsv");
  g_engine = g.zhuin_open_(ToUtf8(model).c_str(), user.c_str());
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

}  // namespace

EngineHost::~EngineHost() {
  // Only this session goes; the engine stays for the process (it saves what it learns at once).
  if (session_) {
    std::lock_guard<std::mutex> lock(g_call);
    g.zhuin_session_free_(session_);
  }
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
    session_ = g.zhuin_session_new_(engine);
    if (!session_) return false;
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
  g.zhuin_session_set_assoc_(session_, s.assoc ? 1 : 0);
  g.zhuin_set_light_tone_lenient_(g_engine, s.lightTone ? 1 : 0);
  g.zhuin_session_set_option_(session_, "auto_pair", s.autoPair ? 1 : 0);
  // Sandboxed programs (Start search) cannot write user_words.tsv.
  g.zhuin_session_set_option_(session_, "select_to_word", s.selectToWord && !InAppContainer() ? 1 : 0);
  g.zhuin_session_set_option_(session_, "simplified", s.simplified ? 1 : 0);
  g.zhuin_session_set_option_(session_, "fuzzy_en_eng", s.fuzzyEnEng ? 1 : 0);
  g.zhuin_session_set_option_(session_, "fuzzy_zh_z", s.fuzzyZhZ ? 1 : 0);
  g.zhuin_session_set_option_(session_, "fuzzy_ch_c", s.fuzzyChC ? 1 : 0);
  g.zhuin_session_set_option_(session_, "fuzzy_sh_s", s.fuzzyShS ? 1 : 0);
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

void EngineHost::ReloadUserWords() {
  if (!session_) return;
  std::lock_guard<std::mutex> lock(g_call);
  g.zhuin_reload_user_words_(g_engine);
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
