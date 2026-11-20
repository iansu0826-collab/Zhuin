// zhuin_settings.exe: a small settings dialog. Writes %APPDATA%\Zhuin\settings.ini;
// the IME picks the changes up when the focus changes.
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <msi.h>
#include <algorithm>
#include <string>
#include "settings.h"

#ifdef _MSC_VER
#pragma comment(linker, \
    "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' " \
    "processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#endif

namespace {

enum Id {
  kKeys = 101, kPerPage, kFont, kCommitPunct, kChinesePunct, kStartChinese, kStartFull, kStartFullEn, kLearn, kEmoji, kMixed, kWords, kFolder, kAddKeyboard, kDefault, kUninstall, kOk, kCancel,
  kLayout, kTheme, kReading, kGroups, kMarkers, kZoom, kAssoc, kNumbers, kLightTone
};

HFONT g_font = nullptr;
HWND g_keys, g_perPage, g_fontSize, g_commitPunct, g_chinesePunct, g_startChinese, g_startFull, g_startFullEn, g_learn, g_emoji, g_mixed;
HWND g_layout, g_theme, g_reading, g_groups, g_markers, g_zoom, g_assoc, g_numbers, g_lightTone;
int g_dpi = 96;

int S(int v) { return MulDiv(v, g_dpi, 96); }

HWND Add(HWND parent, const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id = 0) {
  HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), parent,
                           reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
  SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
  return c;
}

void Fill(HWND combo, std::initializer_list<const wchar_t*> items, const std::wstring& select) {
  int sel = 0, i = 0;
  for (const wchar_t* it : items) {
    SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(it));
    if (select == it) sel = i;
    ++i;
  }
  SendMessageW(combo, CB_SETCURSEL, sel, 0);
}

// The TSF profile as Windows' keyboard-list functions name it: language:{CLSID}{profile}.
const wchar_t kProfile[] = L"0404:{6365A6CA-0250-43D3-9E36-62347A588B14}{E142AC08-0AB5-47D3-A1E5-B3628A7EA897}";

// InstallLayoutOrTip / SetDefaultLayoutOrTip from input.dll (documented, but not in the SDK headers).
bool CallInputDll(const char* name, DWORD flags) {
  HMODULE m = LoadLibraryExW(L"input.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!m) return false;
  using Fn = BOOL(WINAPI*)(LPCWSTR, DWORD);
  auto fn = reinterpret_cast<Fn>(GetProcAddress(m, name));
  bool ok = fn && fn(kProfile, flags);
  FreeLibrary(m);
  return ok;
}
constexpr DWORD kIlotUninstall = 0x1;  // ILOT_UNINSTALL

// Add Zhuin to this user's keyboard list (Settings > Time & language > Language & region).
bool AddToKeyboards() { return CallInputDll("InstallLayoutOrTip", 0); }
bool RemoveFromKeyboards() { return CallInputDll("InstallLayoutOrTip", kIlotUninstall); }
// Make Zhuin the default input method (the "override for default input method" setting).
bool MakeDefault() { return AddToKeyboards() && CallInputDll("SetDefaultLayoutOrTip", 0); }

// Uninstalls the MSI package (found by its UpgradeCode) after asking. Learned words in
// %APPDATA%\Zhuin are left in place.
void Uninstall(HWND hwnd) {
  wchar_t code[39] = {};
  if (MsiEnumRelatedProductsW(L"{6E0F4B52-9D1A-4C37-8A55-2B7C1D9E4F10}", 0, 0, code) != ERROR_SUCCESS) {
    MessageBoxW(hwnd, L"找不到透過 MSI 安裝的 Zhuin。\n\n若是用 install.ps1 安裝，請改執行 uninstall.ps1。",
                L"解除安裝 Zhuin", MB_ICONINFORMATION | MB_OK);
    return;
  }
  if (MessageBoxW(hwnd, L"確定要解除安裝 Zhuin 注音輸入法嗎？\n\n使用者資料（自訂詞彙、學習紀錄）會保留在 %APPDATA%\\Zhuin，"
                        L"重新安裝後可繼續使用。",
                  L"解除安裝 Zhuin", MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2) != IDYES)
    return;
  std::wstring args = std::wstring(L"/x ") + code;
  if (reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd, L"open", L"msiexec.exe", args.c_str(), nullptr, SW_SHOWNORMAL)) <= 32) {
    MessageBoxW(hwnd, L"無法啟動 Windows Installer。", L"解除安裝 Zhuin", MB_ICONERROR | MB_OK);
    return;
  }
  // Close so this program's files are not in use while they are removed.
  DestroyWindow(hwnd);
}

std::wstring ComboText(HWND combo) {
  int i = static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
  if (i < 0) return L"";
  wchar_t buf[64] = {};
  SendMessageW(combo, CB_GETLBTEXT, i, reinterpret_cast<LPARAM>(buf));
  return buf;
}

void Load() {
  ZhuinSettings s = LoadSettings();
  Fill(g_keys, {L"123456789", L"1234567890", L"asdfghjkl"}, s.selectKeys);
  Fill(g_perPage, {L"3", L"4", L"5", L"6", L"7", L"8", L"9", L"10"}, std::to_wstring(s.perPage));
  Fill(g_fontSize, {L"12", L"14", L"16", L"18", L"20", L"24", L"28"}, std::to_wstring(s.fontSize));
  SendMessageW(g_commitPunct, BM_SETCHECK, s.commitOnPunct ? BST_CHECKED : BST_UNCHECKED, 0);
  SendMessageW(g_chinesePunct, BM_SETCHECK, s.chinesePunct ? BST_CHECKED : BST_UNCHECKED, 0);
  SendMessageW(g_startChinese, BM_SETCHECK, s.startChinese ? BST_CHECKED : BST_UNCHECKED, 0);
  SendMessageW(g_startFull, BM_SETCHECK, s.startFullWidth ? BST_CHECKED : BST_UNCHECKED, 0);
  SendMessageW(g_startFullEn, BM_SETCHECK, s.startFullWidthEnglish ? BST_CHECKED : BST_UNCHECKED, 0);
  SendMessageW(g_learn, BM_SETCHECK, s.learn ? BST_CHECKED : BST_UNCHECKED, 0);
  SendMessageW(g_emoji, BM_SETCHECK, s.emoji ? BST_CHECKED : BST_UNCHECKED, 0);
  SendMessageW(g_mixed, BM_SETCHECK, s.mixedEnglish ? BST_CHECKED : BST_UNCHECKED, 0);
  SendMessageW(g_layout, CB_SETCURSEL, s.layout, 0);
  SendMessageW(g_theme, CB_SETCURSEL, s.theme, 0);
  auto check = [](HWND h, bool on) { SendMessageW(h, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0); };
  check(g_reading, s.showReading);
  check(g_groups, s.groups);
  check(g_markers, s.markers);
  check(g_zoom, s.zoom);
  check(g_assoc, s.assoc);
  check(g_numbers, s.numbers);
  check(g_lightTone, s.lightTone);
}

bool Save(HWND hwnd) {
  ZhuinSettings s;
  s.selectKeys = ComboText(g_keys);
  s.perPage = _wtoi(ComboText(g_perPage).c_str());
  s.fontSize = _wtoi(ComboText(g_fontSize).c_str());
  s.commitOnPunct = SendMessageW(g_commitPunct, BM_GETCHECK, 0, 0) == BST_CHECKED;
  s.chinesePunct = SendMessageW(g_chinesePunct, BM_GETCHECK, 0, 0) == BST_CHECKED;
  s.startChinese = SendMessageW(g_startChinese, BM_GETCHECK, 0, 0) == BST_CHECKED;
  s.startFullWidth = SendMessageW(g_startFull, BM_GETCHECK, 0, 0) == BST_CHECKED;
  s.startFullWidthEnglish = SendMessageW(g_startFullEn, BM_GETCHECK, 0, 0) == BST_CHECKED;
  s.learn = SendMessageW(g_learn, BM_GETCHECK, 0, 0) == BST_CHECKED;
  s.emoji = SendMessageW(g_emoji, BM_GETCHECK, 0, 0) == BST_CHECKED;
  s.mixedEnglish = SendMessageW(g_mixed, BM_GETCHECK, 0, 0) == BST_CHECKED;
  auto checked = [](HWND h) { return SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED; };
  s.layout = static_cast<int>(SendMessageW(g_layout, CB_GETCURSEL, 0, 0)) == 1 ? 1 : 0;
  s.theme = std::max(0, static_cast<int>(SendMessageW(g_theme, CB_GETCURSEL, 0, 0)));
  s.showReading = checked(g_reading);
  s.groups = checked(g_groups);
  s.markers = checked(g_markers);
  s.zoom = checked(g_zoom);
  s.assoc = checked(g_assoc);
  s.numbers = checked(g_numbers);
  s.lightTone = checked(g_lightTone);
  if (s.perPage > static_cast<int>(s.selectKeys.size())) s.perPage = static_cast<int>(s.selectKeys.size());
  if (!SaveSettings(s)) {
    MessageBoxW(hwnd, L"無法寫入設定檔。", L"Zhuin", MB_ICONERROR);  // 無法寫入設定檔。
    return false;
  }
  return true;
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_CREATE: {
      NONCLIENTMETRICSW ncm = {sizeof(ncm)};
      SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
      g_font = CreateFontIndirectW(&ncm.lfMessageFont);

      Add(hwnd, L"STATIC", L"選字鍵：", 0, 16, 20, 130, 20);              // 選字鍵：
      g_keys = Add(hwnd, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 160, 16, 200, 200, kKeys);
      Add(hwnd, L"STATIC", L"每頁候選字數：", 0, 16, 56, 130, 20);  // 每頁候選字數：
      g_perPage = Add(hwnd, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 160, 52, 200, 200, kPerPage);
      Add(hwnd, L"STATIC", L"候選字字型大小：", 0, 16, 92, 130, 20);  // 候選字字型大小：
      g_fontSize = Add(hwnd, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 160, 88, 200, 200, kFont);

      g_commitPunct = Add(hwnd, L"BUTTON", L"輸入標點時一併送出組字",  // 輸入標點時一併送出組字
                          BS_AUTOCHECKBOX | WS_TABSTOP, 16, 130, 344, 22, kCommitPunct);
      g_chinesePunct = Add(hwnd, L"BUTTON", L"使用中文標點 (Ctrl＋符號鍵)",  // 使用中文標點
                           BS_AUTOCHECKBOX | WS_TABSTOP, 16, 158, 344, 22, kChinesePunct);
      g_startChinese = Add(hwnd, L"BUTTON", L"預設為中文模式",  // 預設為中文模式
                           BS_AUTOCHECKBOX | WS_TABSTOP, 16, 186, 344, 22, kStartChinese);
      g_startFull = Add(hwnd, L"BUTTON", L"中文模式預設全形 (Shift+空白 切換)", BS_AUTOCHECKBOX | WS_TABSTOP, 16, 214, 344, 22, kStartFull);
      g_startFullEn = Add(hwnd, L"BUTTON", L"英數模式預設全形", BS_AUTOCHECKBOX | WS_TABSTOP, 16, 242, 344, 22, kStartFullEn);
      g_learn = Add(hwnd, L"BUTTON", L"根據選字自動調整候選順序", BS_AUTOCHECKBOX | WS_TABSTOP, 16, 270, 344, 22, kLearn);
      g_emoji = Add(hwnd, L"BUTTON", L"候選字顯示 Emoji", BS_AUTOCHECKBOX | WS_TABSTOP, 16, 298, 344, 22, kEmoji);
      g_mixed = Add(hwnd, L"BUTTON", L"中英混打（自動判斷英文）", BS_AUTOCHECKBOX | WS_TABSTOP, 16, 326, 344, 22, kMixed);

      Add(hwnd, L"BUTTON", L"編輯自訂詞彙…", BS_PUSHBUTTON | WS_TABSTOP, 16, 364, 168, 28, kWords);  // 編輯自訂詞彙…
      Add(hwnd, L"BUTTON", L"開啟使用者資料夾", BS_PUSHBUTTON | WS_TABSTOP, 192, 364, 168, 28, kFolder);  // 開啟使用者資料夾
      Add(hwnd, L"BUTTON", L"加入鍵盤清單", BS_PUSHBUTTON | WS_TABSTOP, 16, 400, 168, 28, kAddKeyboard);
      Add(hwnd, L"BUTTON", L"設為預設輸入法", BS_PUSHBUTTON | WS_TABSTOP, 192, 400, 168, 28, kDefault);
      Add(hwnd, L"STATIC", L"設定會在切換視窗後生效。", 0, 16, 442, 344, 20);  // 設定會在切換視窗後生效。

      Add(hwnd, L"BUTTON", L"解除安裝 Zhuin…", BS_PUSHBUTTON | WS_TABSTOP, 16, 476, 136, 28, kUninstall);
      // Right column: the candidate window and smart input.
      Add(hwnd, L"BUTTON", L"候選字視窗", BS_GROUPBOX, 384, 8, 352, 268);
      Add(hwnd, L"STATIC", L"排列方式：", 0, 400, 36, 110, 20);
      g_layout = Add(hwnd, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 520, 32, 200, 200, kLayout);
      SendMessageW(g_layout, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"直式（一列一個）"));
      SendMessageW(g_layout, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"橫式（排成一列）"));
      Add(hwnd, L"STATIC", L"外觀：", 0, 400, 72, 110, 20);
      g_theme = Add(hwnd, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 520, 68, 200, 200, kTheme);
      for (const wchar_t* t : {L"跟隨 Windows", L"淺色", L"深色"})
        SendMessageW(g_theme, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(t));
      g_reading = Add(hwnd, L"BUTTON", L"上方顯示讀音（例如 ㄍㄜˋ）", BS_AUTOCHECKBOX | WS_TABSTOP, 400, 108, 320, 22, kReading);
      g_groups = Add(hwnd, L"BUTTON", L"詞、單字、Emoji、英數之間加分隔線", BS_AUTOCHECKBOX | WS_TABSTOP, 400, 136, 320, 22, kGroups);
      g_markers = Add(hwnd, L"BUTTON", L"標示自訂詞與選過的詞", BS_AUTOCHECKBOX | WS_TABSTOP, 400, 164, 320, 22, kMarkers);
      g_zoom = Add(hwnd, L"BUTTON", L"滑鼠停在候選字上時放大顯示", BS_AUTOCHECKBOX | WS_TABSTOP, 400, 192, 320, 22, kZoom);
      Add(hwnd, L"STATIC", L"候選清單按 Tab 可展開成表格。", 0, 400, 224, 320, 20);
      Add(hwnd, L"STATIC", L"右鍵點候選字：選用／加入自訂詞／清除學習／複製。", 0, 400, 246, 330, 20);

      Add(hwnd, L"BUTTON", L"智慧輸入", BS_GROUPBOX, 384, 288, 352, 120);
      g_assoc = Add(hwnd, L"BUTTON", L"聯想詞：送出後列出常接的詞（Shift＋選字鍵）", BS_AUTOCHECKBOX | WS_TABSTOP, 400, 312, 330, 22, kAssoc);
      g_numbers = Add(hwnd, L"BUTTON", L"數字鍵自動判斷（2025、3、5＋Enter 輸出數字）", BS_AUTOCHECKBOX | WS_TABSTOP, 400, 340, 330, 22, kNumbers);
      g_lightTone = Add(hwnd, L"BUTTON", L"輕聲字可用本調輸入（這個 ＝ ㄓㄜˋ ㄍㄜˋ）", BS_AUTOCHECKBOX | WS_TABSTOP, 400, 368, 330, 22, kLightTone);

      Add(hwnd, L"BUTTON", L"確定", BS_DEFPUSHBUTTON | WS_TABSTOP, 560, 476, 80, 28, kOk);      // 確定
      Add(hwnd, L"BUTTON", L"取消", BS_PUSHBUTTON | WS_TABSTOP, 652, 476, 80, 28, kCancel);  // 取消
      Load();
      return 0;
    }
    case WM_COMMAND:
      switch (LOWORD(wp)) {
        case kWords: OpenUserWordsFile(); return 0;
        case kFolder: OpenUserDataFolder(); return 0;
        case kUninstall: Uninstall(hwnd); return 0;
        case kAddKeyboard:
          if (AddToKeyboards())
            MessageBoxW(hwnd, L"已把「注音 (Zhuin)」加入中文（臺灣）的鍵盤清單，可以用 Win+Space 切換。",
                        L"Zhuin", MB_ICONINFORMATION | MB_OK);
          else
            MessageBoxW(hwnd, L"無法加入鍵盤清單。請到「設定 > 時間與語言 > 語言與地區 > 中文（臺灣）> 鍵盤」手動新增。",
                        L"Zhuin", MB_ICONWARNING | MB_OK);
          return 0;
        case kDefault:
          if (MakeDefault())
            MessageBoxW(hwnd, L"已把「注音 (Zhuin)」設為預設輸入法。\n\n之後開啟的視窗會預設使用 Zhuin；"
                              L"要改回來，到「設定 > 時間與語言 > 輸入 > 進階鍵盤設定 > 覆寫預設輸入法」。",
                        L"Zhuin", MB_ICONINFORMATION | MB_OK);
          else
            MessageBoxW(hwnd, L"無法設為預設輸入法。請到「設定 > 時間與語言 > 輸入 > 進階鍵盤設定 > 覆寫預設輸入法」選擇 Zhuin。",
                        L"Zhuin", MB_ICONWARNING | MB_OK);
          return 0;
        case kOk:
          if (Save(hwnd)) DestroyWindow(hwnd);
          return 0;
        case kCancel:
        case IDCANCEL: DestroyWindow(hwnd); return 0;
      }
      break;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmd, int show) {
  // Used by the installer (no window): /enable adds Zhuin to the keyboard list, /disable removes
  // it, /default also makes it the default input method.
  if (cmd && wcsstr(cmd, L"/enable")) return AddToKeyboards() ? 0 : 1;
  if (cmd && wcsstr(cmd, L"/disable")) return RemoveFromKeyboards() ? 0 : 1;
  if (cmd && wcsstr(cmd, L"/default")) return MakeDefault() ? 0 : 1;
  SetProcessDPIAware();
  HDC dc = GetDC(nullptr);
  g_dpi = GetDeviceCaps(dc, LOGPIXELSX);
  ReleaseDC(nullptr, dc);
  INITCOMMONCONTROLSEX icc = {sizeof(icc), ICC_STANDARD_CLASSES};
  InitCommonControlsEx(&icc);

  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = WndProc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
  wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
  wc.lpszClassName = L"ZhuinSettings";
  RegisterClassExW(&wc);

  RECT r = {0, 0, S(752), S(520)};
  DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
  AdjustWindowRect(&r, style, FALSE);
  HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Zhuin 注音輸入法 設定", style, CW_USEDEFAULT,
                              CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
  if (!hwnd) return 1;
  ShowWindow(hwnd, show);
  UpdateWindow(hwnd);

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    if (!IsDialogMessageW(hwnd, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }
  return static_cast<int>(msg.wParam);
}
