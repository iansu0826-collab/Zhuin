#pragma once
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <vector>

// Shared lightweight Win32 helpers (no Direct2D dependency; safe for all targets).

template <class T>
inline void SafeRelease(T*& p) {
  if (p) {
    p->Release();
    p = nullptr;
  }
}

inline HMODULE SystemLib(const wchar_t* name) {
  return LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
}

// High-resolution monotonic clock in milliseconds and cubic ease-out animation helpers.
inline double NowMs() {
  static LARGE_INTEGER freq = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return f;
  }();
  LARGE_INTEGER c;
  QueryPerformanceCounter(&c);
  return static_cast<double>(c.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart);
}

inline float Progress(double start, double ms) {
  if (start <= 0) return 1.0f;
  return static_cast<float>(std::clamp((NowMs() - start) / ms, 0.0, 1.0));
}

inline float EaseOut(float t) {
  const float u = 1.0f - t;
  return 1.0f - u * u * u;
}

// Settings > Accessibility > Text size (100% - maxPercent%).
inline float WindowsTextScale(float maxPercent = 225.0f) {
  DWORD v = 100, size = sizeof(v);
  if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Accessibility", L"TextScaleFactor", RRF_RT_REG_DWORD,
                   nullptr, &v, &size) != ERROR_SUCCESS) {
    v = 100;
  }
  return std::clamp(static_cast<float>(v), 100.0f, maxPercent) / 100.0f;
}

inline std::string ToUtf8(const std::wstring& w) {
  if (w.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string out(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
  return out;
}

inline std::wstring FromUtf8(const char* s) {
  if (!s || !*s) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
  if (n <= 1) return {};
  std::wstring out(static_cast<size_t>(n - 1), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s, -1, out.data(), n);
  return out;
}

inline std::wstring FromUtf8(const std::string& s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring out(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
  return out;
}

// The folder of a loaded module (nullptr: the program), "" if unknown.
inline std::wstring ModuleFolder(HMODULE module) {
  std::vector<wchar_t> buf(MAX_PATH);
  for (;;) {
    const DWORD n = GetModuleFileNameW(module, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0) return {};
    if (n < buf.size()) {
      const std::wstring p(buf.data(), n);
      const size_t slash = p.find_last_of(L"\\/");
      return slash == std::wstring::npos ? std::wstring() : p.substr(0, slash);
    }
    if (buf.size() >= 32768) return {};
    buf.resize(buf.size() * 2);
  }
}

// A known folder of the current user, or of the user of `token`; "" if it cannot be found.
inline std::wstring KnownFolder(REFKNOWNFOLDERID id, HANDLE token = nullptr) {
  PWSTR p = nullptr;
  std::wstring out;
  if (SUCCEEDED(SHGetKnownFolderPath(id, 0, token, &p)) && p) out = p;
  if (p) CoTaskMemFree(p);
  return out;
}

// Full path of a program in System32, "" if the folder is unknown (never a bare name to search for).
inline std::wstring SystemExePath(const wchar_t* name) {
  wchar_t sys[MAX_PATH] = {};
  const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) return {};
  return std::wstring(sys, n) + (sys[n - 1] == L'\\' ? L"" : L"\\") + name;
}

// Runs elevated or as SYSTEM (also when that cannot be found out).
inline bool ProcessPrivileged() {
  static const bool privileged = [] {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return true;
    TOKEN_ELEVATION elev = {};
    DWORD size = sizeof(elev);
    bool yes = GetTokenInformation(tok, TokenElevation, &elev, sizeof(elev), &size) && elev.TokenIsElevated;
    BYTE sid[SECURITY_MAX_SID_SIZE], user[256];
    DWORD sidSize = sizeof(sid), userSize = sizeof(user);
    if (!yes && CreateWellKnownSid(WinLocalSystemSid, nullptr, sid, &sidSize) &&
        GetTokenInformation(tok, TokenUser, user, sizeof(user), &userSize)) {
      const PSID me = reinterpret_cast<TOKEN_USER*>(user)->User.Sid;
      yes = me && EqualSid(me, sid);
    }
    CloseHandle(tok);
    return yes;
  }();
  return privileged;
}

// Replaces a file through a new temporary file next to it, so that nobody reads half of it.
inline bool WriteFileAtomic(const std::wstring& path, const void* data, size_t size) {
  static std::atomic<unsigned> seq{0};
  std::wstring tmp;
  HANDLE h = INVALID_HANDLE_VALUE;
  for (int i = 0; i < 8 && h == INVALID_HANDLE_VALUE; ++i) {
    tmp = path + L".tmp" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(seq.fetch_add(1));
    h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE && GetLastError() != ERROR_FILE_EXISTS) return false;
  }
  if (h == INVALID_HANDLE_VALUE) return false;
  DWORD done = 0;
  const bool ok = size == 0 || (WriteFile(h, data, static_cast<DWORD>(size), &done, nullptr) && done == size);
  CloseHandle(h);
  if (ok) {
    // A reader may have the file open for a moment.
    for (int i = 0; i < 20; ++i) {
      if (MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
      Sleep(10);
    }
  }
  DeleteFileW(tmp.c_str());
  return false;
}
inline bool WriteFileAtomic(const std::wstring& path, const std::string& data) {
  return WriteFileAtomic(path, data.data(), data.size());
}
