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
  s.fontSize = GetInt(L"FontSize", s.fontSize, path);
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
  putInt(L"FontSize", s.fontSize);
  return ok;
}

unsigned long long FileStamp(const std::wstring& path) {
  WIN32_FILE_ATTRIBUTE_DATA d;
  if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d)) return 0;
  return (static_cast<unsigned long long>(d.ftLastWriteTime.dwHighDateTime) << 32) | d.ftLastWriteTime.dwLowDateTime;
}
