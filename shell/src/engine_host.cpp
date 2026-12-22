#include "engine_host.h"
#include "globals.h"
#include "trace.h"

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
  ZHUIN_FN(zhuin_session_cursor_word)    // optional: newer than ABI 14
  ZHUIN_FN(zhuin_session_clear_history)  // optional: newer than ABI 14
#undef ZHUIN_FN
};
Api g;

// The engine: written under g_call, read under g_call. Published by g_ready.
ZhuinEngine* g_engine = nullptr;

// Every call into the engine or a session holds this lock: the text services of different
// threads share the engine, which is not thread-safe.
std::mutex g_call;

// Loading: started at most once; g_ready is set (manual reset) when it has finished, whether
// or not the engine could be opened.
std::once_flag g_started;
HANDLE g_ready = nullptr;

std::wstring TrimTrailingSlash(std::wstring s) {
  while (s.size() > 3 && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
  return s;
}

std::wstring ParentDir(const std::wstring& s) {
  std::wstring t = TrimTrailingSlash(s);
  size_t slash = t.find_last_of(L"\\/");
  return slash == std::wstring::npos ? std::wstring() : t.substr(0, slash);
}

std::wstring BaseName(const std::wstring& s) {
  std::wstring t = TrimTrailingSlash(s);
  size_t slash = t.find_last_of(L"\\/");
  return slash == std::wstring::npos ? t : t.substr(slash + 1);
}

bool HasDotDotSegment(const std::wstring& p) {
  size_t i = 0;
  while (i < p.size()) {
    size_t j = p.find_first_of(L"\\/", i);
    size_t len = (j == std::wstring::npos ? p.size() : j) - i;
    if (len == 2 && p[i] == L'.' && p[i + 1] == L'.') return true;
    if (j == std::wstring::npos) break;
    i = j + 1;
  }
  return false;
}

// Upgrade directories must live under the same installation root as this DLL (never UNC or arbitrary user paths).
bool SameInstallRoot(const std::wstring& mine, const std::wstring& reg) {
  if (mine.empty() || reg.empty()) return false;
  if (reg.size() >= 2 && reg[0] == L'\\' && reg[1] == L'\\') return false;  // reject UNC / device paths
  if (HasDotDotSegment(reg)) return false;
  const std::wstring mp = ParentDir(mine), rp = ParentDir(reg);
  if (mp.size() > 3 && _wcsicmp(mp.c_str(), rp.c_str()) == 0) return true;
  const std::wstring mgp = ParentDir(mp), rgp = ParentDir(rp);
  if (mgp.size() > 3 && _wcsicmp(mgp.c_str(), rgp.c_str()) == 0 &&
      _wcsicmp(BaseName(mine).c_str(), BaseName(reg).c_str()) == 0)
    return true;
  return false;
}

bool ModelExistsIn(const std::wstring& dir, std::wstring* modelOut = nullptr) {
  std::wstring model = dir + L"\\model";
  if (GetFileAttributesW((model + L"\\model.bin").c_str()) == INVALID_FILE_ATTRIBUTES) {
    model = dir + L"\\..\\model";
    if (GetFileAttributesW((model + L"\\model.bin").c_str()) == INVALID_FILE_ATTRIBUTES) return false;
  }
  if (modelOut) *modelOut = std::move(model);
  return true;
}

// Loads zhuin_ffi.dll of `dir` into `api` and opens its model. nullptr if anything is missing or
// the library's ABI is not the one this DLL was built for.
ZhuinEngine* OpenFrom(const std::wstring& dir, Api& api) {
  if (dir.empty()) return nullptr;
  HMODULE lib = LoadLibraryExW((dir + L"\\zhuin_ffi.dll").c_str(), nullptr,
                               LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!lib) return nullptr;
  Api& a = api;  // the loads below fill `api`
  bool ok = true;
#define ZHUIN_LOAD(name) ok &= Load(lib, #name, a.name##_);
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
  Load(lib, "zhuin_session_cursor_word", a.zhuin_session_cursor_word_);      // optional
  Load(lib, "zhuin_session_clear_history", a.zhuin_session_clear_history_);  // optional
  if (!ok || a.zhuin_abi_version_() != ZHUIN_ABI_VERSION) {
    FreeLibrary(lib);
    return nullptr;
  }
  std::wstring model;
  if (!ModelExistsIn(dir, &model)) {
    FreeLibrary(lib);
    return nullptr;
  }
  const std::wstring udir = UserDataDir();
  const std::string user = udir.empty() ? std::string() : ToUtf8(udir + L"\\user.tsv");
  ZhuinEngine* e = a.zhuin_open_(ToUtf8(model).c_str(), user.empty() ? nullptr : user.c_str());
  if (!e) {
    FreeLibrary(lib);
    return nullptr;
  }
  return e;
}

bool HasZlmRerank(const std::wstring& dir) {
  std::wstring model;
  if (dir.empty() || !ModelExistsIn(dir, &model)) return false;
  return GetFileAttributesW((model + L"\\rerank\\rerank.zlm").c_str()) != INVALID_FILE_ATTRIBUTES;
}

// Cached per-dir ZLM check (called with g_call held).
bool HasZlmRerankCached(const std::wstring& dir) {
  static std::wstring cachedDir;
  static bool cachedHas = false;
  if (dir != cachedDir) {
    cachedDir = dir;
    cachedHas = HasZlmRerank(dir);
  }
  return cachedHas;
}

// The folder of the IME DLL registered in HKLM (after an upgrade: the new version's), "" if unknown/untrusted.
std::wstring RegisteredDir() {
  wchar_t key[160], path[MAX_PATH * 2] = {};
  wchar_t clsid[64] = {};
  StringFromGUID2(c_clsidZhuin, clsid, 64);
  swprintf_s(key, L"Software\\Classes\\CLSID\\%s\\InprocServer32", clsid);
  DWORD size = sizeof(path);
  if (RegGetValueW(HKEY_LOCAL_MACHINE, key, nullptr, RRF_RT_REG_SZ, nullptr, path, &size) != ERROR_SUCCESS) return {};
  std::wstring p(path);
  const size_t slash = p.find_last_of(L'\\');
  if (slash == std::wstring::npos) return {};
  std::wstring dir = p.substr(0, slash);
  const std::wstring mine = ModuleDir();
  if (!SameInstallRoot(mine, dir)) return {};
  return dir;
}

// The folder the running engine came from (under g_call).
std::wstring g_dir;

// Before the engine is published: starts neural reranking (its model loads on its own thread) and
// converts two syllables, so the pages every conversion needs are in memory before the first key.
// Nothing is committed, so nothing is learned.
void WarmEngine(const Api& a, ZhuinEngine* e, const std::wstring& dir) {
  ZhuinSession* s = a.zhuin_session_new_(e);
  if (!s) return;
  if (LoadSettings().rerank && (HasZlmRerank(dir) || !InAppContainer())) a.zhuin_session_set_option_(s, "rerank", 1);
  for (const char* k = "su3cl3"; *k; ++k) a.zhuin_session_key_(s, static_cast<unsigned char>(*k), 0);
  a.zhuin_session_reset_(s);
  a.zhuin_session_free_(s);
}

// Loads the engine. Runs once, on the loader thread: the newest installed
// version's engine when its ABI is this DLL's (a program started before an upgrade), else the
// one next to this DLL.
void LoadEngine() {
  const double t0 = TraceMs();
  const std::wstring mine = ModuleDir(), reg = RegisteredDir();
  Api api;
  ZhuinEngine* e = nullptr;
  std::wstring chosenDir = mine;
  if (!reg.empty() && _wcsicmp(reg.c_str(), mine.c_str()) != 0) {
    e = OpenFrom(reg, api);
    if (e) chosenDir = reg;
  }
  if (!e) {
    api = Api{};
    e = OpenFrom(mine, api);
    chosenDir = mine;
  }
  const double t1 = TraceMs();
  if (e) WarmEngine(api, e, chosenDir);
  Trace(L"engine loaded=%d open=%.1f ms warm=%.1f ms", e ? 1 : 0, t1 - t0, TraceMs() - t1);
  std::lock_guard<std::mutex> lock(g_call);
  g = api;
  g_engine = e;
  g_dir = chosenDir;
}

DWORD WINAPI LoaderThread(LPVOID) {
  LoadEngine();
  SetEvent(g_ready);
  return 0;
}

// A background thread is going to run code of this DLL: never unload it.
void PinThisDll() {
  HMODULE self = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                     reinterpret_cast<LPCWSTR>(&LoaderThread), &self);
}

// Starts loading (once per process) on a new thread; here and now only if there can be none.
void StartLoading() {
  std::call_once(g_started, [] {
    PinThisDll();  // the engine lives as long as the process (its DLL is never unloaded either)
    g_ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE t = g_ready ? CreateThread(nullptr, 0, LoaderThread, nullptr, 0, nullptr) : nullptr;
    if (t) {
      CloseHandle(t);
    } else {
      LoadEngine();
      if (g_ready) SetEvent(g_ready);
    }
  });
}

// Waits up to `ms` for initial engine load to finish. Returns true once loading has completed.
// After one wait in vain the next calls only look: a program must not hang again at every key.
bool WaitEngineReady(DWORD ms) {
  static std::atomic<bool> gaveUp{false};
  StartLoading();
  if (!g_ready || WaitForSingleObject(g_ready, gaveUp.load() ? 0 : ms) == WAIT_OBJECT_0) return true;
  if (!gaveUp.exchange(true)) Trace(L"engine not ready after %lu ms", ms);
  return false;
}

// ---- After logon: the engine's files into the system's file cache

// Reads [from, to) of a file and throws it away. to = 0: up to the end.
void ReadThrough(const std::wstring& path, ULONGLONG from, ULONGLONG to) {
  HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return;
  constexpr DWORD kChunk = 1 << 20;
  std::unique_ptr<BYTE[]> buf(new (std::nothrow) BYTE[kChunk]);
  LARGE_INTEGER pos;
  pos.QuadPart = static_cast<LONGLONG>(from);
  if (buf && SetFilePointerEx(h, pos, nullptr, FILE_BEGIN)) {
    DWORD got = 0;
    for (ULONGLONG at = from; to == 0 || at < to; at += got)
      if (!ReadFile(h, buf.get(), kChunk, &got, nullptr) || got == 0) break;
  }
  CloseHandle(h);
}

// Where the lexicon ends in model.bin ("ZHN3", u64 length, lexicon, language model); 0 if unreadable.
ULONGLONG LexiconEnd(const std::wstring& path) {
  HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return 0;
  BYTE head[12] = {};
  DWORD got = 0;
  ULONGLONG len = 0;
  if (ReadFile(h, head, sizeof(head), &got, nullptr) && got == sizeof(head) && memcmp(head, "ZHN3", 4) == 0) {
    memcpy(&len, head + 4, sizeof(len));
    len += sizeof(head);
  }
  CloseHandle(h);
  return len;
}

DWORD WINAPI WarmFilesThread(LPVOID) {
  std::wstring dir = RegisteredDir(), model;
  if (dir.empty()) dir = ModuleDir();
  if (dir.empty() || !ModelExistsIn(dir, &model)) return 0;
  const double t0 = TraceMs();
  // What every load reads first, then the language model, which conversions read all over.
  const std::wstring bin = model + L"\\model.bin";
  const ULONGLONG lexicon = LexiconEnd(bin);
  if (lexicon) ReadThrough(bin, 0, lexicon);
  ReadThrough(dir + L"\\zhuin_ffi.dll", 0, 0);
  ReadThrough(model + L"\\rerank\\rerank.zlm", 0, 0);
  ReadThrough(model + L"\\rerank\\vocab.tsv", 0, 0);
  MEMORYSTATUSEX mem = {};
  mem.dwLength = sizeof(mem);
  const bool all = lexicon && GlobalMemoryStatusEx(&mem) && mem.ullAvailPhys >= (2ULL << 30);
  if (all) ReadThrough(bin, lexicon, 0);
  Trace(L"file cache warmed all=%d %.0f ms", all ? 1 : 0, TraceMs() - t0);
  return 0;
}

// ---- After an upgrade: the new version's engine, without restarting the program
//
// A program keeps the IME DLL it loaded (this one) until it ends, but this DLL can load the
// engine (zhuin_ffi.dll and the model) of the newly installed version: when the registered
// IME DLL is in another folder and that folder's engine has this DLL's ABI, it is opened in the
// background; once no text service of the process is composing, every session is closed and
// opened again on the new engine (and the old engine closed; its library stays loaded).

std::vector<EngineHost*> g_hosts;     // text services with a session (under g_call)
std::atomic<bool> g_checking{false};  // a new engine is being opened
ULONGLONG g_lastCheck = 0;            // under g_call
std::wstring g_failedDir;             // a folder whose engine could not be used (under g_call)
Api g_next;
ZhuinEngine* g_nextEngine = nullptr;  // opened, waiting for an idle moment (under g_call)
std::wstring g_nextDir;

DWORD WINAPI UpgradeThread(LPVOID p) {
  std::unique_ptr<std::wstring> dir(static_cast<std::wstring*>(p));
  Api api;
  ZhuinEngine* e = OpenFrom(*dir, api);
  if (e) WarmEngine(api, e, *dir);
  {
    std::lock_guard<std::mutex> lock(g_call);
    if (e) {
      if (g_nextEngine) g_next.zhuin_close_(g_nextEngine);
      g_next = api;
      g_nextEngine = e;
      g_nextDir = *dir;
    } else {
      g_failedDir = *dir;
    }
  }
  g_checking.store(false);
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
  std::wstring curDir, failedDir;
  {
    std::lock_guard<std::mutex> lock(g_call);
    if (!g_engine && !g_nextEngine) return;  // not loaded yet: loading takes the newest version
    if (g_nextEngine) {
      SwapEngineIfIdle();
      return;
    }
    const ULONGLONG now = GetTickCount64();
    if (g_checking.load() || now - g_lastCheck < 2000) return;
    g_lastCheck = now;
    curDir = g_dir;
    failedDir = g_failedDir;
  }
  const std::wstring dir = RegisteredDir();
  if (dir.empty() || _wcsicmp(dir.c_str(), curDir.c_str()) == 0 || _wcsicmp(dir.c_str(), failedDir.c_str()) == 0) return;
  if (GetFileAttributesW((dir + L"\\zhuin_ffi.dll").c_str()) == INVALID_FILE_ATTRIBUTES) return;
  if (!ModelExistsIn(dir)) return;  // installer still laying down model.bin: try again later without blacklisting
  if (g_checking.exchange(true)) return;
  auto* arg = new (std::nothrow) std::wstring(dir);
  if (!arg) {
    g_checking.store(false);
    return;
  }
  HANDLE t = CreateThread(nullptr, 0, UpgradeThread, arg, 0, nullptr);
  if (t) {
    CloseHandle(t);
  } else {
    delete arg;
    g_checking.store(false);
  }
}

EngineHost::~EngineHost() {
  // Only this session goes; the engine stays for the process (it saves what it learns at once).
  std::lock_guard<std::mutex> lock(g_call);
  g_hosts.erase(std::remove(g_hosts.begin(), g_hosts.end(), this), g_hosts.end());
  if (session_) g.zhuin_session_free_(session_);
  session_ = nullptr;
}

void EngineHost::Preload() { StartLoading(); }

void EngineHost::WarmFileCache() {
  static std::once_flag once;
  std::call_once(once, [] {
    // The first program of the session does it; its handle marks it done while that program runs
    // (usually File Explorer). Doing it again later only reads what is cached already.
    HANDLE mark = CreateMutexW(nullptr, FALSE, L"Local\\ZhuinModelWarm");
    if (!mark) return;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
      CloseHandle(mark);
      return;
    }
    PinThisDll();
    HANDLE t = CreateThread(nullptr, 0, WarmFilesThread, nullptr, CREATE_SUSPENDED, nullptr);
    if (!t) {
      CloseHandle(mark);
      return;
    }
    SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL);
    ResumeThread(t);
    CloseHandle(t);
  });
}

bool EngineHost::Ensure() {
  {
    std::lock_guard<std::mutex> lock(g_call);
    if (session_) return true;
    if (tried_) return false;
  }
  // A key press: wait for the engine (usually loaded since the field got the focus), but not
  // forever: until it is there, keys pass through as on a plain keyboard.
  const double t0 = TraceMs();
  if (!WaitEngineReady(4000)) return false;
  const double t1 = TraceMs();
  const ZhuinSettings s = LoadSettings();
  std::lock_guard<std::mutex> lock(g_call);
  if (session_) return true;
  if (!g_engine || tried_) return false;
  tried_ = true;
  session_ = g.zhuin_session_new_(g_engine);
  if (!session_) return false;
  g_hosts.push_back(this);
  g.zhuin_session_set_full_width_(session_, fullWidth_ ? 1 : 0);
  ApplySettingsLocked(s);
  Trace(L"session ready: waited %.1f ms for the engine, session %.1f ms", t1 - t0, TraceMs() - t1);
  return true;
}

// Learning is a setting of the shared engine, but a private field is one thread's: set it for
// this text service before each call that may learn. Call with g_call held.
void EngineHost::Sync() {
  if (g_engine && g.zhuin_set_learning_) {
    g.zhuin_set_learning_(g_engine, (learn_ && !private_ && !InAppContainer()) ? 1 : 0);
  }
}

void EngineHost::ApplySettingsLocked(const ZhuinSettings& s) {
  learn_ = s.learn;
  if (!session_ || !g_engine) return;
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
  g.zhuin_session_set_option_(session_, "rerank", s.rerank && (HasZlmRerankCached(g_dir) || !InAppContainer()) ? 1 : 0);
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

void EngineHost::ApplySettings(const ZhuinSettings& s) {
  std::lock_guard<std::mutex> lock(g_call);
  ApplySettingsLocked(s);
}

// The engine-wide reloads below are asked for by every text service that notices the change;
// doing them again is harmless.
void EngineHost::ReloadQuickText() {
  std::lock_guard<std::mutex> lock(g_call);
  if (!session_) return;
  g.zhuin_session_reload_quick_text_(session_);
}

void EngineHost::ReloadLearning() {
  std::lock_guard<std::mutex> lock(g_call);
  if (!session_ || !g_engine) return;
  g.zhuin_reload_learning_(g_engine);
}

void EngineHost::SetPrivate(bool on) {
  std::lock_guard<std::mutex> lock(g_call);
  private_ = on;
}

void EngineHost::SetFullWidth(bool on) {
  std::lock_guard<std::mutex> lock(g_call);
  fullWidth_ = on;
  if (!session_) return;
  g.zhuin_session_set_full_width_(session_, on ? 1 : 0);
}

bool EngineHost::ReloadUserWords() {
  std::lock_guard<std::mutex> lock(g_call);
  if (!session_ || !g_engine) return false;
  return g.zhuin_reload_user_words_(g_engine) >= 0;
}

void EngineHost::ResetLearning(bool picks, bool sentences) {
  std::lock_guard<std::mutex> lock(g_call);
  if (!session_ || !g_engine) return;
  g.zhuin_reset_learning_(g_engine, picks ? 1 : 0, sentences ? 1 : 0);
}

#define LOCKED std::lock_guard<std::mutex> lock(g_call)
bool EngineHost::WouldHandle(unsigned key, bool shift) {
  if (!Ensure()) return false;
  LOCKED;
  if (!session_) return false;
  return g.zhuin_session_would_handle_(session_, key, shift ? 1 : 0) != 0;
}
bool EngineHost::Key(unsigned key, bool shift) {
  if (!Ensure()) return false;
  LOCKED;
  if (!session_) return false;
  Sync();
  return g.zhuin_session_key_(session_, key, shift ? 1 : 0) != 0;
}
bool EngineHost::WouldHandleCtrl(unsigned key, bool shift) {
  if (!Ensure()) return false;
  LOCKED;
  if (!session_) return false;
  return g.zhuin_session_would_handle_ctrl_(session_, key, shift ? 1 : 0) != 0;
}
bool EngineHost::CtrlKey(unsigned key, bool shift) {
  if (!Ensure()) return false;
  LOCKED;
  if (!session_) return false;
  Sync();
  return g.zhuin_session_ctrl_key_(session_, key, shift ? 1 : 0) != 0;
}
bool EngineHost::SelectRow(unsigned row) {
  LOCKED;
  if (!session_) return false;
  Sync();
  return g.zhuin_session_select_row_(session_, row) != 0;
}
bool EngineHost::TurnPage(int delta) {
  LOCKED;
  if (!session_) return false;
  return g.zhuin_session_turn_page_(session_, delta) != 0;
}
bool EngineHost::CandidateMenu(unsigned row) {
  LOCKED;
  if (!session_) return false;
  Sync();
  return g.zhuin_session_candidate_menu_(session_, row) != 0;
}
bool EngineHost::ToggleGrid() {
  LOCKED;
  if (!session_) return false;
  return g.zhuin_session_toggle_grid_(session_) != 0;
}
std::wstring EngineHost::Clipboard() {
  LOCKED;
  if (!session_) return {};
  return FromUtf8(g.zhuin_session_clipboard_(session_));
}
void EngineHost::SetContext(const std::wstring& before) {
  LOCKED;
  if (!session_) return;
  g.zhuin_session_set_context_(session_, ToUtf8(before).c_str());
}
bool EngineHost::Reconvert(const std::wstring& text) {
  if (!Ensure()) return false;
  LOCKED;
  if (!session_) return false;
  return g.zhuin_session_reconvert_(session_, ToUtf8(text).c_str()) != 0;
}
void EngineHost::Flush() {
  LOCKED;
  if (!session_) return;
  Sync();
  g.zhuin_session_flush_(session_);
}
void EngineHost::Reset() {
  LOCKED;
  if (!session_) return;
  g.zhuin_session_reset_(session_);
}
void EngineHost::ClearHistory() {
  LOCKED;
  if (!session_ || !g.zhuin_session_clear_history_) return;
  g.zhuin_session_clear_history_(session_);
}
std::wstring EngineHost::TakeCommit(int* caretMove) {
  if (caretMove) *caretMove = 0;
  LOCKED;
  if (!session_) return {};
  std::wstring text = FromUtf8(g.zhuin_session_commit_(session_));
  int move = g.zhuin_session_caret_move_(session_);
  if (caretMove) *caretMove = move;
  return text;
}
std::pair<unsigned, unsigned> EngineHost::Selection() {
  LOCKED;
  if (!session_) return {0, 0};
  uint32_t a = 0, b = 0;
  if (!g.zhuin_session_selection_(session_, &a, &b)) return {0, 0};
  return {a, b};
}
std::pair<unsigned, unsigned> EngineHost::CursorWord() {
  LOCKED;
  if (!session_) return {0, 0};
  uint32_t a = 0, b = 0;
  if (!g.zhuin_session_cursor_word_ || !g.zhuin_session_cursor_word_(session_, &a, &b)) return {0, 0};
  return {a, b};
}
std::wstring EngineHost::Notice() {
  LOCKED;
  if (!session_) return {};
  return FromUtf8(g.zhuin_session_notice_(session_));
}
bool EngineHost::Composing() {
  LOCKED;
  if (!session_) return false;
  return g.zhuin_session_composing_(session_) != 0;
}
std::wstring EngineHost::Preedit() {
  LOCKED;
  if (!session_) return {};
  return FromUtf8(g.zhuin_session_preedit_(session_));
}
unsigned EngineHost::Cursor() {
  LOCKED;
  if (!session_) return 0;
  return g.zhuin_session_cursor_(session_);
}
bool EngineHost::Choosing() {
  LOCKED;
  if (!session_) return false;
  return g.zhuin_session_choosing_(session_) != 0;
}

EngineHost::Page EngineHost::GetPage() {
  Page p;
  LOCKED;
  if (!session_) return p;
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
