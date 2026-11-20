#pragma once
#include <windows.h>
#include <string>
#include <utility>
#include <vector>
#include "settings.h"
#include "zhuin.h"

// Loads zhuin_ffi.dll (next to this DLL) lazily and wraps the C ABI.
// Every call is safe when the engine is unavailable (it then does nothing and
// reports "not handled", so the keyboard keeps working as a plain keyboard).
class EngineHost {
 public:
  EngineHost() = default;
  ~EngineHost();
  EngineHost(const EngineHost&) = delete;
  EngineHost& operator=(const EngineHost&) = delete;

  bool Ensure();   // loads library + model + session on first use (waits for a preload)
  void Preload();  // starts loading the model in the background, so the first key is quick

  void ApplySettings(const ZhuinSettings& s);
  void SetFullWidth(bool on);  // remembered and applied when the engine loads
  void ReloadUserWords();
  void ReloadQuickText();
  void ReloadLearning();      // the learning files were replaced (import)
  void SetPrivate(bool on);   // private field (IS_PRIVATE): learn nothing while it has the focus

  bool WouldHandle(unsigned key, bool shift);
  bool Key(unsigned key, bool shift);
  bool WouldHandleCtrl(unsigned key, bool shift);  // Ctrl(+Shift)+key: Chinese punctuation
  bool CtrlKey(unsigned key, bool shift);
  bool SelectRow(unsigned row);  // mouse click on a candidate / symbol row
  bool TurnPage(int delta);      // mouse wheel / page arrows
  bool CandidateMenu(unsigned row);  // right click on a candidate
  std::wstring Clipboard();      // text the user just chose to copy, or empty
  bool ToggleGrid();             // expand the candidate list into a grid or back
  void ResetLearning(bool picks, bool sentences);
  void Flush();
  void Reset();
  void SetContext(const std::wstring& before);  // text before the cursor
  bool Reconvert(const std::wstring& text);     // committed text back into the composition

  std::wstring TakeCommit();
  bool Composing();
  std::wstring Preedit();
  unsigned Cursor();  // UTF-16 units

  bool Choosing();
  struct Page {
    std::vector<std::pair<std::wstring, std::wstring>> rows;  // (label, text)
    unsigned selected = 0, page = 0, pages = 0;
    std::wstring title;  // symbol category, empty for ordinary candidates
    std::wstring reading;  // Bopomofo of the word whose candidates are listed
    std::vector<unsigned> infos;  // kind | flags of each row (see zhuin.h)
    unsigned gridCols = 0;        // > 0: expanded grid
  };
  Page GetPage();

 private:
  void LoadEngine();
  void JoinLoader();
  HANDLE loader_ = nullptr;  // preload thread
  bool tried_ = false;
  bool fullWidth_ = true;
  bool private_ = false;
  bool learn_ = true;
  HMODULE lib_ = nullptr;
  ZhuinEngine* engine_ = nullptr;
  ZhuinSession* session_ = nullptr;

#define ZHUIN_FN(name) decltype(&name) name##_ = nullptr;
  ZHUIN_FN(zhuin_abi_version)
  ZHUIN_FN(zhuin_open)
  ZHUIN_FN(zhuin_close)
  ZHUIN_FN(zhuin_reload_user_words)
  ZHUIN_FN(zhuin_session_new)
  ZHUIN_FN(zhuin_session_free)
  ZHUIN_FN(zhuin_session_set_options)
  ZHUIN_FN(zhuin_session_set_full_width)
  ZHUIN_FN(zhuin_set_learning)
  ZHUIN_FN(zhuin_session_set_emoji)
  ZHUIN_FN(zhuin_session_set_mixed_english)
  ZHUIN_FN(zhuin_session_would_handle)
  ZHUIN_FN(zhuin_session_key)
  ZHUIN_FN(zhuin_session_ctrl_key)
  ZHUIN_FN(zhuin_session_would_handle_ctrl)
  ZHUIN_FN(zhuin_session_title)
  ZHUIN_FN(zhuin_session_flush)
  ZHUIN_FN(zhuin_session_reset)
  ZHUIN_FN(zhuin_session_commit)
  ZHUIN_FN(zhuin_session_composing)
  ZHUIN_FN(zhuin_session_preedit)
  ZHUIN_FN(zhuin_session_cursor)
  ZHUIN_FN(zhuin_session_choosing)
  ZHUIN_FN(zhuin_session_candidate_count)
  ZHUIN_FN(zhuin_session_candidate_text)
  ZHUIN_FN(zhuin_session_candidate_label)
  ZHUIN_FN(zhuin_session_candidate_selected)
  ZHUIN_FN(zhuin_session_select_row)
  ZHUIN_FN(zhuin_session_page)
  ZHUIN_FN(zhuin_session_page_count)
  ZHUIN_FN(zhuin_session_turn_page)
  ZHUIN_FN(zhuin_session_candidate_menu)
  ZHUIN_FN(zhuin_session_clipboard)
  ZHUIN_FN(zhuin_session_candidate_info)
  ZHUIN_FN(zhuin_session_reading)
  ZHUIN_FN(zhuin_session_grid_cols)
  ZHUIN_FN(zhuin_session_toggle_grid)
  ZHUIN_FN(zhuin_session_set_numbers)
  ZHUIN_FN(zhuin_session_set_assoc)
  ZHUIN_FN(zhuin_set_light_tone_lenient)
  ZHUIN_FN(zhuin_reset_learning)
  ZHUIN_FN(zhuin_reload_learning)
  ZHUIN_FN(zhuin_session_set_option)
  ZHUIN_FN(zhuin_session_reload_quick_text)
  ZHUIN_FN(zhuin_session_set_context)
  ZHUIN_FN(zhuin_session_reconvert)
#undef ZHUIN_FN
};
