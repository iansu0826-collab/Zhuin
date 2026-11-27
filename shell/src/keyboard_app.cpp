#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include "keyboard_ipc.h"
#include "keyboard_window.h"

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  auto hasFlag = [&](const wchar_t* flag) {
    for (int i = 1; argv && i < argc; ++i)
      if (_wcsicmp(argv[i], flag) == 0) return true;
    return false;
  };
  const bool wantToggle = hasFlag(L"/toggle");
  const bool wantShow = hasFlag(L"/show");
  const bool wantHide = hasFlag(L"/hide");
  const bool wantFab = hasFlag(L"/fab");
  const bool wantBackground = hasFlag(L"/background");
  const bool wantQuit = hasFlag(L"/quit");
  if (argv) LocalFree(argv);

  HANDLE mutex = CreateMutexW(nullptr, FALSE, kTouchKeyboardMutex);
  if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
    if (HWND host = FindWindowW(kTouchKeyboardHostClass, nullptr)) {
      WPARAM cmd = kKbCmdShow;
      if (wantQuit) cmd = kKbCmdQuit;
      else if (wantHide) cmd = kKbCmdHide;
      else if (wantToggle) cmd = kKbCmdToggle;
      else if (wantFab) cmd = kKbCmdShowFab;
      else if (wantBackground) cmd = kKbCmdReloadSettings;
      PostMessageW(host, MsgTouchKeyboardCmd(), cmd, 0);
    }
    CloseHandle(mutex);
    return 0;
  }

  if (wantQuit || wantHide) {
    if (mutex) CloseHandle(mutex);
    return 0;
  }

  using SetCtx = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
  auto setCtx = reinterpret_cast<SetCtx>(
      reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext")));
  if (!setCtx || !setCtx(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) SetProcessDPIAware();

  const HRESULT oleHr = OleInitialize(nullptr);
  KeyboardWindow kb;
  const bool startVisible = wantShow || wantToggle || (!wantBackground && !wantFab);
  if (!kb.Init(inst, startVisible, wantFab)) {
    if (SUCCEEDED(oleHr)) OleUninitialize();
    if (mutex) CloseHandle(mutex);
    return 1;
  }

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  if (SUCCEEDED(oleHr)) OleUninitialize();
  if (mutex) CloseHandle(mutex);
  return 0;
}
