#include "engine_host.h"
#include "globals.h"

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

}  // namespace

EngineHost::~EngineHost() {
  JoinLoader();
  if (session_ && zhuin_session_free_) zhuin_session_free_(session_);
  if (engine_ && zhuin_close_) zhuin_close_(engine_);
  // The library stays loaded for the life of the process (TSF DLLs are
  // unloaded unpredictably; unloading a Rust cdylib is not worth the risk).
}

// Loads the library and the model (no session yet). Runs on the preload thread or, without a
// preload, on the first key; touches only lib_, the function pointers and engine_.
void EngineHost::LoadEngine() {
  std::wstring dir = ModuleDir();
  lib_ = LoadLibraryW((dir + L"\\zhuin_ffi.dll").c_str());
  if (!lib_) return;

  bool ok = true;
#define ZHUIN_LOAD(name) ok &= Load(lib_, #name, name##_);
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
  if (!ok || zhuin_abi_version_() != ZHUIN_ABI_VERSION) return;

  // Model: <dll dir>\model, else the shared <dll dir>\..\model (x64/x86 side by side).
  std::wstring model = dir + L"\\model";
  if (GetFileAttributesW((model + L"\\model.bin").c_str()) == INVALID_FILE_ATTRIBUTES) model = dir + L"\\..\\model";
  std::string user = ToUtf8(UserDataDir() + L"\\user.tsv");
  engine_ = zhuin_open_(ToUtf8(model).c_str(), user.c_str());
}

void EngineHost::Preload() {
  if (tried_ || loader_) return;
  loader_ = CreateThread(
      nullptr, 0,
      [](LPVOID self) -> DWORD {
        static_cast<EngineHost*>(self)->LoadEngine();
        return 0;
      },
      this, 0, nullptr);
}

void EngineHost::JoinLoader() {
  if (!loader_) return;
  WaitForSingleObject(loader_, INFINITE);
  CloseHandle(loader_);
  loader_ = nullptr;
  tried_ = true;
}

bool EngineHost::Ensure() {
  if (session_) return true;
  if (loader_) JoinLoader();  // usually finished long ago
  else if (!tried_) LoadEngine();
  tried_ = true;
  if (!engine_ || session_) return session_ != nullptr;
  session_ = zhuin_session_new_(engine_);
  if (!session_) return false;
  ApplySettings(LoadSettings());
  zhuin_session_set_full_width_(session_, fullWidth_ ? 1 : 0);
  return true;
}

void EngineHost::ApplySettings(const ZhuinSettings& s) {
  if (!session_) return;
  zhuin_session_set_options_(session_, ToUtf8(s.selectKeys).c_str(), static_cast<uint32_t>(s.perPage),
                             s.commitOnPunct ? 1 : 0, s.chinesePunct ? 1 : 0);
  learn_ = s.learn;
  zhuin_set_learning_(engine_, learn_ && !private_ ? 1 : 0);
  zhuin_session_set_emoji_(session_, s.emoji ? 1 : 0);
  zhuin_session_set_mixed_english_(session_, s.mixedEnglish ? 1 : 0);
  zhuin_session_set_numbers_(session_, s.numbers ? 1 : 0);
  zhuin_session_set_assoc_(session_, s.assoc ? 1 : 0);
  zhuin_set_light_tone_lenient_(engine_, s.lightTone ? 1 : 0);
  zhuin_session_set_option_(session_, "auto_pair", s.autoPair ? 1 : 0);
  zhuin_session_set_option_(session_, "simplified", s.simplified ? 1 : 0);
  zhuin_session_set_option_(session_, "fuzzy_en_eng", s.fuzzyEnEng ? 1 : 0);
  zhuin_session_set_option_(session_, "fuzzy_zh_z", s.fuzzyZhZ ? 1 : 0);
  zhuin_session_set_option_(session_, "fuzzy_ch_c", s.fuzzyChC ? 1 : 0);
  zhuin_session_set_option_(session_, "fuzzy_sh_s", s.fuzzyShS ? 1 : 0);
}

void EngineHost::ReloadQuickText() {
  if (session_) zhuin_session_reload_quick_text_(session_);
}

void EngineHost::ReloadLearning() {
  if (session_) zhuin_reload_learning_(engine_);
}

void EngineHost::SetPrivate(bool on) {
  if (on == private_) return;
  private_ = on;
  if (session_) zhuin_set_learning_(engine_, learn_ && !private_ ? 1 : 0);
}

void EngineHost::SetFullWidth(bool on) {
  fullWidth_ = on;
  if (session_) zhuin_session_set_full_width_(session_, on ? 1 : 0);
}

void EngineHost::ReloadUserWords() {
  if (session_) zhuin_reload_user_words_(engine_);
}

bool EngineHost::WouldHandle(unsigned key, bool shift) {
  return Ensure() && zhuin_session_would_handle_(session_, key, shift ? 1 : 0) != 0;
}
bool EngineHost::Key(unsigned key, bool shift) {
  return Ensure() && zhuin_session_key_(session_, key, shift ? 1 : 0) != 0;
}
bool EngineHost::WouldHandleCtrl(unsigned key, bool shift) {
  return Ensure() && zhuin_session_would_handle_ctrl_(session_, key, shift ? 1 : 0) != 0;
}
bool EngineHost::CtrlKey(unsigned key, bool shift) {
  return Ensure() && zhuin_session_ctrl_key_(session_, key, shift ? 1 : 0) != 0;
}
bool EngineHost::SelectRow(unsigned row) {
  return session_ && zhuin_session_select_row_(session_, row) != 0;
}
bool EngineHost::TurnPage(int delta) {
  return session_ && zhuin_session_turn_page_(session_, delta) != 0;
}
bool EngineHost::CandidateMenu(unsigned row) {
  return session_ && zhuin_session_candidate_menu_(session_, row) != 0;
}
void EngineHost::ResetLearning(bool picks, bool sentences) {
  if (session_) zhuin_reset_learning_(engine_, picks ? 1 : 0, sentences ? 1 : 0);
}
bool EngineHost::ToggleGrid() {
  return session_ && zhuin_session_toggle_grid_(session_) != 0;
}
std::wstring EngineHost::Clipboard() {
  return session_ ? FromUtf8(zhuin_session_clipboard_(session_)) : std::wstring();
}
void EngineHost::SetContext(const std::wstring& before) {
  if (session_) zhuin_session_set_context_(session_, ToUtf8(before).c_str());
}
bool EngineHost::Reconvert(const std::wstring& text) {
  return Ensure() && zhuin_session_reconvert_(session_, ToUtf8(text).c_str()) != 0;
}
void EngineHost::Flush() {
  if (session_) zhuin_session_flush_(session_);
}
void EngineHost::Reset() {
  if (session_) zhuin_session_reset_(session_);
}
std::wstring EngineHost::TakeCommit() {
  return session_ ? FromUtf8(zhuin_session_commit_(session_)) : std::wstring();
}
bool EngineHost::Composing() { return session_ && zhuin_session_composing_(session_) != 0; }
std::wstring EngineHost::Preedit() { return session_ ? FromUtf8(zhuin_session_preedit_(session_)) : std::wstring(); }
unsigned EngineHost::Cursor() { return session_ ? zhuin_session_cursor_(session_) : 0; }
bool EngineHost::Choosing() { return session_ && zhuin_session_choosing_(session_) != 0; }

EngineHost::Page EngineHost::GetPage() {
  Page p;
  if (!session_) return p;
  unsigned n = zhuin_session_candidate_count_(session_);
  for (unsigned i = 0; i < n; ++i) {
    p.rows.emplace_back(FromUtf8(zhuin_session_candidate_label_(session_, i)),
                        FromUtf8(zhuin_session_candidate_text_(session_, i)));
  }
  p.selected = zhuin_session_candidate_selected_(session_);
  p.page = zhuin_session_page_(session_);
  p.pages = zhuin_session_page_count_(session_);
  p.title = FromUtf8(zhuin_session_title_(session_));
  p.reading = FromUtf8(zhuin_session_reading_(session_));
  for (unsigned i = 0; i < n; ++i) p.infos.push_back(zhuin_session_candidate_info_(session_, i));
  p.gridCols = zhuin_session_grid_cols_(session_);
  return p;
}
