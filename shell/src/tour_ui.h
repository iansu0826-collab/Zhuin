#pragma once
#include <windows.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "settings.h"

struct ID2D1RenderTarget;
struct IDWriteFactory;
struct IDWriteTextFormat;
class CandidateWindow;

// Interactive post-install onboarding wizard drawn with Direct2D in Windows 11 Fluent style:
// a step-progress rail on the left, a hero banner + live RichEdit TSF playground + quick settings
// cards on the right, a live candidate-window preview on step 6, and a settings guide on step 7.
// Every preference change is saved immediately so users can test the effect right in the box above.
class TourUI {
 public:
  enum class Action {
    None,
    Changed,        // a setting changed: save settings.ini and refresh theme/backdrop/edit colours
    Choose,         // open a drop-down menu (ChoiceOptions / ChoiceSelected / ChoiceRect -> SetChoice)
    PickColor,      // open Windows colour picker (PickColorCurrent -> SetPickedColor)
    MakeDefault,    // set Zhuin as the default input method
    SwitchToZhuin,  // activate Zhuin TSF profile for the current thread/user
    ResetPractice,  // fill/clear the practice box with the step's sample and focus it
    ClearPractice,  // clear the practice box and focus it
    FocusPractice,  // user clicked the practice frame: focus the RichEdit control
    Skip,           // user clicked Skip: close tour without opening full settings
    Finish,         // user finished the tour: close tour
    OpenSettings,   // close tour and open the full settings window
  };

  // Key combinations a practice step can ask for (reported by the settings program's keyboard hook).
  enum class Combo { None, ShiftTap, WinSpace, CtrlAltR, Down, CtrlComma };

  struct Rect {
    float left = 0, top = 0, right = 0, bottom = 0;
    bool Contains(float x, float y) const { return x >= left && x < right && y >= top && y < bottom; }
  };

  TourUI();
  ~TourUI();

  bool Init();  // DirectWrite; false if unavailable
  ZhuinSettings& Settings() { return s_; }
  void ReloadSettings();
  void InvalidateTheme() { sysThemeValid_ = false; }
  void SetVersion(std::wstring version);
  void SetSize(float wDip, float hDip);
  void SetMica(bool on) { mica_ = on; }
  void SetAnimate(bool on) { animate_ = on; }
  bool Dark() const;
  bool UsesPreset() const;
  bool RefreshTextScale();
  float BodySize() const { return 15.0f * ts_; }
  void EditColors(COLORREF* bg, COLORREF* text) const;

  // Step state & interactive feedback from settings_app.cpp.
  int Step() const { return step_; }
  int StepCount() const { return static_cast<int>(steps_.size()); }
  void SetStep(int step);
  bool SetImeActive(bool active);
  void SetDefaultDone(bool done);
  void SetPracticeFocused(bool focused);
  // Called whenever the RichEdit practice box text changes.
  void OnPracticeTextChanged(const std::wstring& text);
  // A key combination was pressed while the tour was in front; true if it fulfilled a step goal.
  bool OnCombo(Combo c);
  // A practice step is gated: Next only works once its text and key goals are both met.
  bool CanAdvance() const;
  // Initial/reset text to put in the RichEdit when entering or resetting the current step.
  std::wstring PracticeResetText() const;
  std::wstring PracticePlaceholder() const;
  bool HasPractice() const;
  // Window-coordinate rect (DIPs) where the RichEdit child window should be placed; false if hidden.
  bool PracticeRect(Rect* out) const;

  void Draw(ID2D1RenderTarget* rt);

  bool MouseMove(float x, float y);
  bool MouseDown(float x, float y);
  bool Dragging() const { return dragItem_ >= 0; }
  bool Animating() const;
  bool MouseLeave();
  bool Wheel(int delta);
  Action Click(float x, float y);
  Action Key(WPARAM vk, bool shift);

  std::vector<std::wstring> ChoiceOptions() const;
  int ChoiceSelected() const;
  Rect ChoiceRect() const;
  void SetChoice(int index);
  COLORREF PickColorCurrent() const;
  void SetPickedColor(COLORREF c);

 private:
  enum class ItemKind { Header, Toggle, Choice, Slider, Swatches, Button, GuideCard };
  static constexpr int kSwatchWindows = -1, kSwatchCustom = -3;

  struct ShortcutTip {
    std::vector<std::wstring> keys;  // e.g. {L"Ctrl", L"Alt", L"R"} or {L"←", L"→", L"↓"}
    std::wstring joiner = L"+";      // separator drawn between keys ("+" or " ")
    std::wstring label;              // short caption after the keycaps
  };

  struct Item {
    ItemKind kind;
    std::wstring title, desc;
    const wchar_t* icon = nullptr;  // GuideCard icon
    std::vector<std::wstring> keycaps;  // GuideCard optional keycap hint
    bool ZhuinSettings::*flag = nullptr;
    std::vector<std::wstring> options;
    std::function<int(const ZhuinSettings&)> get;
    std::function<void(ZhuinSettings&, int)> set;
    int min = 0, max = 100, step = 1;
    std::wstring unit;
    std::vector<int> swatches;
    std::function<COLORREF(const ZhuinSettings&)> customGet;
    std::function<void(ZhuinSettings&, COLORREF)> customSet;
    Action action = Action::None;
    std::wstring button;
    bool primary = false;
    Rect card, control;
  };

  struct StepDef {
    const wchar_t* icon;
    std::wstring railTitle;      // compact label in left step rail
    std::wstring heroTitle;      // headline in hero banner
    std::wstring heroDesc;       // 1-2 line description
    bool hasPractice = false;
    bool hasPreview = false;     // live CandidateWindow preview stage (step 6)
    std::wstring practicePrompt;
    std::wstring practicePlaceholder;
    std::wstring practiceSample;       // text filled by "填入測試句" button (if non-empty)
    std::wstring practiceSampleLabel;  // label for the sample fill button
    std::wstring practiceHint;         // subtle helper tip under practice box
    std::vector<ShortcutTip> shortcuts;
    // Goals that unlock "Next" on a practice step: type one of goalTexts and press goalCombo(s).
    std::vector<std::wstring> goalTexts;
    bool goalIgnoreCase = false;
    std::wstring goalTextLabel;
    std::vector<Combo> goalCombos;
    std::wstring goalKeyLabel;
    std::vector<Item> items;
  };

  struct Palette;

  bool CreateFormats();
  void ReleaseFormats();
  void BuildSteps();
  void EnsureSystemTheme() const;
  void Layout();
  Palette Colors() const;
  float Measure(const std::wstring& s, IDWriteTextFormat* fmt) const;
  float MeasureWrapped(const std::wstring& s, IDWriteTextFormat* fmt, float width) const;
  float ItemTextRight(const Item& it) const;
  float ContentHeight() const;
  void ClampScroll();
  bool AnimationsOn() const;
  float RailHighlightTop() const;
  int EffectivePalette() const;
  COLORREF EffectiveAccent() const;
  int EffectiveShade() const;
  COLORREF SwatchColor(const Item& it, int code) const;
  std::wstring SwatchName(int code) const;
  int SwatchAt(const Item& it, float x, float y) const;
  Action PickSwatch(int index, int swatch);
  bool SliderAt(int index, float x);
  Action ActivateItem(int index);
  void MarkCompleted(int step);
  void CheckGoals();
  int CompletedCount() const;
  int MaxReachableStep() const;
  float GoalChipWidth(const std::wstring& label) const;

  ZhuinSettings s_;
  std::vector<StepDef> steps_;
  std::vector<bool> completed_;
  std::vector<bool> textGoal_, keyGoal_;
  bool textViaFill_ = false;  // practice box holds the sample filled by the button, not typed text
  int step_ = 0;
  float w_ = 1020, h_ = 700, scroll_ = 0;
  float ts_ = 1.0f;
  bool animate_ = true;
  bool mica_ = false;
  mutable bool sysThemeValid_ = false;
  mutable bool sysDark_ = false;
  mutable bool sysHighContrast_ = false;
  mutable COLORREF sysAccent_ = RGB(0, 103, 192);
  float previewW_ = 0, previewH_ = 0;
  bool imeActive_ = false;
  bool defaultDone_ = false;
  bool practiceFocused_ = false;
  std::wstring practiceText_;
  std::wstring version_;

  // Layout geometry (DIPs)
  float railW_ = 252, railTop_ = 104, railItemH_ = 56, footerH_ = 66;
  float goalsTop_ = 0;
  Rect heroRect_, practiceCard_, practiceBox_, practiceBtn1_, practiceBtn2_, switchImeBtn_, previewCard_;
  Rect skipRailBtn_, prevBtn_, skipFooterBtn_, nextBtn_;
  float contentEnd_ = 0;

  // Hover & interaction state
  int hoverRail_ = -1;
  int hoverItem_ = -1;
  int hoverSwatch_ = -1;
  int hoverControl_ = 0;  // 0 none, 1 prev, 2 skipFooter, 3 next, 4 skipRail, 5 practiceBtn1, 6 practiceBtn2, 7 switchIme
  int choiceItem_ = -1;
  int dragItem_ = -1;
  int pickItem_ = -1;

  // Animation timers (ms)
  double stepStart_ = 0, railStart_ = 0, toggleStart_ = 0, badgeStart_ = 0;
  float railFrom_ = 0;
  int toggleItem_ = -1;
  int badgeStep_ = -1;

  IDWriteFactory* dwrite_ = nullptr;
  std::wstring iconFont_;
  IDWriteTextFormat* heroTitleFmt_ = nullptr;
  IDWriteTextFormat* brandFmt_ = nullptr;
  IDWriteTextFormat* bodyFmt_ = nullptr;
  IDWriteTextFormat* bodyBoldFmt_ = nullptr;
  IDWriteTextFormat* smallFmt_ = nullptr;
  IDWriteTextFormat* smallBoldFmt_ = nullptr;
  IDWriteTextFormat* headerFmt_ = nullptr;
  IDWriteTextFormat* keyFmt_ = nullptr;
  IDWriteTextFormat* iconFmt_ = nullptr;
  IDWriteTextFormat* iconBigFmt_ = nullptr;
  IDWriteTextFormat* iconSmallFmt_ = nullptr;
  IDWriteTextFormat* wrapFmt_ = nullptr;
  IDWriteTextFormat* wrapSmallFmt_ = nullptr;
  std::unique_ptr<CandidateWindow> sample_;
};
