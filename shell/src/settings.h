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
  bool assoc = true;                       // associated phrases after a commit (Shift + select key)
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

std::wstring UserDataDir();    // %APPDATA%\Zhuin (created if missing)
std::wstring SettingsPath();
std::wstring UserWordsPath();  // %APPDATA%\Zhuin\user_words.tsv

ZhuinSettings LoadSettings();
bool SaveSettings(const ZhuinSettings& s);

// Last-write time of a file as a 64-bit value (0 if it does not exist).
unsigned long long FileStamp(const std::wstring& path);

// Creates user_words.tsv with a help header if missing, then opens it in Notepad.
void OpenUserWordsFile();
// Opens %APPDATA%\Zhuin in Explorer.
void OpenUserDataFolder();
