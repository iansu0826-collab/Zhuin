#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include "keyboard_layout.h"
#include "settings.h"
#include "theme.h"

struct ID2D1Factory;
struct ID2D1HwndRenderTarget;
struct ID2D1SolidColorBrush;
struct IDWriteFactory;
struct IDWriteTextFormat;

// Non-activating Direct2D touchscreen floating keyboard + edge launcher button (FAB) +
// touch key-preview bubble + long-press alternate symbol picker.
class KeyboardWindow {
 public:
  KeyboardWindow() = default;
  ~KeyboardWindow();
  KeyboardWindow(const KeyboardWindow&) = delete;
  KeyboardWindow& operator=(const KeyboardWindow&) = delete;

  bool Init(HINSTANCE inst, bool startVisible, bool startFabOnly);
  void ShowKeyboard();
  void HideKeyboard();
  void ToggleKeyboard();
  void ShowFab(bool show);
  void ReloadSettings(bool force = false);
  void HandleSyncState(WPARAM flags, LPARAM pid);
  void HandleCommand(WPARAM cmd);

 private:
  struct RectF {
    float left = 0, top = 0, right = 0, bottom = 0;
    bool Contains(float x, float y) const { return x >= left && x < right && y >= top && y < bottom; }
    bool Empty() const { return right <= left || bottom <= top; }
  };

  enum class ToolbarBtn { None = -1, Mode, Width, Expand, Settings, MinimizeFab, Close };

  struct ToolbarItem {
    ToolbarBtn id;
    std::wstring label;
    RectF rect;
    bool active = false;
  };

  struct KeyBox {
    KeyDef def;
    RectF rect;
  };

  enum class DragMode { None, Move, Resize, Key, FabMove };
  enum ResizeEdge {
    kEdgeNone = 0,
    kEdgeLeft = 1,
    kEdgeRight = 2,
    kEdgeTop = 4,
    kEdgeBottom = 8,
  };

  static constexpr UINT_PTR kTimerRepeat = 1;
  static constexpr UINT_PTR kTimerLongPress = 2;
  static constexpr UINT_PTR kTimerAutoHide = 3;
  static constexpr UINT_PTR kTimerSettings = 4;

  bool EnsureFactories();
  bool EnsureFormats(float scale);
  void ReleaseFormats();
  void ReleaseTargets();

  bool CreateWindows();
  void DisableTouchFeedback(HWND w);
  void RebuildLayout();
  void ComputeDimensionsDip(float* outW, float* outH) const;
  void PositionKeyboardInitial(int wPx, int hPx);
  void PositionFabInitial();
  void ClampToMonitorWorkArea(int* x, int* y, int w, int h, POINT refPt) const;

  const ThemePalette& CurrentTheme() const;
  KeyboardColors CurrentColors() const;
  void ApplyWindowTheme(HWND w, bool wantAcrylic, bool dwmCorners, bool* outBackdrop, bool* outValid,
                        bool* outLastWant, bool* outLastDark, COLORREF* outLastBg);
  void UpdateAllBackdrops();

  void PaintKeyboard();
  void PaintPreview();
  void PaintAlternates();
  void PaintFab();

  // Hit-testing in DIPs
  int HitResizeEdge(float xDip, float yDip) const;
  ToolbarBtn HitToolbar(float xDip, float yDip) const;
  int HitKey(float xDip, float yDip, bool forgiving) const;
  int HitAlternate(float xDip, float yDip) const;

  // Unified pointer/mouse handling
  void OnPress(POINT screenPt, bool isTouch, UINT32 pointerId);
  void OnMove(POINT screenPt, bool isTouch, UINT32 pointerId);
  void OnRelease(POINT screenPt, bool isTouch, UINT32 pointerId);
  void OnCancelPointer();
  void HandleFabPress(POINT screenPt, bool isTouch, UINT32 pointerId);
  void HandleFabMove(POINT screenPt, bool isTouch, UINT32 pointerId);
  void HandleFabRelease(POINT screenPt, bool isTouch, UINT32 pointerId);
  void HandleAltMove(POINT screenPt);
  void HandleAltRelease(POINT screenPt);

  void ShowPreviewForKey(int idx);
  void HidePreview();
  void ShowAlternatesForKey(int idx);
  void HideAlternates();

  void ExecuteKey(const KeyDef& k);
  void ExecuteToolbar(ToolbarBtn btn);
  void SendVirtualKey(WORD vk, bool forceShift, bool forceCtrl);
  void SendUnicodeString(const std::wstring& s);
  void OpenSettingsApp();
  void SaveGeometryAndSettings();

  static LRESULT CALLBACK HostProc(HWND, UINT, WPARAM, LPARAM);
  static LRESULT CALLBACK KeyboardProc(HWND, UINT, WPARAM, LPARAM);
  static LRESULT CALLBACK PreviewProc(HWND, UINT, WPARAM, LPARAM);
  static LRESULT CALLBACK AlternatesProc(HWND, UINT, WPARAM, LPARAM);
  static LRESULT CALLBACK FabProc(HWND, UINT, WPARAM, LPARAM);

  HINSTANCE inst_ = nullptr;
  HWND hostHwnd_ = nullptr;
  HWND hwnd_ = nullptr;
  HWND previewHwnd_ = nullptr;
  HWND altHwnd_ = nullptr;
  HWND fabHwnd_ = nullptr;

  bool dwmCorners_ = false;
  bool dwmCornersPreview_ = false;
  bool dwmCornersAlt_ = false;
  bool dwmCornersFab_ = false;

  bool backdropMain_ = false, backdropMainValid_ = false, lastMainWant_ = false, lastMainDark_ = false;
  COLORREF lastMainBg_ = 0;
  bool backdropPreview_ = false, backdropPreviewValid_ = false, lastPreviewWant_ = false, lastPreviewDark_ = false;
  COLORREF lastPreviewBg_ = 0;
  bool backdropAlt_ = false, backdropAltValid_ = false, lastAltWant_ = false, lastAltDark_ = false;
  COLORREF lastAltBg_ = 0;
  bool backdropFab_ = false, backdropFabValid_ = false, lastFabWant_ = false, lastFabDark_ = false;
  COLORREF lastFabBg_ = 0;

  ZhuinSettings settings_;
  unsigned long long settingsStamp_ = 0;
  mutable bool themeValid_ = false;
  mutable ThemePalette theme_ = {};

  // Live IME state (updated via IPC or settings fallback)
  bool imeChinese_ = true;
  bool imeFullWidth_ = false;
  bool imeSimplified_ = false;
  bool imeHasFocus_ = false;
  bool imeSecure_ = false;
  DWORD lastFocusPid_ = 0;

  // Keyboard interactive state
  bool shiftOnce_ = false;
  bool shiftLocked_ = false;
  bool symbolsLayer_ = false;
  ULONGLONG lastShiftTapMs_ = 0;

  float widthDip_ = 680.0f;
  float heightDip_ = 286.0f;
  unsigned dpi_ = 96;
  unsigned fabDpi_ = 96;
  float fmtScale_ = 0.0f;

  std::vector<ToolbarItem> toolbar_;
  std::vector<KeyBox> keys_;
  RectF toolbarRect_;
  RectF resizeGripRect_;

  // Pointer / drag state
  DragMode dragMode_ = DragMode::None;
  bool pointerActive_ = false;
  bool pointerIsTouch_ = false;
  UINT32 activePointerId_ = 0;
  POINT dragStartScreen_ = {};
  RECT dragStartRect_ = {};
  int resizeEdge_ = kEdgeNone;
  int resizeStartScale_ = 100;

  int pressedKey_ = -1;
  int hoverKey_ = -1;
  ToolbarBtn pressedToolbar_ = ToolbarBtn::None;
  ToolbarBtn hoverToolbar_ = ToolbarBtn::None;
  bool mouseTracked_ = false;
  bool fabMoved_ = false;

  // Preview & alternates popup state
  std::wstring previewText_;
  float previewW_ = 54, previewH_ = 62;
  std::vector<std::wstring> altItems_;
  std::vector<RectF> altCells_;
  int hoverAlt_ = -1;
  float altW_ = 100, altH_ = 48;
  bool altOpenedForPress_ = false;

  // Direct2D / DirectWrite
  ID2D1Factory* d2d_ = nullptr;
  IDWriteFactory* dwrite_ = nullptr;
  IDWriteTextFormat* primaryFmt_ = nullptr;
  IDWriteTextFormat* secondaryFmt_ = nullptr;
  IDWriteTextFormat* funcFmt_ = nullptr;
  IDWriteTextFormat* toolbarFmt_ = nullptr;
  IDWriteTextFormat* previewFmt_ = nullptr;
  IDWriteTextFormat* fabFmt_ = nullptr;

  ID2D1HwndRenderTarget* rt_ = nullptr;
  ID2D1SolidColorBrush* brush_ = nullptr;
  bool rtAlpha_ = false;
  UINT32 rtW_ = 0, rtH_ = 0;
  unsigned rtDpi_ = 0;

  ID2D1HwndRenderTarget* previewRt_ = nullptr;
  ID2D1SolidColorBrush* previewBrush_ = nullptr;
  bool previewRtAlpha_ = false;

  ID2D1HwndRenderTarget* altRt_ = nullptr;
  ID2D1SolidColorBrush* altBrush_ = nullptr;
  bool altRtAlpha_ = false;

  ID2D1HwndRenderTarget* fabRt_ = nullptr;
  ID2D1SolidColorBrush* fabBrush_ = nullptr;
  bool fabRtAlpha_ = false;
};
