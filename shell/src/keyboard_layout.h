#pragma once
#include <windows.h>
#include <string>
#include <vector>

// Key roles and actions for the custom floating touch keyboard.
enum class KeyKind {
  Char,       // normal letter / Bopomofo / digit / punctuation
  Tone,       // Bopomofo tone key (3, 4, 6, 7) or Space
  Func,       // Backspace, Enter, Shift, Esc, Tab, Arrows, etc.
  Mode,       // 中/英, 全/半, 符號頁, 符號表(`), 展開/精簡
};

enum class KeyAction {
  VirtualKey,   // SendInput virtual key (with optional forced Shift/Ctrl)
  UnicodeText,  // SendInput KEYEVENTF_UNICODE string
  Shift,        // Toggle / lock Shift state
  ToggleSymbols,// Switch between main layer and punctuation/symbol layer
  ToggleChinese,// Tap Shift (or trigger IME Chinese/English switch)
  ToggleWidth,  // Shift+Space
  OpenSymMenu,  // Send '`' to open Zhuin's built-in symbol grid
  ToggleExpand, // Toggle compact <-> expanded controls
  OpenSettings, // Launch zhuin_settings.exe
  MinimizeFab,  // Collapse into the edge floating button
  Close,        // Hide keyboard
};

struct KeyDef {
  std::wstring primary;      // main legend (e.g. "ㄅ", "a", "，", "⌫")
  std::wstring secondary;    // sub legend (e.g. "1", "Q", "一聲")
  float units = 1.0f;        // relative width in layout units (row sum = 12.5u)
  KeyKind kind = KeyKind::Char;
  KeyAction action = KeyAction::VirtualKey;
  WORD vk = 0;               // virtual key when action == VirtualKey
  bool forceShift = false;
  bool forceCtrl = false;
  bool repeatable = false;   // long-press auto-repeat (Backspace, arrows)
  std::vector<std::wstring> alternates;  // long-press quick-pick variants
};

struct KeyRow {
  std::vector<KeyDef> keys;
};

struct KeyboardLayoutSpec {
  std::vector<KeyRow> rows;
  float totalUnits = 12.5f;
};

// Build the key rows for the current mode:
// chinese: IME is in Chinese mode (false = English QWERTY)
// shifted: Shift active / locked
// symbols: punctuation & symbols layer
// expanded: include extra control/navigation row (Esc, Tab, Home, End, PgUp/Dn, Arrows)
KeyboardLayoutSpec BuildKeyboardLayout(bool chinese, bool shifted, bool symbols, bool expanded);
