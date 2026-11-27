#pragma once
#include <windows.h>

// Shared window names and cross-process messages between zhuin_tip.dll, zhuin_settings.exe,
// and zhuin_keyboard.exe.
inline constexpr wchar_t kTouchKeyboardClass[] = L"ZhuinTouchKeyboard";
inline constexpr wchar_t kTouchKeyboardHostClass[] = L"ZhuinTouchKeyboardHost";
inline constexpr wchar_t kTouchKeyboardFabClass[] = L"ZhuinTouchFab";
inline constexpr wchar_t kTouchKeyboardMutex[] = L"Local\\ZhuinTouchKeyboard";

enum TouchKeyboardCmd : WPARAM {
  kKbCmdShow = 1,
  kKbCmdHide = 2,
  kKbCmdToggle = 3,
  kKbCmdShowFab = 4,
  kKbCmdReloadSettings = 5,
  kKbCmdQuit = 6,
};

enum TouchKeyboardStateFlag : WPARAM {
  kKbStateChinese = 0x01,
  kKbStateFullWidth = 0x02,
  kKbStateSimplified = 0x04,
  kKbStateChinesePunct = 0x08,
  kKbStateHasFocus = 0x10,
  kKbStateSecure = 0x20,
};

inline UINT MsgTouchKeyboardCmd() {
  static UINT msg = RegisterWindowMessageW(L"Zhuin.TouchKeyboard.Command");
  return msg;
}

inline UINT MsgTouchKeyboardSync() {
  static UINT msg = RegisterWindowMessageW(L"Zhuin.TouchKeyboard.SyncState");
  return msg;
}
