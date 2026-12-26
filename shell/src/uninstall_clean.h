#pragma once
#include <windows.h>
#include <string>

// Shared uninstallation and cleanup routines for zhuin_settings.exe, zhuin_tip.dll MSI custom
// actions, and unit tests. Static CRT only, no network imports.

inline constexpr wchar_t kZhuinClsidStr[] = L"{6365A6CA-0250-43D3-9E36-62347A588B14}";
inline constexpr wchar_t kZhuinProfileGuidStr[] = L"{E142AC08-0AB5-47D3-A1E5-B3628A7EA897}";
inline constexpr wchar_t kZhuinTipSpec[] =
    L"0404:{6365A6CA-0250-43D3-9E36-62347A588B14}{E142AC08-0AB5-47D3-A1E5-B3628A7EA897}";

// Drops a trailing "\." (as passed from MSI formatted paths) and trailing slashes.
std::wstring NoTrailingSlash(std::wstring p);

// True only when `path` is a non-reparse directory whose leaf name is "Zhuin" (case-insensitive).
bool IsValidZhuinDir(const std::wstring& path);

// Permanently deletes `path` (file or directory tree) immediately without following any symlink or
// junction (links themselves are removed). Clears read-only/system/hidden attributes first.
// Returns true when `path` no longer exists on disk.
bool DeleteTreeNow(const std::wstring& path);

// Deletes `path` (file or directory tree) without following reparse points; any file or directory
// currently locked by running processes is renamed `.old<ticks>` and scheduled for kernel removal
// at the next restart via MOVEFILE_DELAY_UNTIL_REBOOT (bottom-up so parent folders delete too).
void RetirePath(const std::wstring& path, bool dir);

// Moves every version folder under `installDir` (which must end in `\Zhuin`) except `keepDir` and
// a plain `update` folder out of the way. Used during upgrades.
int RetireOldVersions(std::wstring installDir, std::wstring keepDir);

// Deletes a registry subkey tree under `root\parentPath\leafName` using the specified WOW64 view
// (`KEY_WOW64_64KEY`, `KEY_WOW64_32KEY`, or `0`). Succeeds if the key is already absent.
bool DeleteRegTreeView(HKEY root, const wchar_t* parentPath, const wchar_t* leafName, REGSAM wow64Flag = 0);

// Quits `zhuin_keyboard.exe` cleanly (without saving settings) and terminates any remaining
// `zhuin_keyboard.exe` or current-user `zhuin_update.exe` running from a `\Zhuin\` install folder.
void StopZhuinProcesses();

// Removes Zhuin from the user's keyboard list (when `callInputDll` is true) and clears any
// `InputMethodOverride` pointing to Zhuin under `userRoot`. When `purgeCtfCache` is true, also
// removes all per-user TSF session, assembly, sort-order, backup, and `Software\Zhuin` entries.
void ClearUserImeRegistry(bool purgeCtfCache, HKEY userRoot = HKEY_CURRENT_USER, bool callInputDll = true);

// Permanently deletes `%APPDATA%\Zhuin`, `%LOCALAPPDATA%\Zhuin`, `%TEMP%\zhuin-trace.log`,
// sandboxed `%LOCALAPPDATA%\Packages\*\AC\Temp\zhuin-trace.log`, and all per-user Zhuin registry state.
void PurgeCurrentUserData();

// Removes all machine-wide Zhuin registry trees (64-bit and 32-bit views of `Software\Zhuin`,
// `Software\Classes\CLSID\{6365A6CA-...}`, `Software\Microsoft\CTF\TIP\{6365A6CA-...}`, and
// `Software\Microsoft\Windows\CurrentVersion\Uninstall\Zhuin`) and retires `installFolder`.
void CleanMachineResidue(std::wstring installFolder);
