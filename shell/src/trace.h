#pragma once
#include <windows.h>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cwchar>
#include "ui_util.h"

// Diagnostic log, off unless settings.ini has Trace=1: one line per event, appended to
// zhuin-trace.log in the temporary folder of the process (for a sandboxed program that is
// %LOCALAPPDATA%\Packages\<package>\AC\Temp).
inline std::atomic<bool>& TraceOn() {
  static std::atomic<bool> on{false};
  return on;
}

// Milliseconds with a fraction, for durations in the log (GetTickCount steps by about 16 ms).
inline double TraceMs() {
  LARGE_INTEGER now, freq;
  QueryPerformanceCounter(&now);
  QueryPerformanceFrequency(&freq);
  return 1000.0 * static_cast<double>(now.QuadPart) / static_cast<double>(freq.QuadPart);
}

inline void Trace(const wchar_t* fmt, ...) {
  // Never into %TEMP% from elevated or SYSTEM processes (a link planted there could redirect the write).
  if (!TraceOn().load(std::memory_order_relaxed) || ProcessPrivileged()) return;
  wchar_t msg[600];
  va_list args;
  va_start(args, fmt);
  _vsnwprintf_s(msg, _countof(msg), _TRUNCATE, fmt, args);
  va_end(args);
  wchar_t exe[MAX_PATH] = {};
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  const wchar_t* base = wcsrchr(exe, L'\\');
  base = base ? base + 1 : exe;
  wchar_t line[800];
  _snwprintf_s(line, _countof(line), _TRUNCATE, L"%lu %ls %lu %ls\r\n", GetTickCount(), base, GetCurrentProcessId(), msg);
  char utf8[2400];
  int n = WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8, sizeof(utf8), nullptr, nullptr);
  if (n <= 1) return;
  wchar_t path[MAX_PATH + 32];
  DWORD len = GetTempPathW(MAX_PATH, path);
  if (len == 0 || len >= MAX_PATH) return;
  wcscat_s(path, L"zhuin-trace.log");
  HANDLE h = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (h == INVALID_HANDLE_VALUE) return;
  BY_HANDLE_FILE_INFORMATION fi = {};
  if (GetFileInformationByHandle(h, &fi) && !(fi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
    DWORD written = 0;
    WriteFile(h, utf8, static_cast<DWORD>(n - 1), &written, nullptr);
  }
  CloseHandle(h);
}
