#include "settings.h"
#include "trace.h"
#include <algorithm>
#include <atomic>
#include <climits>
#include <shlobj.h>
#include <aclapi.h>
#include <sddl.h>
#include <userenv.h>

bool InAppContainer() {
  static const bool sandboxed = [] {
    DWORD is = 0, len = 0;
    return GetTokenInformation(GetCurrentProcessToken(), TokenIsAppContainer, &is, sizeof(is), &len) && is != 0;
  }();
  return sandboxed;
}

std::wstring SystemExePath(const wchar_t* name) {
  wchar_t sys[MAX_PATH] = {};
  UINT n = GetSystemDirectoryW(sys, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) return name ? std::wstring(name) : std::wstring();
  std::wstring p(sys, n);
  if (!p.empty() && p.back() != L'\\') p += L'\\';
  if (name) p += name;
  return p;
}

std::wstring UserDataDir() {
  if (InAppContainer()) {
    // Sandboxed programs (Start search, Store apps): the user's real folder, which the known-folder
    // functions may redirect into the app's own storage. Read-only here (see ShareWithSandboxedApps).
    static const std::wstring real = [] {
      wchar_t profile[MAX_PATH];
      DWORD n = MAX_PATH;
      if (GetUserProfileDirectoryW(GetCurrentProcessToken(), profile, &n)) return std::wstring(profile) + L"\\AppData\\Roaming\\Zhuin";
      wchar_t p[MAX_PATH];
      return SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, p)) ? std::wstring(p) + L"\\Zhuin" : std::wstring();
    }();
    return real;
  }
  static const std::wstring cached = [] {
    wchar_t appdata[MAX_PATH];
    std::wstring dir;
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, appdata))) {
      dir = std::wstring(appdata) + L"\\Zhuin";
      CreateDirectoryW(dir.c_str(), nullptr);
    }
    return dir;
  }();
  return cached;
}

void ShareWithSandboxedApps(bool on) {
  if (InAppContainer()) return;  // only the user's own programs may change this
  // ALL APPLICATION PACKAGES and ALL RESTRICTED APPLICATION PACKAGES: read only, and only the
  // settings and the user words (not the learning files or the quick text).
  static const wchar_t* const kSids[] = {L"S-1-15-2-1", L"S-1-15-2-2"};
  for (const std::wstring& path : {SettingsPath(), UserWordsPath()}) {
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl, nullptr, &sd) !=
        ERROR_SUCCESS)
      continue;
    // Already as wanted? (an explicit allow ACE for the first SID)
    bool has = false;
    PSID first = nullptr;
    ConvertStringSidToSidW(kSids[0], &first);
    for (DWORD i = 0; dacl && first && i < dacl->AceCount; ++i) {
      ACCESS_ALLOWED_ACE* ace = nullptr;
      if (GetAce(dacl, i, reinterpret_cast<void**>(&ace)) && ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE &&
          !(ace->Header.AceFlags & INHERITED_ACE) && EqualSid(&ace->SidStart, first))
        has = true;
    }
    if (first) LocalFree(first);
    if (has != on) {
      EXPLICIT_ACCESSW ea[2] = {};
      PSID sids[2] = {};
      for (int k = 0; k < 2; ++k) {
        ConvertStringSidToSidW(kSids[k], &sids[k]);
        ea[k].grfAccessPermissions = FILE_GENERIC_READ;
        ea[k].grfAccessMode = on ? GRANT_ACCESS : REVOKE_ACCESS;
        ea[k].grfInheritance = NO_INHERITANCE;
        ea[k].Trustee.TrusteeForm = TRUSTEE_IS_SID;
        ea[k].Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        ea[k].Trustee.ptstrName = static_cast<LPWSTR>(sids[k]);
      }
      PACL updated = nullptr;
      if (sids[0] && sids[1] && SetEntriesInAclW(2, ea, dacl, &updated) == ERROR_SUCCESS) {
        SetNamedSecurityInfoW(const_cast<LPWSTR>(path.c_str()), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
                              updated, nullptr);
        LocalFree(updated);
      }
      for (PSID s : sids)
        if (s) LocalFree(s);
    }
    LocalFree(sd);
  }
}

std::wstring SettingsPath() { return UserDataDir() + L"\\settings.ini"; }
std::wstring UserWordsPath() { return UserDataDir() + L"\\user_words.tsv"; }
std::wstring QuickTextPath() { return UserDataDir() + L"\\quick_text.tsv"; }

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
  // "StartFullWidthZh" (not the old "StartFullWidth", saved as 1 by earlier versions): half-width by default.
  s.startFullWidth = GetInt(L"StartFullWidthZh", 0, path) != 0;
  s.halfWidthFullPunct = GetInt(L"HalfWidthFullPunct", 1, path) != 0;
  s.startFullWidthEnglish = GetInt(L"StartFullWidthEnglish", 0, path) != 0;
  s.learn = GetInt(L"Learn", 1, path) != 0;
  s.appWords = GetInt(L"AppWords", 1, path) != 0;
  TraceOn() = GetInt(L"Trace", 0, path) != 0;
  s.emoji = GetInt(L"Emoji", 1, path) != 0;
  s.mixedEnglish = GetInt(L"MixedEnglish", 1, path) != 0;
  s.fontSize = GetInt(L"FontSize", s.fontSize, path);
  s.numbers = GetInt(L"Numbers", 1, path) != 0;
  s.numbersFirst = GetInt(L"NumbersFirst", 0, path) != 0;
  s.alnumFirst = GetInt(L"AlnumFirst", 1, path) != 0;
  s.lightTone = GetInt(L"LightTone", 1, path) != 0;
  s.toneless = GetInt(L"Toneless", 0, path) != 0;
  s.fuzzyEnEng = GetInt(L"FuzzyEnEng", 0, path) != 0;
  s.fuzzyZhZ = GetInt(L"FuzzyZhZ", 0, path) != 0;
  s.fuzzyChC = GetInt(L"FuzzyChC", 0, path) != 0;
  s.fuzzyShS = GetInt(L"FuzzyShS", 0, path) != 0;
  s.typoAdjacent = GetInt(L"TypoAdjacent", 1, path) != 0;
  // "Associations" (not the old "Assoc", saved as 1 by earlier versions): off unless switched on again.
  s.assoc = GetInt(L"Associations", 0, path) != 0;
  s.autoPair = GetInt(L"AutoPair", 1, path) != 0;
  s.selectToWord = GetInt(L"SelectToWord", 1, path) != 0;
  s.tai = GetInt(L"Tai", 1, path) != 0;
  s.rerank = GetInt(L"Rerank", 1, path) != 0;
  s.simplified = GetInt(L"Simplified", 0, path) != 0;
  s.appModes = GetInt(L"AppModes", 1, path) != 0;
  s.reloadLearning = GetInt(L"ReloadLearning", 0, path);
  s.layout = GetInt(L"Layout", 0, path) == 1 ? 1 : 0;
  s.theme = GetInt(L"Theme", 0, path);
  if (s.theme < 0 || s.theme > 2) s.theme = 0;
  s.showReading = GetInt(L"ShowReading", 1, path) != 0;
  s.groups = GetInt(L"Groups", 1, path) != 0;
  s.markers = GetInt(L"Markers", 1, path) != 0;
  s.zoom = GetInt(L"Zoom", 1, path) != 0;
  s.mica = GetInt(L"Mica", 1, path) != 0;
  s.uiPalette = std::clamp(GetInt(L"UiPalette", 0, path), 0, 4);
  s.uiAccent = std::clamp(GetInt(L"UiAccent", 0, path), 0, 8);
  s.uiAccentCustom = static_cast<COLORREF>(GetInt(L"UiAccentCustom", static_cast<int>(s.uiAccentCustom), path)) & 0xFFFFFF;
  s.uiAccentShade = std::clamp(GetInt(L"UiAccentShade", 0, path), -50, 50);
  s.density = std::clamp(GetInt(L"Density", 0, path), 0, 2);
  s.palette = std::clamp(GetInt(L"Palette", 0, path), 0, 3);
  s.accent = std::clamp(GetInt(L"Accent", 0, path), 0, 7);
  s.accentCustom = static_cast<COLORREF>(GetInt(L"AccentCustom", static_cast<int>(s.accentCustom), path)) & 0xFFFFFF;
  s.accentShade = std::clamp(GetInt(L"AccentShade", 0, path), -50, 50);
  s.acrylic = GetInt(L"Acrylic", 1, path) != 0;
  s.opacity = std::clamp(GetInt(L"Opacity", 80, path), 30, 100);
  s.animations = GetInt(L"Animations", 1, path) != 0;
  s.candFont = std::clamp(GetInt(L"CandFont", 0, path), 0, 2);
  s.readFont = std::clamp(GetInt(L"ReadFont", 0, path), 0, 2);
  s.emojiUnnumbered = GetInt(L"EmojiUnnumbered", 1, path) != 0;
  s.touchKeyboardAuto = GetInt(L"TouchKeyboardAuto", 0, path) != 0;
  s.touchKeyboardFab = GetInt(L"TouchKeyboardFab", 0, path) != 0;
  s.touchKeyboardExpanded = GetInt(L"TouchKeyboardExpanded", 0, path) != 0;
  s.touchKeyboardScale = std::clamp(GetInt(L"TouchKeyboardScale", 100, path), 70, 150);
  s.touchKeyboardPreview = GetInt(L"TouchKeyboardPreview", 1, path) != 0;
  s.touchKeyboardHotkey = GetInt(L"TouchKeyboardHotkey", 1, path) != 0;
  s.keyboardX = GetInt(L"KeyboardX", -1, path);
  s.keyboardY = GetInt(L"KeyboardY", -1, path);
  s.fabEdge = GetInt(L"FabEdge", 1, path) == 0 ? 0 : 1;
  s.fabY = GetInt(L"FabY", -1, path);
  s.resetPicks = GetInt(L"ResetPicks", 0, path);
  s.resetSentences = GetInt(L"ResetSentences", 0, path);
  if (s.perPage < 3) s.perPage = 3;
  if (s.perPage > static_cast<int>(s.selectKeys.size())) s.perPage = static_cast<int>(s.selectKeys.size());
  if (s.fontSize < 10) s.fontSize = 10;
  if (s.fontSize > 36) s.fontSize = 36;
  return s;
}

const wchar_t* const kFontChoices[3] = {L"Microsoft JhengHei UI", L"PMingLiU", L"DFKai-SB"};
const COLORREF kAccentChoices[7] = {CLR_INVALID,      RGB(0, 103, 192), RGB(3, 131, 135), RGB(16, 124, 16),
                                    RGB(202, 80, 16), RGB(196, 43, 28), RGB(135, 100, 184)};

COLORREF ShadeColor(COLORREF c, int shade) {
  if (c == CLR_INVALID || shade == 0) return c;
  const float t = std::clamp(shade, -100, 100) / 100.0f;
  const int target = t > 0 ? 255 : 0;
  const float k = t > 0 ? t : -t;
  auto m = [&](int x) { return static_cast<BYTE>(x + (target - x) * k + 0.5f); };
  return RGB(m(GetRValue(c)), m(GetGValue(c)), m(GetBValue(c)));
}

CandidateWindow::Style CandidateStyle(const ZhuinSettings& s) {
  CandidateWindow::Style st;
  st.horizontal = s.layout == 1;
  st.showReading = s.showReading;
  st.groups = s.groups;
  st.markers = s.markers;
  st.zoom = s.zoom;
  st.theme = s.theme == 1 ? CandidateWindow::Theme::Light : s.theme == 2 ? CandidateWindow::Theme::Dark : CandidateWindow::Theme::Auto;
  st.density = s.density;
  st.palette = s.palette;
  st.accent = s.accent == 7 ? s.accentCustom : kAccentChoices[std::clamp(s.accent, 0, 6)];
  st.accentShade = s.accentShade;
  st.acrylic = s.acrylic;
  st.opacity = s.opacity;
  st.animations = s.animations;
  st.font = kFontChoices[std::clamp(s.candFont, 0, 2)];
  st.readingFont = kFontChoices[std::clamp(s.readFont, 0, 2)];
  return st;
}

static bool WriteBytesAtomic(const std::wstring& path, const void* data, size_t size) {
  static std::atomic<unsigned> seq{0};
  const DWORD pid = GetCurrentProcessId();
  for (int attempt = 0; attempt < 8; ++attempt) {
    const std::wstring tmp = path + L".tmp" + std::to_wstring(pid) + L"_" + std::to_wstring(seq.fetch_add(1));
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
      if (GetLastError() == ERROR_FILE_EXISTS) continue;
      return false;
    }
    DWORD written = 0;
    const BOOL ok = size == 0 || (WriteFile(h, data, static_cast<DWORD>(size), &written, nullptr) && written == size);
    CloseHandle(h);
    if (!ok) {
      DeleteFileW(tmp.c_str());
      return false;
    }
    if (MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    DeleteFileW(tmp.c_str());
    return false;
  }
  return false;
}

bool SaveSettings(const ZhuinSettings& s) {
  const std::wstring path = SettingsPath();
  if (path.empty()) return false;
  const int traceVal = GetInt(L"Trace", 0, path);
  std::wstring ini = L"[Zhuin]\r\n";
  ini.reserve(2048);
  auto putStr = [&](const wchar_t* k, const std::wstring& v) {
    ini += k;
    ini += L'=';
    ini += v;
    ini += L"\r\n";
  };
  auto putInt = [&](const wchar_t* k, int v) {
    ini += k;
    ini += L'=';
    ini += std::to_wstring(v);
    ini += L"\r\n";
  };
  putStr(L"SelectKeys", s.selectKeys);
  putInt(L"PerPage", s.perPage);
  putInt(L"CommitOnPunct", s.commitOnPunct);
  putInt(L"ChinesePunct", s.chinesePunct);
  putInt(L"StartChinese", s.startChinese);
  putInt(L"StartFullWidthZh", s.startFullWidth);
  putInt(L"HalfWidthFullPunct", s.halfWidthFullPunct);
  putInt(L"StartFullWidthEnglish", s.startFullWidthEnglish);
  putInt(L"Learn", s.learn);
  putInt(L"AppWords", s.appWords);
  if (traceVal != 0) putInt(L"Trace", traceVal);
  putInt(L"Emoji", s.emoji);
  putInt(L"MixedEnglish", s.mixedEnglish);
  putInt(L"FontSize", s.fontSize);
  putInt(L"Numbers", s.numbers);
  putInt(L"NumbersFirst", s.numbersFirst);
  putInt(L"AlnumFirst", s.alnumFirst);
  putInt(L"LightTone", s.lightTone);
  putInt(L"Toneless", s.toneless);
  putInt(L"FuzzyEnEng", s.fuzzyEnEng);
  putInt(L"FuzzyZhZ", s.fuzzyZhZ);
  putInt(L"FuzzyChC", s.fuzzyChC);
  putInt(L"FuzzyShS", s.fuzzyShS);
  putInt(L"TypoAdjacent", s.typoAdjacent);
  putInt(L"Associations", s.assoc);
  putInt(L"AutoPair", s.autoPair);
  putInt(L"SelectToWord", s.selectToWord);
  putInt(L"Tai", s.tai);
  putInt(L"Rerank", s.rerank);
  putInt(L"Simplified", s.simplified);
  putInt(L"AppModes", s.appModes);
  putInt(L"ReloadLearning", s.reloadLearning);
  putInt(L"Layout", s.layout);
  putInt(L"Theme", s.theme);
  putInt(L"ShowReading", s.showReading);
  putInt(L"Groups", s.groups);
  putInt(L"Markers", s.markers);
  putInt(L"Zoom", s.zoom);
  putInt(L"Mica", s.mica);
  putInt(L"UiPalette", s.uiPalette);
  putInt(L"UiAccent", s.uiAccent);
  putInt(L"UiAccentCustom", static_cast<int>(s.uiAccentCustom));
  putInt(L"UiAccentShade", s.uiAccentShade);
  putInt(L"Density", s.density);
  putInt(L"Palette", s.palette);
  putInt(L"Accent", s.accent);
  putInt(L"AccentCustom", static_cast<int>(s.accentCustom));
  putInt(L"AccentShade", s.accentShade);
  putInt(L"Acrylic", s.acrylic);
  putInt(L"Opacity", s.opacity);
  putInt(L"Animations", s.animations);
  putInt(L"CandFont", s.candFont);
  putInt(L"ReadFont", s.readFont);
  putInt(L"EmojiUnnumbered", s.emojiUnnumbered);
  putInt(L"TouchKeyboardAuto", s.touchKeyboardAuto);
  putInt(L"TouchKeyboardFab", s.touchKeyboardFab);
  putInt(L"TouchKeyboardExpanded", s.touchKeyboardExpanded);
  putInt(L"TouchKeyboardScale", s.touchKeyboardScale);
  putInt(L"TouchKeyboardPreview", s.touchKeyboardPreview);
  putInt(L"TouchKeyboardHotkey", s.touchKeyboardHotkey);
  putInt(L"KeyboardX", s.keyboardX);
  putInt(L"KeyboardY", s.keyboardY);
  putInt(L"FabEdge", s.fabEdge);
  putInt(L"FabY", s.fabY);
  putInt(L"ResetPicks", s.resetPicks);
  putInt(L"ResetSentences", s.resetSentences);

  bool asciiOnly = true;
  for (wchar_t c : ini) {
    if (c > 0x7f) {
      asciiOnly = false;
      break;
    }
  }
  if (asciiOnly) {
    std::string ascii;
    ascii.reserve(ini.size());
    for (wchar_t c : ini) ascii.push_back(static_cast<char>(c));
    return WriteBytesAtomic(path, ascii.data(), ascii.size());
  }
  std::wstring withBom;
  withBom.reserve(ini.size() + 1);
  withBom.push_back(0xFEFF);
  withBom.append(ini);
  return WriteBytesAtomic(path, withBom.data(), withBom.size() * sizeof(wchar_t));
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
  ShellExecuteW(nullptr, L"open", SystemExePath(L"notepad.exe").c_str(), args.c_str(), nullptr, SW_SHOWNORMAL);
}

void OpenQuickTextFile() {
  const std::wstring path = QuickTextPath();
  if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
    // UTF-8 help text, written as bytes so the source encoding does not matter.
    const char* tmpl =
        "# \xE5\xBF\xAB\xE6\x8D\xB7\xE6\x96\x87\xE5\xAD\x97 / Quick text\n"
        "# \xE6\xA0\xBC\xE5\xBC\x8F: \xE4\xBB\xA3\xE7\xA2\xBC<Tab>\xE6\x96\x87\xE5\xAD\x97  "
        "(\xE4\xBB\xA3\xE7\xA2\xBC\xE5\x8F\xAF\xE7\x9C\x81\xE7\x95\xA5)\n"
        "# Format: code<Tab>text. Type the code as an English word (e.g. addr) and pick the text.\n"
        "# Lines without a code only appear in the symbol menu (` key).\n"
        "# \xE4\xBE\x8B / Examples (remove the leading #):\n"
        "# addr\t\xE5\x8F\xB0\xE5\x8C\x97\xE5\xB8\x82\xE4\xBF\xA1\xE7\xBE\xA9\xE5\x8D\x80\n"
        "# sig\t\xE6\x95\xAC\xE7\xA5\x9D \xE9\xA0\x86\xE5\xBF\x83\n"
        "# \xE3\x80\x90\xE3\x80\x91\n";
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
      DWORD written = 0;
      WriteFile(h, tmpl, static_cast<DWORD>(strlen(tmpl)), &written, nullptr);
      CloseHandle(h);
    }
  }
  ShellExecuteW(nullptr, L"open", SystemExePath(L"notepad.exe").c_str(), (L"\"" + path + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
}

void OpenUserDataFolder() {
  std::wstring dir = UserDataDir();
  ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// ---- user words and learning data (UTF-8 files next to settings.ini)

static std::wstring ReadUtf8(const std::wstring& path) {
  constexpr size_t kMaxBytes = 32u << 20;  // 32 MB cap
  HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return L"";
  std::string bytes;
  char buf[65536];
  DWORD n = 0;
  while (ReadFile(h, buf, sizeof(buf), &n, nullptr) && n > 0) {
    if (bytes.size() + n > kMaxBytes) {
      bytes.append(buf, kMaxBytes - bytes.size());
      break;
    }
    bytes.append(buf, n);
  }
  CloseHandle(h);
  if (bytes.size() >= 3 && bytes.compare(0, 3, "\xEF\xBB\xBF") == 0) bytes.erase(0, 3);
  if (bytes.empty() || bytes.size() > static_cast<size_t>(INT_MAX)) return L"";
  int len = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
  if (len <= 0) return L"";
  std::wstring out(static_cast<size_t>(len), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), &out[0], len);
  return out;
}

static bool WriteUtf8(const std::wstring& path, const std::wstring& text, bool append) {
  int len = text.empty() ? 0 : WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  if (len < 0) return false;
  std::string bytes(static_cast<size_t>(len), '\0');
  if (len > 0) WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &bytes[0], len, nullptr, nullptr);
  if (!append) return WriteBytesAtomic(path, bytes.data(), bytes.size());
  HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  DWORD written = 0;
  BOOL ok = WriteFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
  CloseHandle(h);
  return ok && written == bytes.size();
}

static bool FileNeedsLeadingNewline(const std::wstring& path) {
  HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  LARGE_INTEGER sz = {};
  bool need = false;
  if (GetFileSizeEx(h, &sz) && sz.QuadPart > 0) {
    LARGE_INTEGER back = {};
    back.QuadPart = -1;
    char ch = '\n';
    DWORD got = 0;
    if (SetFilePointerEx(h, back, nullptr, FILE_END) && ReadFile(h, &ch, 1, &got, nullptr) && got == 1) {
      need = (ch != '\n');
    }
  }
  CloseHandle(h);
  return need;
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
  std::wstring line = FileNeedsLeadingNewline(path) ? L"\n" : L"";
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
    for (wchar_t c : in) {
      if (c == L' ' || c == L'\x3000') {
        if (!cur.empty()) syl.push_back(cur);
        cur.clear();
      } else if (c == L'ˊ' || c == L'ˇ' || c == L'ˋ') {
        if (cur.empty()) {
          *error = L"聲調符號前缺少注音符號。請輸入正確的注音（例如：ㄋㄧˇ ㄏㄠˇ）。";
          return false;
        }
        cur += c;
        syl.push_back(cur);
        cur.clear();
      } else if (c == L'˙') {
        if (!cur.empty()) {
          syl.push_back(cur);
          cur.clear();
        }
        cur += c;
      } else if (wcschr(kSyms, c)) {
        cur += c;
      } else {
        *error = std::wstring(L"讀音包含無效字元「") + c + L"」。請輸入注音符號（例如：ㄋㄧˇ ㄏㄠˇ）或大千按鍵（su3cl3）。";
        return false;
      }
    }
    if (!cur.empty()) {
      if (cur == L"˙") {
        *error = L"輕聲符號「˙」後缺少注音符號。";
        return false;
      }
      syl.push_back(cur);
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
  std::set<std::wstring> words;  // "word<TAB>count" or "word"; a line starting with TAB forgets the word
  for (const std::wstring& line : Lines(ReadUtf8(dir + L"\\picks.tsv"))) {
    if (line.empty()) continue;
    if (line[0] == L'\t') words.erase(line.substr(1));
    else words.insert(line.substr(0, line.find(L'\t')));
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

// ---- per-program Chinese / English

std::wstring CurrentExeName() {
  wchar_t path[MAX_PATH] = {};
  DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
  std::wstring p(path, n);
  std::wstring name = p.substr(p.find_last_of(L"\\/") + 1);
  for (wchar_t& c : name) c = static_cast<wchar_t>(towlower(c));
  return name;
}

bool EnglishByDefault(const std::wstring& exe) {
  static const wchar_t* const kApps[] = {
      L"cmd.exe", L"powershell.exe", L"pwsh.exe", L"powershell_ise.exe", L"windowsterminal.exe", L"wt.exe",
      L"openconsole.exe", L"conhost.exe", L"mintty.exe", L"putty.exe", L"kitty.exe", L"alacritty.exe", L"wezterm-gui.exe",
      L"code.exe", L"code - insiders.exe", L"cursor.exe", L"windsurf.exe", L"devenv.exe", L"rider64.exe", L"idea64.exe",
      L"pycharm64.exe", L"clion64.exe", L"webstorm64.exe", L"goland64.exe", L"phpstorm64.exe", L"datagrip64.exe",
      L"studio64.exe", L"sublime_text.exe", L"notepad++.exe", L"vim.exe", L"gvim.exe", L"nvim-qt.exe", L"zed.exe",
      L"matlab.exe", L"rstudio.exe", L"ssms.exe", L"mobaxterm.exe", L"securecrt.exe", L"xshell.exe", L"tabby.exe"};
  for (const wchar_t* a : kApps)
    if (exe == a) return true;
  return false;
}

static std::wstring AppModesPath() { return UserDataDir() + L"\\app_modes.tsv"; }

int LoadAppMode(const std::wstring& exe) {
  for (const std::wstring& line : Lines(ReadUtf8(AppModesPath()))) {
    const size_t tab = line.find(L'\t');
    if (tab == std::wstring::npos || line.substr(0, tab) != exe) continue;
    const std::wstring v = Trim(line.substr(tab + 1));
    return v == L"zh" ? 1 : v == L"en" ? 0 : -1;
  }
  return -1;
}

void SaveAppMode(const std::wstring& exe, bool chinese) {
  if (exe.empty()) return;
  std::wstring out;
  for (const std::wstring& line : Lines(ReadUtf8(AppModesPath()))) {
    if (line.empty() || line.substr(0, line.find(L'\t')) == exe) continue;
    out += line + L"\n";
  }
  out += exe + (chinese ? L"\tzh\n" : L"\ten\n");
  WriteUtf8(AppModesPath(), out, false);
}

// ---- backup

static const wchar_t* const kDataFiles[] = {L"settings.ini", L"user_words.tsv", L"picks.tsv",    L"last_choice.tsv",
                                            L"user.tsv",     L"quick_text.tsv", L"app_modes.tsv"};

static bool Exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

bool HasUserData(const std::wstring& folder) {
  for (const wchar_t* f : kDataFiles)
    if (Exists(folder + L"\\" + f)) return true;
  return false;
}

int ExportUserData(const std::wstring& folder, std::wstring* error) {
  error->clear();
  SYSTEMTIME st;
  GetLocalTime(&st);
  wchar_t name[64];
  swprintf_s(name, L"\\Zhuin \x5099\x4EFD %04u-%02u-%02u", st.wYear, st.wMonth, st.wDay);  // 備份
  std::wstring dest = folder + name;
  for (int i = 2; Exists(dest); ++i) dest = folder + name + L" (" + std::to_wstring(i) + L")";
  if (!CreateDirectoryW(dest.c_str(), nullptr)) {
    *error = L"\x7121\x6CD5\x5EFA\x7ACB\x8CC7\x6599\x593E\xFF1A" + dest;  // 無法建立資料夾：
    return -1;
  }
  const std::wstring src = UserDataDir();
  int n = 0;
  for (const wchar_t* f : kDataFiles) {
    const std::wstring from = src + L"\\" + f;
    if (!Exists(from)) continue;
    if (CopyFileW(from.c_str(), (dest + L"\\" + f).c_str(), FALSE)) ++n;
    else *error = std::wstring(L"\x7121\x6CD5\x8907\x88FD ") + f;  // 無法複製
  }
  if (!error->empty()) return -1;
  *error = dest;
  return n;
}

int ImportUserData(const std::wstring& folder, std::wstring* error) {
  error->clear();
  const std::wstring dir = UserDataDir();
  // Keep what is there now.
  const std::wstring keep = dir + L"\\before-import";
  CreateDirectoryW(keep.c_str(), nullptr);
  for (const wchar_t* f : kDataFiles) {
    const std::wstring p = dir + L"\\" + f;
    if (Exists(p)) CopyFileW(p.c_str(), (keep + L"\\" + f).c_str(), FALSE);
  }
  const ZhuinSettings before = LoadSettings();
  int n = 0;
  for (const wchar_t* f : kDataFiles) {
    const std::wstring from = folder + L"\\" + f;
    const std::wstring dst = dir + L"\\" + f;
    if (!Exists(from)) {
      if (Exists(dst)) DeleteFileW(dst.c_str());  // remove stale local files absent from backup
      continue;
    }
    if (CopyFileW(from.c_str(), dst.c_str(), FALSE)) ++n;
    else *error = std::wstring(L"\x7121\x6CD5\x8907\x88FD ") + f;
  }
  // Counters belong to this computer; bump the reload counter so every program re-reads the files.
  ZhuinSettings s = LoadSettings();
  s.resetPicks = before.resetPicks;
  s.resetSentences = before.resetSentences;
  s.reloadLearning = before.reloadLearning + 1;
  SaveSettings(s);
  return n;
}

// Text in UTF-8 (with or without BOM), UTF-16 LE/BE (with BOM), or else Big5 (code page 950).
static std::wstring ReadAnyText(const std::wstring& path) {
  HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return L"";
  std::string b;
  char buf[65536];
  DWORD n = 0;
  while (ReadFile(h, buf, sizeof(buf), &n, nullptr) && n > 0 && b.size() < (64u << 20)) b.append(buf, n);
  CloseHandle(h);
  if (b.size() >= 2 && (unsigned char)b[0] == 0xFF && (unsigned char)b[1] == 0xFE) {
    std::wstring w((b.size() - 2) / 2, L'\0');
    memcpy(&w[0], b.data() + 2, w.size() * 2);
    return w;
  }
  if (b.size() >= 2 && (unsigned char)b[0] == 0xFE && (unsigned char)b[1] == 0xFF) {
    std::wstring w((b.size() - 2) / 2, L'\0');
    for (size_t i = 0; i < w.size(); ++i)
      w[i] = static_cast<wchar_t>(((unsigned char)b[2 + 2 * i] << 8) | (unsigned char)b[3 + 2 * i]);
    return w;
  }
  if (b.size() >= 3 && b.compare(0, 3, "\xEF\xBB\xBF") == 0) b.erase(0, 3);
  UINT cp = CP_UTF8;
  int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, b.data(), static_cast<int>(b.size()), nullptr, 0);
  if (len == 0 && !b.empty()) {
    cp = 950;
    len = MultiByteToWideChar(cp, 0, b.data(), static_cast<int>(b.size()), nullptr, 0);
  }
  std::wstring out(static_cast<size_t>(len), L'\0');
  if (len > 0) MultiByteToWideChar(cp, 0, b.data(), static_cast<int>(b.size()), &out[0], len);
  return out;
}

bool ImportWordList(const std::wstring& file, int* added, int* skipped, std::wstring* error) {
  *added = *skipped = 0;
  const std::wstring text = ReadAnyText(file);
  if (text.empty()) {
    *error = L"\x6A94\x6848\x662F\x7A7A\x7684\x6216\x7121\x6CD5\x8B80\x53D6\x3002";  // 檔案是空的或無法讀取。
    return false;
  }
  std::set<std::wstring> have;
  for (const UserWord& w : LoadUserWords()) have.insert(w.word);
  std::wstring out;
  for (std::wstring line : Lines(text)) {
    line = Trim(line);
    if (line.empty() || line[0] == L'#') continue;
    size_t cut = line.find_first_of(L"\t,\xFF0C ");
    std::wstring word = Trim(line.substr(0, cut)), typed = cut == std::wstring::npos ? L"" : Trim(line.substr(cut + 1));
    // "word<TAB>reading<TAB>weight": keep only the reading.
    if (line[cut == std::wstring::npos ? 0 : cut] == L'\t') typed = Trim(typed.substr(0, typed.find(L'\t')));
    if (word.empty() || word.size() > 16 || word.find(L'#') != std::wstring::npos || have.count(word)) {
      ++*skipped;
      continue;
    }
    std::wstring reading, err;
    if (!NormalizeReading(word, typed, &reading, &err)) reading.clear();  // let the IME derive it
    have.insert(word);
    out += word;
    if (!reading.empty()) out += L"\t" + reading;
    out += L"\n";
    ++*added;
  }
  if (*added == 0) return true;
  EnsureUserWordsFile();
  if (FileNeedsLeadingNewline(UserWordsPath())) out = L"\n" + out;
  if (!WriteUtf8(UserWordsPath(), out, true)) {
    *error = L"\x7121\x6CD5\x5BEB\x5165 user_words.tsv\x3002";
    *added = 0;
    return false;
  }
  return true;
}
