#pragma once
#include <windows.h>
#include <string>
#include <vector>

// User settings, shared by the IME (reads) and the settings program (writes).
// Stored in %APPDATA%\Zhuin\settings.ini.
struct ZhuinSettings {
  std::wstring selectKeys = L"123456789";  // keys that pick candidates
  int perPage = 9;                         // candidates per page (<= number of select keys)
  bool commitOnPunct = true;               // typing punctuation also commits the buffer
  bool chinesePunct = true;                // full-width Chinese punctuation
  bool startChinese = true;                // start in Chinese mode
  bool learn = true;                       // reorder candidates by the user's choices (learning)
  bool emoji = true;                       // emoji in the candidate list
  bool mixedEnglish = true;                // letters that cannot be Bopomofo become English
  bool startFullWidth = true;              // Chinese mode starts full-width (punctuation and symbols)
  bool startFullWidthEnglish = false;      // English mode starts full-width (every printable key)
  int fontSize = 14;                       // candidate window font size (pt)
  bool numbers = true;                     // number keys type digits where they cannot be Bopomofo
  bool lightTone = true;                   // light-tone syllables may be typed with the character's own tone
  bool assoc = false;                      // associated phrases after a commit (Shift + select key); off by default
  bool autoPair = true;                    // an opening bracket adds the closing one, cursor between
  bool simplified = false;                 // output Simplified Chinese characters
  bool appModes = true;                    // remember Chinese / English per program (terminals start in English)
  bool checkUpdates = true;                // the settings program looks for a new release (once a day)
  // Candidate window
  int layout = 0;                          // 0 vertical list, 1 horizontal row
  int theme = 0;                           // 0 follow Windows, 1 light, 2 dark
  bool showReading = true;                 // Bopomofo of the word above its candidates
  bool groups = true;                      // separators between words / characters / emoji / English
  bool markers = true;                     // marks on the user's own and learned words
  bool zoom = true;                        // enlarged glyph while the mouse is over a candidate
  // Settings window
  bool mica = true;                        // Mica backdrop (Windows 11 22H2+)
  // Bumped by the settings program when it clears learning data; the IME then forgets it too.
  int resetPicks = 0, resetSentences = 0;
  // Bumped after importing user data: the IME re-reads its learning files.
  int reloadLearning = 0;
  // Update check (written by the settings program): last check (days since 1601) and the newer
  // release found then ("v0.11.0"), empty if none.
  int lastUpdateCheck = 0;
  std::wstring updateAvailable;
};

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

std::wstring UserDataDir();    // %APPDATA%\Zhuin (created if missing)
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
