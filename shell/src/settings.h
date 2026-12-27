#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include "candidate_window.h"

// User settings, shared by the IME (reads) and the settings program (writes).
// Stored in %APPDATA%\Zhuin\settings.ini.
struct ZhuinSettings {
  std::wstring selectKeys = L"123456789";  // keys that pick candidates
  int perPage = 9;                         // candidates per page (<= number of select keys)
  bool commitOnPunct = true;               // typing punctuation also commits the buffer
  bool chinesePunct = true;                // full-width Chinese punctuation
  bool startChinese = true;                // start in Chinese mode
  bool learn = true;                       // reorder candidates by the user's choices (learning)
  bool appWords = true;                    // Start search and Store apps may read the user words (ShareWithSandboxedApps)
  bool emoji = true;                       // emoji in the candidate list
  bool mixedEnglish = true;                // letters that cannot be Bopomofo become English
  bool startFullWidth = false;             // Chinese mode starts full-width (off by default: half-width)
  bool halfWidthFullPunct = true;          // Chinese half-width mode keeps Ctrl Chinese punctuation full-width
  bool startFullWidthEnglish = false;      // English mode starts full-width (every printable key)
  int fontSize = 14;                       // candidate window font size (pt)
  bool numbers = true;                     // number keys type digits where they cannot be Bopomofo
  bool numbersFirst = false;               // standalone top-row digits + Space prefer digits over 1st-tone Chinese
  bool alnumFirst = true;                  // keys that form no character yet are letters / digits (off: Bopomofo)
  bool lightTone = true;                   // light-tone syllables may be typed with the character's own tone
  bool toneless = false;                   // toneless Zhuyin mode: omit tone keys with joint symbol-level decoding
  // Fuzzy sounds (off by default): either sound of the pair finds words with the other.
  bool fuzzyEnEng = false;                 // ㄣ / ㄥ
  bool fuzzyZhZ = false;                   // ㄓ / ㄗ
  bool fuzzyChC = false;                   // ㄔ / ㄘ
  bool fuzzyShS = false;                   // ㄕ / ㄙ
  // Adjacent-key typos: a symbol typed with the key next to it (ㄎ for ㄋ) still finds the word.
  bool typoAdjacent = true;
  bool assoc = false;                      // associated phrases after a commit (Shift + select key); off by default
  bool autoPair = true;                    // an opening bracket adds the closing one, cursor between
  bool tai = true;                         // 台 instead of 臺 (台灣, 舞台)
  bool rerank = true;                      // neural reranking of the preedit (ZLM1 mmap int8, or legacy GPT2 ONNX)
  bool selectToWord = true;                // Shift+arrows select while composing; Enter adds the selection as a user word
  bool simplified = false;                 // output Simplified Chinese characters
  bool appModes = true;                    // remember Chinese / English per program (terminals start in English)
  // Candidate window
  int layout = 0;                          // 0 vertical list, 1 horizontal row
  int theme = 0;                           // 0 follow Windows, 1 light, 2 dark
  bool showReading = true;                 // Bopomofo of the word above its candidates
  bool groups = true;                      // separators between words / characters / emoji / English
  bool markers = true;                     // marks on the user's own and learned words
  bool zoom = true;                        // enlarged glyph while the mouse is over a candidate
  int density = 0;                         // row height: 0 standard, 1 compact, 2 roomy
  int palette = 0;                         // colours: 0 Windows (light / dark per `theme`), 1 paper, 2 deep sea, 3 vivid
  int accent = 0;                          // 0 the Windows / palette accent, 1-6 kAccentChoices, 7 accentCustom
  COLORREF accentCustom = RGB(0, 103, 192);  // the colour picked with "自訂"
  int accentShade = 0;                     // -50 (darker) .. 50 (lighter), percent toward black / white
  bool acrylic = true;                     // translucent blurred background (Windows 11 22H2+)
  int opacity = 80;                        // background opacity with acrylic, percent (30-100)
  bool animations = true;                  // open / page / highlight animations (also off when Windows turns them off)
  int candFont = 0;                        // candidate font: 0 Microsoft JhengHei, 1 PMingLiU, 2 DFKai-SB
  int readFont = 0;                        // the reading's font, same choices
  bool emojiUnnumbered = true;             // emoji take no select key (picked with the arrows or the mouse)
  // Settings window
  bool mica = true;                        // Mica backdrop (Windows 11 22H2+)
  int uiPalette = 0;                       // settings window colours: 0 as the candidate window, 1 Windows, 2 paper, 3 deep sea, 4 vivid
  int uiAccent = 0;                        // settings window accent: 0 as the candidate window, 1 Windows, 2-7 kAccentChoices[1-6], 8 uiAccentCustom
  COLORREF uiAccentCustom = RGB(0, 103, 192);
  int uiAccentShade = 0;                   // as accentShade (unused while uiAccent = 0)
  // Touch keyboard
  bool touchKeyboardAuto = false;      // auto-show when a text box gets focus
  bool touchKeyboardFab = false;       // floating edge button to open the keyboard
  bool touchKeyboardExpanded = false;  // expanded full layout (arrows / Esc / Tab)
  int touchKeyboardScale = 100;        // display scale percent (70-150)
  bool touchKeyboardPreview = true;    // enlarged key-preview bubble on touch
  bool touchKeyboardHotkey = true;     // Ctrl+Alt+K toggles the touch keyboard
  int keyboardX = -1, keyboardY = -1;  // last floating position (-1 = bottom-centre)
  int fabEdge = 1;                     // 0 left edge, 1 right edge
  int fabY = -1;                       // -1 = lower-middle
  // Bumped by the settings program when it clears learning data; the IME then forgets it too.
  int resetPicks = 0, resetSentences = 0;
  // Bumped after importing user data: the IME re-reads its learning files.
  int reloadLearning = 0;
};

// An accent colour made lighter (shade > 0) or darker (shade < 0), shade in percent.
COLORREF ShadeColor(COLORREF c, int shade);
// The candidate window's look for these settings (also the settings program's preview).
CandidateWindow::Style CandidateStyle(const ZhuinSettings& s);
// Choices offered in the settings: candidate / reading fonts and accent colours.
extern const wchar_t* const kFontChoices[3];      // DirectWrite family names
extern const COLORREF kAccentChoices[7];          // [0] = CLR_INVALID (the Windows / palette accent)

// One line of user_words.tsv.
struct UserWord {
  std::wstring word, reading;  // reading may be empty (derived from the characters)
};
std::vector<UserWord> LoadUserWords();
bool AddUserWord(const std::wstring& word, const std::wstring& reading);
bool RemoveUserWord(const std::wstring& word);  // every line for that word
// Bopomofo from what the user typed: Bopomofo (ㄋㄧˇ ㄏㄠˇ) or Dachen keys (su3cl3), spaced per
// syllable. Returns false with a message when it does not fit `word` (one syllable per character).
bool NormalizeReading(const std::wstring& word, const std::wstring& typed, std::wstring* reading, std::wstring* error);

// Learning data: number of picked words and of learned word sequences.
void LearningStats(size_t* picks, size_t* sentences);
// Delete the learning files; the caller bumps resetPicks / resetSentences and saves settings.
void DeleteLearning(bool picks, bool sentences);

// Per-program Chinese / English (app_modes.tsv, lines "program.exe<TAB>zh|en").
// Returns 1 Chinese, 0 English, -1 not remembered.
int LoadAppMode(const std::wstring& exe);
void SaveAppMode(const std::wstring& exe, bool chinese);
bool EnglishByDefault(const std::wstring& exe);  // terminals and code editors
std::wstring CurrentExeName();                    // lower case, e.g. "code.exe"

// Backup: the user data files copied to / from a folder. Import keeps a copy of the current
// files in <user dir>\before-import first. Return the number of files copied (-1: failed), with
// the problem in *error; after an export *error holds the new backup folder instead.
int ExportUserData(const std::wstring& folder, std::wstring* error);
int ImportUserData(const std::wstring& folder, std::wstring* error);
bool HasUserData(const std::wstring& folder);
// A word list (UTF-8, UTF-16 or Big5 text; one word per line, optionally followed by Tab, comma
// or space and its Bopomofo / Dachen keys). Words already in the list are skipped.
bool ImportWordList(const std::wstring& file, int* added, int* skipped, std::wstring* error);

std::wstring UserDataDir();    // %APPDATA%\Zhuin (created if missing; in a sandboxed program the user's real folder)
// Running in a sandboxed program (AppContainer: Start search, Windows Settings, Store apps).
bool InAppContainer();
// Let sandboxed programs read settings.ini and user_words.tsv (read only; not the learning files
// or the quick text), so the user words apply in Start search too; `on` = false takes it back.
// Does nothing when called from a sandboxed program.
void ShareWithSandboxedApps(bool on);
std::wstring QuickTextPath();  // %APPDATA%\Zhuin\quick_text.tsv
std::wstring SettingsPath();
std::wstring UserWordsPath();  // %APPDATA%\Zhuin\user_words.tsv

ZhuinSettings LoadSettings();
bool SaveSettings(const ZhuinSettings& s);

// Last-write time of a file as a 64-bit value (0 if it does not exist).
unsigned long long FileStamp(const std::wstring& path);

// Creates user_words.tsv with a help header if missing, then opens it in Notepad.
void OpenUserWordsFile();
// Creates quick_text.tsv with a help header if missing, then opens it in Notepad.
void OpenQuickTextFile();
// Opens %APPDATA%\Zhuin in Explorer.
void OpenUserDataFolder();
// Full path to an executable in %SystemRoot%\System32 (e.g. notepad.exe, msiexec.exe).
std::wstring SystemExePath(const wchar_t* name);
