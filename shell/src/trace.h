#pragma once
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <cwchar>

// Diagnostic log, off unless settings.ini has Trace=1: one line per event, appended to
// zhuin-trace.log in the temporary folder of the process (for a sandboxed program that is
// %LOCALAPPDATA%\Packages\<package>\AC\Temp).
inline bool& TraceOn() {
  static bool on = false;
  return on;
}

inline void Trace(const wchar_t* fmt, ...) {
  if (!TraceOn()) return;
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
  HANDLE h = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return;
  DWORD written = 0;
  WriteFile(h, utf8, static_cast<DWORD>(n - 1), &written, nullptr);
  CloseHandle(h);
}
