#pragma once
#include <windows.h>

// Shared visual theme, colour palette, DWM backdrop, and per-monitor DPI helpers
// used by CandidateWindow, SettingsUI, and ZhuinTouchKeyboard.
struct ThemePresetColors {
  COLORREF bg, text, label, border, accent;
  bool dark;
};

struct ThemePalette {
  COLORREF bg, text, label, border, bar, selText;
  COLORREF hover, sel;  // drawn with the alpha below over bg
  float hoverAlpha, selAlpha;
  bool highContrast;
  COLORREF muted;  // select key labels, page numbers, secondary keycap legends
  COLORREF line;   // separators
  bool dark;
};

struct KeyboardColors {
  COLORREF bg, border;
  COLORREF keyBg, keyHoverBg, keyPressBg, keyBorder;
  COLORREF funcKeyBg, funcKeyHoverBg, funcKeyPressBg;
  COLORREF activeKeyBg, activeKeyText;
  COLORREF keyText, keySubText, toneText;
  COLORREF previewBg, previewBorder, previewText;
  bool dark, highContrast;
};

// a * (1 - t) + b * t
COLORREF MixColor(COLORREF a, COLORREF b, float t);
DWORD ReadUserDword(const wchar_t* key, const wchar_t* name, DWORD fallback);
DWORD WindowsBuildNumber();
bool IsHighContrastOn();
COLORREF GetSystemAccentColor();
bool GetThemePreset(int palette, ThemePresetColors* out);

// themeMode: 0 = follow Windows, 1 = Light, 2 = Dark.
// palette: 0 = Windows, 1 = paper, 2 = deep sea, 3 = vivid.
// customAccent: CLR_INVALID = use Windows / palette accent.
ThemePalette ResolveThemePalette(int themeMode, int palette, COLORREF customAccent, int accentShade);
KeyboardColors DeriveKeyboardColors(const ThemePalette& p);

// Dynamic Win32 / DWM helpers (safe on Windows 10/11; no extra import-library dependencies).
HRESULT DwmSetAttrDynamic(HWND hwnd, DWORD attr, const void* value, DWORD size);
HRESULT DwmExtendDynamic(HWND hwnd, int left, int right, int top, int bottom);
bool EnableRoundedCorners(HWND hwnd);
void ApplyDwmBorder(HWND hwnd, bool dwmCorners, COLORREF border);
void ApplyAcrylicBackdrop(HWND hwnd, bool wantAcrylic, bool dwmCorners, const ThemePalette& p, bool* outBackdropOn);
unsigned MonitorDpiAt(HWND hwnd, POINT pt);
