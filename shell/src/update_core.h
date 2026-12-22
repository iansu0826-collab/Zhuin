#pragma once
#include <windows.h>
#include <map>
#include <string>
#include <vector>

// Online updates: everything that needs no network (settings, state, the signed update
// information, when a check is due, the scheduled tasks). Shared by zhuin_update.exe, which is the
// only program that goes online, and the settings program, which starts it and shows its state.
// The input method itself uses none of this.

enum UpdateMode { kUpdateOff = 0, kUpdateCheck = 1, kUpdateDownload = 2, kUpdateSilent = 3 };

// The user's choice: %APPDATA%\Zhuin\update.ini. Not part of settings.ini, which older versions
// still running rewrite without the keys they do not know, nor of the backup: agreeing to go
// online is not carried over to another computer.
struct UpdatePrefs {
  int mode = kUpdateOff;
  int days = 7;         // between checks, 1-90
  bool custom = false;  // "自訂" chosen: show the slider even at 1, 7, 14 or 30 days
  bool asked = false;   // the one-time question was answered
};
UpdatePrefs LoadUpdatePrefs();
bool SaveUpdatePrefs(const UpdatePrefs& p);

// What zhuin_update.exe did last: %LOCALAPPDATA%\Zhuin\update_state.ini for the user's part, and
// Program Files\Zhuin\update\status.ini for the silent installation (written by SYSTEM only).
struct UpdateState {
  long long lastCheck = 0;    // last successful check (Unix time)
  long long lastAttempt = 0;  // last check, successful or not
  std::wstring latest;        // newest version offered, "" if none is newer
  std::wstring notes;         // its summary, one line per item
  std::wstring phase;         // "", checking, downloading, ready, installing, installed
  std::wstring error;         // "" or a code, see UpdateErrorText
  int percent = 0;            // while downloading
  std::wstring notified;      // version (and event) already announced
  bool pending = false;       // `latest` still has to be downloaded or installed automatically
  long long installedAt = 0;  // status.ini: when `installed` was put in place
  std::wstring installed;     // status.ini: version installed silently
  int failures = 0;           // status.ini: failed installations of `latest`
};
UpdateState LoadUpdateState(const std::wstring& path);
bool SaveUpdateState(const std::wstring& path, const UpdateState& s);
std::wstring UserStatePath();
std::wstring SilentStatePath();  // "" if not installed under Program Files
std::wstring UpdateErrorText(const std::wstring& code);

// Four-part versions (FILEVERSION in zhuin.rc): a rebuilt release differs in the last part only.
struct Version4 {
  int v[4] = {};
  bool operator==(const Version4& o) const;
  bool operator<(const Version4& o) const;
  std::wstring Text() const;         // 0.23.0.1
  std::wstring ProductText() const;  // 0.23.0 (the MSI's version and the release tag)
  std::wstring Shown() const;        // 0.23.0, or 0.23.0.1 for a rebuild
};
bool ParseVersion(const std::string& s, Version4* out);  // exactly four numbers of 0-65535
bool ParseVersion(const std::wstring& s, Version4* out);
bool FileVersion(const std::wstring& path, Version4* out);
// The registered input method's version, else this program's.
Version4 InstalledVersion4();

// zhuin-update.txt, only ever used after its signature was checked.
struct UpdateManifest {
  Version4 version;
  std::string file;    // Zhuin-0.23.0.msi
  unsigned long long size = 0;
  std::string sha256;  // lower-case hex
  int key = 0;
  std::wstring notes;
};
constexpr size_t kMaxManifestBytes = 64 * 1024;
bool ParseManifest(const std::string& bytes, UpdateManifest* out);
// ECDSA P-256 over SHA-256 of `bytes`; `signature` is r || s (64 bytes), `xyHex` a key of update_keys.h.
bool VerifySignature(const std::string& bytes, const std::string& signature, const std::string& xyHex);
// Signature by the key the manifest names, then its contents. "" or an error code.
std::wstring CheckManifest(const std::string& bytes, const std::string& signature, UpdateManifest* out);
std::string Sha256OfFile(HANDLE file);  // from the start; "" on failure

// Is a check due now? Failed checks wait a day; `pending` work is retried at the next run.
bool UpdateDue(const UpdatePrefs& p, const UpdateState& s, long long now);
long long UnixNow();
// Installed silently since Windows started: programs may still use the version before.
bool RestartPending(const UpdateState& silent, long long now, unsigned long long upMs);

// An administrator agreed to silent installation (HKLM\Software\Zhuin\Update, AllowSilent).
bool SilentAllowed();
bool SetSilentAllowed(bool on);  // needs elevation

std::wstring ProgramDir();          // folder of this program, without the last separator
std::wstring ProtectedUpdateDir();  // Program Files\Zhuin\update, "" if this program is not installed there
std::wstring LocalUpdateDir();      // %LOCALAPPDATA%\Zhuin\updates (created)
bool UpdateBusy();                  // zhuin_update.exe is at work for this user
extern const wchar_t* const kUpdateMutex;
extern const wchar_t* const kUpdateRepo;  // https://github.com/<owner>/<name>

// Scheduled tasks, as Task Scheduler XML.
extern const wchar_t* const kTaskFolder;       // \Zhuin
extern const wchar_t* const kCheckTask;        // Update check: as the signed-in user
extern const wchar_t* const kInstallTask;      // Update install: as SYSTEM, started on demand
extern const wchar_t* const kInstallTaskSddl;  // administrators change it, signed-in users may only start it
std::wstring CheckTaskXml(const std::wstring& exe);
std::wstring InstallTaskXml(const std::wstring& exe);

std::string ToUtf8(const std::wstring& s);
std::wstring FromUtf8(const std::string& s);
// "key=value" lines; false on a line without "=" or a repeated key (except `note`, joined by line breaks).
bool ParseKeyValues(const std::string& text, std::map<std::string, std::string>* out);
bool ReadSmallFile(const std::wstring& path, size_t max, std::string* out);
bool WriteFileAtomic(const std::wstring& path, const std::string& data);
