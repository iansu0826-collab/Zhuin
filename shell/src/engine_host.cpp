#include "engine_host.h"
#include "globals.h"
#include <shlobj.h>

namespace {

std::wstring ModuleDir() {
  wchar_t path[MAX_PATH];
  DWORD n = GetModuleFileNameW(g_hInst, path, MAX_PATH);
  std::wstring p(path, n);
  size_t slash = p.find_last_of(L"\\/");
  return slash == std::wstring::npos ? L"." : p.substr(0, slash);
}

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
  FreeResult();
  if (engine_ && close_) close_(engine_);
  // The library stays loaded for the life of the process (TSF DLLs are
  // unloaded unpredictably; unloading a Rust cdylib is not worth the risk).
}

bool EngineHost::Ensure() {
  if (engine_) return true;
  if (tried_) return false;
  tried_ = true;

  std::wstring dir = ModuleDir();
  lib_ = LoadLibraryW((dir + L"\\zhuin_ffi.dll").c_str());
  if (!lib_) return false;
  if (!(Load(lib_, "zhuin_abi_version", abi_) && Load(lib_, "zhuin_open", open_) &&
        Load(lib_, "zhuin_close", close_) && Load(lib_, "zhuin_convert", convert_) &&
        Load(lib_, "zhuin_result_count", count_) && Load(lib_, "zhuin_result_text", text_) &&
        Load(lib_, "zhuin_result_free", free_) && Load(lib_, "zhuin_commit", commit_) &&
        Load(lib_, "zhuin_keys_pending", pending_)))
    return false;
  if (abi_() != ZHUIN_ABI_VERSION) return false;

  // User data: %APPDATA%\Zhuin\user.tsv
  std::string user;
  wchar_t appdata[MAX_PATH];
  if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, appdata))) {
    user = ToUtf8(std::wstring(appdata) + L"\\Zhuin\\user.tsv");
  }
  // Model: <dll dir>\model, else the shared <dll dir>\..\model (x64/x86 side by side).
  std::wstring model = dir + L"\\model";
  if (GetFileAttributesW((model + L"\\model.bin").c_str()) == INVALID_FILE_ATTRIBUTES) model = dir + L"\\..\\model";
  engine_ = open_(ToUtf8(model).c_str(), user.empty() ? nullptr : user.c_str());
  return engine_ != nullptr;
}

void EngineHost::FreeResult() {
  if (last_ && free_) free_(last_);
  last_ = nullptr;
}

std::vector<std::wstring> EngineHost::Convert(const std::string& keys, unsigned n) {
  std::vector<std::wstring> out;
  if (!Ensure() || keys.empty()) return out;
  FreeResult();
  last_ = convert_(engine_, keys.c_str(), n);
  if (!last_) return out;
  unsigned count = count_(last_);
  for (unsigned i = 0; i < count; ++i) out.push_back(FromUtf8(text_(last_, i)));
  return out;
}

void EngineHost::Commit(unsigned i) {
  if (engine_ && last_ && commit_) commit_(engine_, last_, i);
}

bool EngineHost::Pending(const std::string& keys) {
  if (!Ensure() || !pending_) return false;
  return pending_(keys.c_str()) != 0;
}
