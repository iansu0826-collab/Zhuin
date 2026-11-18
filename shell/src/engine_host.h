#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include "zhuin.h"

// Loads zhuin_ffi.dll (next to this DLL) lazily and wraps the C ABI.
class EngineHost {
 public:
  EngineHost() = default;
  ~EngineHost();
  EngineHost(const EngineHost&) = delete;
  EngineHost& operator=(const EngineHost&) = delete;

  // Loads the library and model on first use. Returns false if unavailable.
  bool Ensure();

  // Converts Dachen keystrokes into up to n candidate sentences (best first).
  std::vector<std::wstring> Convert(const std::string& keys, unsigned n);
  // Learn from candidate i of the most recent Convert().
  void Commit(unsigned i);
  // True while the last syllable still lacks a tone key / space.
  bool Pending(const std::string& keys);

 private:
  void FreeResult();

  bool tried_ = false;
  HMODULE lib_ = nullptr;
  ZhuinEngine* engine_ = nullptr;
  ZhuinResult* last_ = nullptr;

  decltype(&zhuin_abi_version) abi_ = nullptr;
  decltype(&zhuin_open) open_ = nullptr;
  decltype(&zhuin_close) close_ = nullptr;
  decltype(&zhuin_convert) convert_ = nullptr;
  decltype(&zhuin_result_count) count_ = nullptr;
  decltype(&zhuin_result_text) text_ = nullptr;
  decltype(&zhuin_result_free) free_ = nullptr;
  decltype(&zhuin_commit) commit_ = nullptr;
  decltype(&zhuin_keys_pending) pending_ = nullptr;
};
