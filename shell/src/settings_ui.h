#pragma once
#include <windows.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "ui_theme.h"
#include "update_core.h"

struct ID2D1RenderTarget;
struct IDWriteFactory;
struct IDWriteTextFormat;
class CandidateWindow;

// The settings program's interface, drawn with Direct2D in the style of Windows 11 Settings:
// a navigation pane on the left and pages of grouped cards (toggle switches, drop-downs, sliders,
// buttons) on the right, with a live preview of the candidate window and the user's word list.
// Colours follow Windows or one of the candidate window's palettes and accents. Every change is
// saved at once. Text follows the Windows "Text size" accessibility setting. The window
// (settings_app.cpp) forwards input here and performs the actions it returns.
class SettingsUI : public ThemedUI {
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
    Uninstall,
    AddWord,        // read the two edit boxes (FormRects)
    RemoveWord,     // ActionData() = the word
    ClearPicks,
    ClearSentences,
    EditQuickText,
    ExportData,
    ImportData,
    ImportWords,
    GoWords,       // quick start: show the words page
    StartTour,     // quick start: open the interactive onboarding tour window
    OpenXRay,      // quick start: open the native AI Decision X-Ray Lab window (/xray)
    PickColor,     // open the colour dialog: PickColorCurrent, then SetPickedColor
    ToggleTouchKeyboard,
    ResetKeyboardPos,
    CheckUpdate,    // software update page: zhuin_update.exe does the work
    InstallUpdate,
    UpdateNotes,    // open the release's web page
  };

  SettingsUI();
  ~SettingsUI();
  bool Init();  // DirectWrite; false if unavailable

  void SetSize(float wDip, float hDip);
  void SetAboutInfo(std::wstring version, std::wstring model, std::wstring userDir);
  // Software update page: the user's choice (saved apart from the other settings) and what
  // zhuin_update.exe is doing or found.
  struct UpdateView {
    Version4 installed;
    UpdateState user, silent;
    bool busy = false;     // zhuin_update.exe is running for this user
    bool restart = false;  // installed silently, some programs still use the version before
  };
  UpdatePrefs& Update() { return upd_; }
  void SetUpdate(const UpdatePrefs& prefs, const UpdateView& view);
  bool UpdateAvailable(Version4* v) const;  // newer than what is installed
  void SetWords(std::vector<UserWord> words);
  void SetLearningStats(size_t picks, size_t sentences);
  void SetWordsAndStats(std::vector<UserWord> words, size_t picks, size_t sentences);
  void RefreshSettingsLayout();
  bool RefreshTextScale();               // re-read Windows' text size; true if it changed
  void SetTextScale(float t);            // for previews
  float BodySize() const { return 15 * ts_; }  // DIPs, for the edit boxes

  void Draw(ID2D1RenderTarget* rt);

  // Input, in DIPs. Each returns true when the view must be redrawn.
  bool MouseMove(float x, float y);
  // Mouse button down: true when it starts dragging a slider (capture the mouse until Click).
  bool MouseDown(float x, float y);
  bool Dragging() const { return dragItem_ >= 0; }
  // An animation is running (page change, navigation highlight, a switch): redraw again soon.
  bool Animating() const;
  // The custom accent colour the swatch row asked to change (Action::PickColor), and the result.
  COLORREF PickColorCurrent() const;
  void SetPickedColor(COLORREF c);
  bool MouseLeave();
  bool Wheel(int delta);
  Action Click(float x, float y);
  Action Key(WPARAM vk, bool shift);  // Tab, arrows, Space/Enter, Page Up/Down

  // The drop-down that Click/Key asked to open.
  std::vector<std::wstring> ChoiceOptions() const;
  int ChoiceSelected() const;
  Rect ChoiceRect() const;  // in DIPs, window coordinates
  void SetChoice(int index);  // the user picked an option (then save)
  const std::wstring& ActionData() const { return actionData_; }
  // The "add a word" edit boxes on the current page (window coordinates); false if none.
  bool FormRects(Rect* word, Rect* reading) const;
  // The help search box on the current page (window coordinates); false if none.
  bool SearchRect(Rect* box) const;
  void SetSearch(const std::wstring& query);  // filter the help topics
  int HelpPage() const;
  int PageNamed(const wchar_t* name) const;

  int Page() const { return page_; }
  void SetPage(int page);
  int PageCount() const;

 private:
  enum class Kind { Header, Toggle, Choice, Slider, Swatches, Button, Info, Preview, Form, Search, Help };
  struct Item {
    Kind kind;
    std::wstring title, desc;
    bool ZhuinSettings::*flag = nullptr;               // Toggle
    std::vector<std::wstring> options;                 // Choice
    std::function<int(const ZhuinSettings&)> get;      // Choice: the option; Slider: the value
    std::function<void(ZhuinSettings&, int)> set;      // Choice, Slider
    int min = 0, max = 100, step = 1;                  // Slider
    std::wstring unit;                                 // Slider: after the value, e.g. "%"
    std::vector<int> swatches;                         // Swatches: kAccentChoices index or kSwatch*
    std::function<COLORREF(const ZhuinSettings&)> customGet;   // Swatches: the custom colour
    std::function<void(ZhuinSettings&, COLORREF)> customSet;
    Action action = Action::None;                      // Button, Form
    std::wstring button;                               // Button / Form label
    std::wstring data;                                 // e.g. the word a "delete" button removes
    std::wstring tag;                                  // Help: its category, shown in search results
    bool danger = false;
    // geometry (DIPs, content coordinates: before scrolling)
    Rect card, control, edit1, edit2;
    float textRight = 0, descH = 0;  // the title and (wrapped) description end here; its height
  };
  struct PageDef {
    const wchar_t* icon;  // Segoe Fluent Icons / Segoe MDL2 Assets code point
    std::wstring name;
    std::vector<Item> items;
    std::wstring subtitle;  // a line under the page title
  };
  bool CreateFormats();
  void ReleaseFormats();
  void BuildPages();
  void RebuildHelpPage();
  std::vector<Item> HelpItems() const;
  std::vector<Item> UpdateItems();
  void Layout();
  float Measure(const std::wstring& s, IDWriteTextFormat* fmt) const { return ThemedUI::Measure(dwrite_, s, fmt); }
  float MeasureWrapped(const std::wstring& s, IDWriteTextFormat* fmt, float width) const {
    return ThemedUI::MeasureWrapped(dwrite_, s, fmt, width);
  }
  bool ItemFocusable(const Item& it) const;
  std::vector<int> Focusables() const;  // -1-n: navigation entries, >= 0: items of the page
  Action Activate(int item);
  float ContentHeight() const;
  void ClampScroll();
  void ScrollIntoView(int item);
  static bool Grouped(const Item& it);  // drawn in a group with the cards next to it
  bool SliderAt(int item, float x);    // set a slider's value from the mouse position; true if it changed
  bool StepSlider(int item, int dir);  // keyboard: one step
  Action PickSwatch(int item, int swatch);
  // animations (times in ms, 0 = not running)
  float NavHighlightTop() const;       // where the current page's highlight is drawn now

  UpdatePrefs upd_;
  UpdateView updView_;
  std::vector<PageDef> pages_;
  int page_ = 0;
  float w_ = 960, h_ = 680, scroll_ = 0;
  float ts_ = 1.0f;  // Windows text size (1.0 = 100%)
  // geometry that follows the text size
  float navW_ = 250, navItemH_ = 40, navTop_ = 72, itemsTop_ = 84, subtitleH_ = 0;
  int hoverNav_ = -1, hoverItem_ = -1;
  int focus_ = 0;           // index into Focusables()
  bool keyboardFocus_ = false;
  int choiceItem_ = -1;     // item whose drop-down is open
  int dragItem_ = -1;       // slider being dragged
  int hoverSwatch_ = -1;    // swatch under the mouse (in hoverItem_)
  int pickItem_ = -1;       // swatch row whose custom colour is being picked
  double pageStart_ = 0, navStart_ = 0, toggleStart_ = 0;
  float navFrom_ = 0;       // highlight top when the page changed
  int toggleItem_ = -1;     // switch that is moving
  float previewW_ = 0, previewH_ = 0;
  std::wstring actionData_;
  std::wstring version_, model_, userDir_;
  std::vector<UserWord> words_;
  size_t learnedPicks_ = 0, learnedSentences_ = 0;
  std::wstring search_;

  IDWriteFactory* dwrite_ = nullptr;
  std::wstring iconFont_;
  IDWriteTextFormat* titleFmt_ = nullptr;   // page title
  IDWriteTextFormat* appFmt_ = nullptr;     // app name
  IDWriteTextFormat* bodyFmt_ = nullptr;    // card titles, navigation, controls
  IDWriteTextFormat* smallFmt_ = nullptr;   // subtitles, small labels
  IDWriteTextFormat* descFmt_ = nullptr;    // descriptions, wrapped
  IDWriteTextFormat* headerFmt_ = nullptr;  // section headers
  IDWriteTextFormat* iconFmt_ = nullptr;    // navigation icons
  IDWriteTextFormat* iconSmallFmt_ = nullptr;
  IDWriteTextFormat* wrapFmt_ = nullptr;    // help text, wrapped
  std::unique_ptr<CandidateWindow> sample_;  // draws the candidate window preview
};
