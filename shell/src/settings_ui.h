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

// The settings program's interface, drawn with Direct2D in the style of Windows 11 Settings:
// a navigation pane on the left and pages of cards (toggle switches, drop-downs, buttons) on
// the right, with a live preview of the candidate window. Every change is saved at once.
// The window (settings_app.cpp) forwards input here and performs the actions it returns.
class SettingsUI {
 public:
  enum class Action {
    None,
    Changed,       // a setting changed: save it
    Choose,        // open a drop-down: see ChoiceOptions / ChoiceSelected / ChoiceRect, then SetChoice
    AddKeyboard,
    MakeDefault,
    ResetDefaults,
    EditWords,
    OpenFolder,
    OpenReleases,
    Uninstall,
  };
  struct Rect {
    float left = 0, top = 0, right = 0, bottom = 0;
    bool Contains(float x, float y) const { return x >= left && x < right && y >= top && y < bottom; }
  };

  SettingsUI();
  ~SettingsUI();
  bool Init();  // DirectWrite; false if unavailable

  ZhuinSettings& Settings() { return s_; }
  void SetSize(float wDip, float hDip);
  void SetAboutInfo(std::wstring version, std::wstring model, std::wstring userDir);
  bool Dark() const;  // the theme in use (for the title bar)

  void Draw(ID2D1RenderTarget* rt);

  // Input, in DIPs. Each returns true when the view must be redrawn.
  bool MouseMove(float x, float y);
  bool MouseLeave();
  bool Wheel(int delta);
  Action Click(float x, float y);
  Action Key(WPARAM vk, bool shift);  // Tab, arrows, Space/Enter, Page Up/Down

  // The drop-down that Click/Key asked to open.
  std::vector<std::wstring> ChoiceOptions() const;
  int ChoiceSelected() const;
  Rect ChoiceRect() const;  // in DIPs, window coordinates
  void SetChoice(int index);  // the user picked an option (then save)

  int Page() const { return page_; }
  void SetPage(int page);
  int PageCount() const;

 private:
  enum class Kind { Header, Toggle, Choice, Button, Info, Preview };
  struct Item {
    Kind kind;
    std::wstring title, desc;
    bool ZhuinSettings::*flag = nullptr;               // Toggle
    std::vector<std::wstring> options;                 // Choice
    std::function<int(const ZhuinSettings&)> get;      // Choice
    std::function<void(ZhuinSettings&, int)> set;      // Choice
    Action action = Action::None;                      // Button
    std::wstring button;                               // Button label
    bool danger = false;
    // geometry (DIPs, content coordinates: before scrolling)
    Rect card, control;
  };
  struct PageDef {
    const wchar_t* icon;  // Segoe Fluent Icons / Segoe MDL2 Assets code point
    std::wstring name;
    std::vector<Item> items;
  };
  struct Palette;

  void BuildPages();
  void Layout();
  Palette Colors() const;
  float Measure(const std::wstring& s, IDWriteTextFormat* fmt) const;
  bool ItemFocusable(const Item& it) const;
  std::vector<int> Focusables() const;  // -1-n: navigation entries, >= 0: items of the page
  Action Activate(int item);
  float ContentHeight() const;
  void ClampScroll();
  void ScrollIntoView(int item);

  ZhuinSettings s_;
  std::vector<PageDef> pages_;
  int page_ = 0;
  float w_ = 940, h_ = 660, scroll_ = 0;
  int hoverNav_ = -1, hoverItem_ = -1;
  int focus_ = 0;           // index into Focusables(); -1 none (mouse use)
  bool keyboardFocus_ = false;
  int choiceItem_ = -1;     // item whose drop-down is open
  std::wstring version_, model_, userDir_;

  IDWriteFactory* dwrite_ = nullptr;
  IDWriteTextFormat* titleFmt_ = nullptr;   // page title
  IDWriteTextFormat* appFmt_ = nullptr;     // app name
  IDWriteTextFormat* bodyFmt_ = nullptr;    // card titles, navigation, controls
  IDWriteTextFormat* smallFmt_ = nullptr;   // descriptions
  IDWriteTextFormat* headerFmt_ = nullptr;  // section headers
  IDWriteTextFormat* iconFmt_ = nullptr;    // navigation icons
  IDWriteTextFormat* iconSmallFmt_ = nullptr;
  std::unique_ptr<CandidateWindow> sample_;  // draws the candidate window preview
};
