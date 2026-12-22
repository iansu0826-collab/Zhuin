#pragma once
#include <windows.h>
#include <string>
#include <utility>
#include <vector>
#include "settings.h"
#include "zhuin.h"

// Wraps the C ABI of zhuin_ffi.dll (next to this DLL). One engine (model, lexicon, learning) is
// shared by the whole process; each text service (one per thread) has its own input session.
// The engine is loaded once, in the background (Preload) or at the first key, and kept for the
// life of the process; every call into it is serialized by one process-wide lock.
// Every call is safe when the engine is unavailable (it then does nothing and
// reports "not handled", so the keyboard keeps working as a plain keyboard).
class EngineHost {
 public:
  EngineHost() = default;
  ~EngineHost();
  EngineHost(const EngineHost&) = delete;
  EngineHost& operator=(const EngineHost&) = delete;

  bool Ensure();          // session (and, the first time in the process, the engine) on first use
  static void Preload();  // starts loading the engine in the background, so the first key is quick
  // Once per logon session: reads the engine's files into the system's file cache in the
  // background, so that the first load after a restart does not wait for the disk.
  static void WarmFileCache();
  // After an upgrade: opens the new version's engine in the background, and switches the
  // process to it when nothing is being composed (call at a focus change). See engine_host.cpp.
  static void CheckUpgrade();

  void ApplySettings(const ZhuinSettings& s);
  void SetFullWidth(bool on);  // remembered and applied when the engine loads
  // False when not done (the model is still loading, or the file could not be read): try again.
  bool ReloadUserWords();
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
  void ClearHistory();
  void SetContext(const std::wstring& before);  // text before the cursor
  bool Reconvert(const std::wstring& text);     // committed text back into the composition

  // caretMove: see zhuin_session_caret_move (inside a bracket pair, or step over a closing one).
  std::wstring TakeCommit(int* caretMove = nullptr);
  std::pair<unsigned, unsigned> Selection();  // in the preedit, UTF-16; {0, 0} = none
  std::pair<unsigned, unsigned> CursorWord();  // the word at the cursor in the preedit, UTF-16; {0, 0} = none
  std::wstring Notice();                      // shown once after Enter added a user word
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
  static bool SwapEngineIfIdle();  // with the call lock held
  void Sync();  // before a call that may learn: this field's learning setting on the shared engine
  void ApplySettingsLocked(const ZhuinSettings& s);  // with the call lock held
  bool fullWidth_ = false;
  bool private_ = false;
  bool learn_ = true;
  bool tried_ = false;  // a session was attempted (the engine may have failed to load)
  ZhuinSession* session_ = nullptr;
};
