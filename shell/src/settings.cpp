#include "settings.h"
#include <shlobj.h>

std::wstring UserDataDir() {
  wchar_t appdata[MAX_PATH];
  std::wstring dir;
  if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, appdata))) {
    dir = std::wstring(appdata) + L"\\Zhuin";
    CreateDirectoryW(dir.c_str(), nullptr);
  }
  return dir;
}

std::wstring SettingsPath() { return UserDataDir() + L"\\settings.ini"; }
std::wstring UserWordsPath() { return UserDataDir() + L"\\user_words.tsv"; }

static int GetInt(const wchar_t* key, int def, const std::wstring& path) {
  return static_cast<int>(GetPrivateProfileIntW(L"Zhuin", key, def, path.c_str()));
}

ZhuinSettings LoadSettings() {
  ZhuinSettings s;
  std::wstring path = SettingsPath();
  wchar_t keys[32] = {};
  GetPrivateProfileStringW(L"Zhuin", L"SelectKeys", s.selectKeys.c_str(), keys, 32, path.c_str());
  s.selectKeys = keys;
  if (s.selectKeys.empty()) s.selectKeys = L"123456789";
  s.perPage = GetInt(L"PerPage", s.perPage, path);
  s.commitOnPunct = GetInt(L"CommitOnPunct", 1, path) != 0;
  s.chinesePunct = GetInt(L"ChinesePunct", 1, path) != 0;
  s.startChinese = GetInt(L"StartChinese", 1, path) != 0;
  s.startFullWidth = GetInt(L"StartFullWidth", 1, path) != 0;
  s.startFullWidthEnglish = GetInt(L"StartFullWidthEnglish", 0, path) != 0;
  s.learn = GetInt(L"Learn", 1, path) != 0;
  s.emoji = GetInt(L"Emoji", 1, path) != 0;
  s.mixedEnglish = GetInt(L"MixedEnglish", 1, path) != 0;
  s.fontSize = GetInt(L"FontSize", s.fontSize, path);
  s.numbers = GetInt(L"Numbers", 1, path) != 0;
  s.lightTone = GetInt(L"LightTone", 1, path) != 0;
  s.assoc = GetInt(L"Assoc", 1, path) != 0;
  s.layout = GetInt(L"Layout", 0, path) == 1 ? 1 : 0;
  s.theme = GetInt(L"Theme", 0, path);
  if (s.theme < 0 || s.theme > 2) s.theme = 0;
  s.showReading = GetInt(L"ShowReading", 1, path) != 0;
  s.groups = GetInt(L"Groups", 1, path) != 0;
  s.markers = GetInt(L"Markers", 1, path) != 0;
  s.zoom = GetInt(L"Zoom", 1, path) != 0;
  s.mica = GetInt(L"Mica", 1, path) != 0;
  s.resetPicks = GetInt(L"ResetPicks", 0, path);
  s.resetSentences = GetInt(L"ResetSentences", 0, path);
  if (s.perPage < 3) s.perPage = 3;
  if (s.perPage > static_cast<int>(s.selectKeys.size())) s.perPage = static_cast<int>(s.selectKeys.size());
  if (s.fontSize < 10) s.fontSize = 10;
  if (s.fontSize > 36) s.fontSize = 36;
  return s;
}

bool SaveSettings(const ZhuinSettings& s) {
  std::wstring path = SettingsPath();
  bool ok = true;
  auto putInt = [&](const wchar_t* k, int v) {
    ok &= WritePrivateProfileStringW(L"Zhuin", k, std::to_wstring(v).c_str(), path.c_str()) != 0;
  };
  ok &= WritePrivateProfileStringW(L"Zhuin", L"SelectKeys", s.selectKeys.c_str(), path.c_str()) != 0;
  putInt(L"PerPage", s.perPage);
  putInt(L"CommitOnPunct", s.commitOnPunct);
  putInt(L"ChinesePunct", s.chinesePunct);
  putInt(L"StartChinese", s.startChinese);
  putInt(L"StartFullWidth", s.startFullWidth);
  putInt(L"StartFullWidthEnglish", s.startFullWidthEnglish);
  putInt(L"Learn", s.learn);
  putInt(L"Emoji", s.emoji);
  putInt(L"MixedEnglish", s.mixedEnglish);
  putInt(L"FontSize", s.fontSize);
  putInt(L"Numbers", s.numbers);
  putInt(L"LightTone", s.lightTone);
  putInt(L"Assoc", s.assoc);
  putInt(L"Layout", s.layout);
  putInt(L"Theme", s.theme);
  putInt(L"ShowReading", s.showReading);
  putInt(L"Groups", s.groups);
  putInt(L"Markers", s.markers);
  putInt(L"Zoom", s.zoom);
  putInt(L"Mica", s.mica);
  putInt(L"ResetPicks", s.resetPicks);
  putInt(L"ResetSentences", s.resetSentences);
  return ok;
}

unsigned long long FileStamp(const std::wstring& path) {
  WIN32_FILE_ATTRIBUTE_DATA d;
  if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d)) return 0;
  return (static_cast<unsigned long long>(d.ftLastWriteTime.dwHighDateTime) << 32) | d.ftLastWriteTime.dwLowDateTime;
}

#include <shellapi.h>
#include <algorithm>
#include <cstring>
#include <cwctype>
#include <set>

static void EnsureUserWordsFile() {
  std::wstring path = UserWordsPath();
  if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
    // UTF-8 (no BOM) help text. Written as bytes so the source encoding does not matter.
    const char* tmpl =
        "# \xE8\x87\xAA\xE8\xA8\x82\xE8\xA9\x9E\xE5\xBD\x99 / Custom words\n"
        "# \xE6\xA0\xBC\xE5\xBC\x8F: \xE8\xA9\x9E<Tab>\xE8\xAE\x80\xE9\x9F\xB3(\xE5\x8F\xAF\xE7\x9C\x81\xE7\x95\xA5)<Tab>\xE6\xAC\x8A\xE9\x87\x8D(\xE5\x8F\xAF\xE7\x9C\x81\xE7\x95\xA5)\n"
        "# Format: word<Tab>bopomofo(optional, e.g. \xE3\x84\x8B\xE3\x84\xA7\xCB\x87 \xE3\x84\x8F\xE3\x84\xA0\xCB\x87)<Tab>weight(optional, default 20000)\n"
        "# \xE5\x84\xB2\xE5\xad\x98\xE5\xBE\x8C\xE5\x88\x87\xE6\x8F\x9B\xE8\xA6\x96\xE7\xAA\x97\xE5\x8D\xB3\xE7\x94\x9F\xE6\x95\x88 / Takes effect when you switch windows.\n"
        "# \xE4\xBE\x8B / Example (remove the leading #):\n"
        "# \xE7\x8F\xAD\xE8\xA9\x9E\n";
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
      DWORD written = 0;
      WriteFile(h, tmpl, static_cast<DWORD>(strlen(tmpl)), &written, nullptr);
      CloseHandle(h);
    }
  }
}

void OpenUserWordsFile() {
  EnsureUserWordsFile();
  std::wstring path = UserWordsPath();
  std::wstring args = L"\"" + path + L"\"";
  ShellExecuteW(nullptr, L"open", L"notepad.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

void OpenUserDataFolder() {
  std::wstring dir = UserDataDir();
  ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// ---- user words and learning data (UTF-8 files next to settings.ini)

static std::wstring ReadUtf8(const std::wstring& path) {
  HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return L"";
  std::string bytes;
  char buf[65536];
  DWORD n = 0;
  while (ReadFile(h, buf, sizeof(buf), &n, nullptr) && n > 0) bytes.append(buf, n);
  CloseHandle(h);
  if (bytes.size() >= 3 && bytes.compare(0, 3, "\xEF\xBB\xBF") == 0) bytes.erase(0, 3);
  if (bytes.empty()) return L"";
  int len = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
  std::wstring out(static_cast<size_t>(len), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), &out[0], len);
  return out;
}

static bool WriteUtf8(const std::wstring& path, const std::wstring& text, bool append) {
  int len = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  std::string bytes(static_cast<size_t>(len), '\0');
  if (len > 0) WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &bytes[0], len, nullptr, nullptr);
  HANDLE h = CreateFileW(path.c_str(), append ? FILE_APPEND_DATA : GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                         append ? OPEN_ALWAYS : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  DWORD written = 0;
  BOOL ok = WriteFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
  CloseHandle(h);
  return ok && written == bytes.size();
}

static std::vector<std::wstring> Lines(const std::wstring& text) {
  std::vector<std::wstring> out;
  size_t start = 0;
  while (start < text.size()) {
    size_t end = text.find(L'\n', start);
    if (end == std::wstring::npos) end = text.size();
    std::wstring line = text.substr(start, end - start);
    if (!line.empty() && line.back() == L'\r') line.pop_back();
    out.push_back(line);
    start = end + 1;
  }
  return out;
}

static std::wstring Trim(const std::wstring& s) {
  size_t a = s.find_first_not_of(L" \t\r\n\x3000"), b = s.find_last_not_of(L" \t\r\n\x3000");
  return a == std::wstring::npos ? L"" : s.substr(a, b - a + 1);
}

static std::wstring FirstField(const std::wstring& line) { return Trim(line.substr(0, line.find(L'\t'))); }

std::vector<UserWord> LoadUserWords() {
  std::vector<UserWord> out;
  for (const std::wstring& line : Lines(ReadUtf8(UserWordsPath()))) {
    const std::wstring t = Trim(line);
    if (t.empty() || t[0] == L'#') continue;
    UserWord w;
    w.word = FirstField(line);
    size_t tab = line.find(L'\t');
    if (tab != std::wstring::npos) {
      std::wstring rest = line.substr(tab + 1);
      w.reading = Trim(rest.substr(0, rest.find(L'\t')));
    }
    if (!w.word.empty()) out.push_back(w);
  }
  return out;
}

bool AddUserWord(const std::wstring& word, const std::wstring& reading) {
  EnsureUserWordsFile();
  const std::wstring path = UserWordsPath();
  const std::wstring old = ReadUtf8(path);
  std::wstring line = (old.empty() || old.back() == L'\n') ? L"" : L"\n";
  line += word;
  if (!reading.empty()) line += L"\t" + reading;
  line += L"\n";
  return WriteUtf8(path, line, true);
}

bool RemoveUserWord(const std::wstring& word) {
  const std::wstring path = UserWordsPath();
  std::wstring out;
  for (const std::wstring& line : Lines(ReadUtf8(path))) {
    const std::wstring t = Trim(line);
    if (!t.empty() && t[0] != L'#' && FirstField(line) == word) continue;
    out += line + L"\n";
  }
  return WriteUtf8(path, out, false);
}

bool NormalizeReading(const std::wstring& word, const std::wstring& typed, std::wstring* reading, std::wstring* error) {
  // Dachen layout: keys in the order of the Bopomofo letters ㄅㄆㄇㄈ ...
  static const wchar_t kKeys[] = L"1qaz2wsxedcrfv5tgbyhnujm8ik,9ol.0p;/-";
  static const wchar_t kSyms[] = L"ㄅㄆㄇㄈㄉㄊㄋㄌㄍㄎㄏㄐㄑㄒㄓㄔㄕㄖㄗㄘㄙㄧㄨㄩㄚㄛㄜㄝㄞㄟㄠㄡㄢㄣㄤㄥㄦ";
  const std::wstring in = Trim(typed);
  reading->clear();
  if (in.empty()) return true;  // derived from the characters
  std::vector<std::wstring> syl;
  bool keys = false;
  for (wchar_t c : in)
    if (c < 0x80 && c != L' ') keys = true;
  if (keys) {
    std::wstring cur;
    for (wchar_t c : in) {
      c = static_cast<wchar_t>(towlower(c));
      if (c == L'3' || c == L'4' || c == L'6') {
        cur += c == L'3' ? L"ˇ" : c == L'4' ? L"ˋ" : L"ˊ";
        if (cur.size() > 1) syl.push_back(cur);
        cur.clear();
      } else if (c == L'7') {
        if (!cur.empty()) syl.push_back(L"˙" + cur);
        cur.clear();
      } else if (c == L' ') {
        if (!cur.empty()) syl.push_back(cur);
        cur.clear();
      } else {
        const wchar_t* p = wcschr(kKeys, c);
        if (!p || !c) {
          *error = std::wstring(L"無法辨識的按鍵「") + c + L"」。注音可輸入注音符號，或大千鍵盤的按鍵（例如 su3cl3）。";
          return false;
        }
        cur += kSyms[p - kKeys];
      }
    }
    if (!cur.empty()) syl.push_back(cur);
  } else {
    std::wstring cur;
    for (wchar_t c : in + L" ") {
      if (c == L' ' || c == L'\x3000') {
        if (!cur.empty()) syl.push_back(cur);
        cur.clear();
      } else {
        cur += c;
      }
    }
  }
  size_t chars = 0;
  for (size_t i = 0; i < word.size(); ++i)
    if (!(word[i] >= 0xDC00 && word[i] <= 0xDFFF)) ++chars;  // count code points
  if (syl.size() != chars) {
    *error = L"讀音有 " + std::to_wstring(syl.size()) + L" 個音，但「" + word + L"」有 " + std::to_wstring(chars) +
             L" 個字。\n每個字一個音；一聲用空白隔開，例如：ㄅㄢ ㄘˊ，或按鍵 1j0 h6。";
    return false;
  }
  for (size_t i = 0; i < syl.size(); ++i) {
    if (i) *reading += L" ";
    *reading += syl[i];
  }
  return true;
}

void LearningStats(size_t* picks, size_t* sentences) {
  const std::wstring dir = UserDataDir();
  std::set<std::wstring> words;  // a line starting with TAB forgets the word again
  for (const std::wstring& line : Lines(ReadUtf8(dir + L"\\picks.tsv"))) {
    if (line.empty()) continue;
    if (line[0] == L'\t') words.erase(line.substr(1));
    else words.insert(line);
  }
  *picks = words.size();
  size_t n = 0;
  for (const std::wstring& line : Lines(ReadUtf8(dir + L"\\user.tsv")))
    if (!line.empty()) ++n;
  *sentences = n;
}

void DeleteLearning(bool picks, bool sentences) {
  const std::wstring dir = UserDataDir();
  if (picks) {
    DeleteFileW((dir + L"\\picks.tsv").c_str());
    DeleteFileW((dir + L"\\last_choice.tsv").c_str());
  }
  if (sentences) DeleteFileW((dir + L"\\user.tsv").c_str());
}
