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
  return ok;
}

unsigned long long FileStamp(const std::wstring& path) {
  WIN32_FILE_ATTRIBUTE_DATA d;
  if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d)) return 0;
  return (static_cast<unsigned long long>(d.ftLastWriteTime.dwHighDateTime) << 32) | d.ftLastWriteTime.dwLowDateTime;
}

#include <shellapi.h>
#include <cstring>

void OpenUserWordsFile() {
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
  std::wstring args = L"\"" + path + L"\"";
  ShellExecuteW(nullptr, L"open", L"notepad.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

void OpenUserDataFolder() {
  std::wstring dir = UserDataDir();
  ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}
