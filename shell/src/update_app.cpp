// zhuin_update.exe: the only part of Zhuin that goes online, and only as chosen in
// "Zhuin 設定 > 軟體更新" (off by default) or when the user presses a button there.
//
//   /scheduled         the "Update check" task, as the signed-in user: check when due, then download
//                      or start the "Update install" task, and notify
//   /check-now         the settings program's button
//   /install           download if needed, then run the installer with its pages (asks for elevation)
//   /service-install   the "Update install" task, as SYSTEM: check, download, verify and install by
//                      itself, trusting nothing an ordinary user can write
//   /allow-silent on|off, /register-tasks, /unregister-tasks   elevated helpers
#include "update_core.h"
#include "update_net.h"
#include <algorithm>
#include <comdef.h>
#include <shellapi.h>
#include <taskschd.h>

namespace {

constexpr unsigned long long kInstallSpace = 1'200'000'000ULL;  // both versions side by side, and room to work
constexpr int kMaxFailures = 3;  // silent installations of one version before leaving it to the user

#ifdef ZHUIN_UPDATE_TEST
std::wstring Env(const wchar_t* name) {
  wchar_t buf[1024];
  const DWORD n = GetEnvironmentVariableW(name, buf, 1024);
  return n > 0 && n < 1024 ? std::wstring(buf, n) : std::wstring();
}
#endif

struct ComInit {
  HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  ~ComInit() {
    if (SUCCEEDED(hr)) CoUninitialize();
  }
};

template <class T>
struct Com {
  T* p = nullptr;
  Com() = default;
  Com(const Com&) = delete;
  Com& operator=(const Com&) = delete;
  ~Com() {
    if (p) p->Release();
  }
  T** operator&() { return &p; }
  T* operator->() const { return p; }
  explicit operator bool() const { return p != nullptr; }
};

std::wstring Quoted(const std::wstring& s) { return L"\"" + s + L"\""; }

std::wstring System32(const wchar_t* name) {
  wchar_t sys[MAX_PATH] = {};
  GetSystemDirectoryW(sys, MAX_PATH);
  return std::wstring(sys) + L"\\" + name;
}

bool RunningAsSystem() {
  BYTE buf[256], sid[SECURITY_MAX_SID_SIZE];
  DWORD n = 0, sidSize = sizeof(sid);
  return GetTokenInformation(GetCurrentProcessToken(), TokenUser, buf, sizeof(buf), &n) &&
         CreateWellKnownSid(WinLocalSystemSid, nullptr, sid, &sidSize) && EqualSid(reinterpret_cast<TOKEN_USER*>(buf)->User.Sid, sid);
}

bool OnBattery() {
  SYSTEM_POWER_STATUS s = {};
  return GetSystemPowerStatus(&s) && s.ACLineStatus == 0;
}

bool EnoughSpace(const std::wstring& dir, unsigned long long download) {
  unsigned long long need = download + kInstallSpace;
#ifdef ZHUIN_UPDATE_TEST
  if (const std::wstring v = Env(L"ZHUIN_TEST_SPACE"); !v.empty()) need = _wcstoui64(v.c_str(), nullptr, 10);
#endif
  ULARGE_INTEGER avail = {};
  return !GetDiskFreeSpaceExW(dir.c_str(), &avail, nullptr, nullptr) || avail.QuadPart >= need;
}

// ---- finding and downloading

// The newest signed release. "" with *found = false when none is newer than what is installed, or
// the latest release has no update information (yet): it is offered once it has been signed.
std::wstring FindUpdate(UpdateManifest* m, bool* found, std::string* raw, std::string* sig) {
  *found = false;
  int status = 0;
  const std::wstring base = UpdateBaseUrl() + L"/latest/download/zhuin-update";
  if (!HttpGet(base + L".txt", kMaxManifestBytes, raw, &status)) return L"net";
  if (status == 404) return L"";
  if (status != 200) return L"net";
  if (!HttpGet(base + L".sig", 1024, sig, &status)) return L"net";
  if (status == 404) return L"";
  if (status != 200) return L"net";
  const std::wstring error = CheckManifest(*raw, *sig, m);
  if (!error.empty()) return error;
  *found = InstalledVersion4() < m->version;  // never the same one again, never an older one
  return L"";
}

// Opens a downloaded file so that nobody can change or replace it while it is open, and checks it.
HANDLE OpenVerified(const std::wstring& path, const UpdateManifest& m) {
  HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
  if (h == INVALID_HANDLE_VALUE) return h;
  LARGE_INTEGER size = {};
  if (!GetFileSizeEx(h, &size) || static_cast<unsigned long long>(size.QuadPart) != m.size || Sha256OfFile(h) != m.sha256) {
    CloseHandle(h);
    return INVALID_HANDLE_VALUE;
  }
  return h;
}

void RemoveFiles(const std::wstring& dir, const wchar_t* pattern, const std::wstring& except = L"") {
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW((dir + L"\\" + pattern).c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return;
  do {
    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && (except.empty() || std::wstring(fd.cFileName).rfind(except, 0) != 0))
      DeleteFileW((dir + L"\\" + fd.cFileName).c_str());
  } while (FindNextFileW(h, &fd));
  FindClose(h);
}

// The installer of `m` in `dir`, downloaded unless it is there already. "" and the open file, or an error.
template <class Progress>
std::wstring Fetch(const UpdateManifest& m, const std::wstring& dir, HANDLE* file, Progress progress) {
  const std::wstring name = FromUtf8(m.file), path = dir + L"\\" + name;
  *file = OpenVerified(path, m);
  if (*file != INVALID_HANDLE_VALUE) return L"";
  // The checksum is part of the name: a rebuilt release never continues the old file.
  const std::wstring part = path + L"." + FromUtf8(m.sha256.substr(0, 16)) + L".part";
  RemoveFiles(dir, L"*.msi");
  RemoveFiles(dir, L"*.part", part.substr(dir.size() + 1));
  if (!EnoughSpace(dir, m.size)) return L"space";
  std::wstring error = HttpDownload(UpdateBaseUrl() + L"/download/v" + m.version.ProductText() + L"/" + name, part, m.size, progress);
  if (!error.empty()) return error;
  if (!MoveFileExW(part.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return L"disk";
  *file = OpenVerified(path, m);
  if (*file != INVALID_HANDLE_VALUE) return L"";
  DeleteFileW(path.c_str());
  return L"hash";
}

// Writes the state while something is under way, not more than about twice a second.
struct Progress {
  UpdateState* s;
  std::wstring path;
  unsigned long long size;
  ULONGLONG last = 0;
  void operator()(unsigned long long done) {
    const ULONGLONG t = GetTickCount64();
    if (t - last < 500) return;
    last = t;
    s->percent = static_cast<int>(done * 100 / std::max(size, 1ULL));
    SaveUpdateState(path, *s);
  }
};

// ---- the scheduled tasks

bool OpenTaskFolder(ITaskService** service, ITaskFolder** folder, bool create) {
  if (FAILED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(service)))) return false;
  if (FAILED((*service)->Connect(_variant_t(), _variant_t(), _variant_t(), _variant_t()))) return false;
  if (SUCCEEDED((*service)->GetFolder(_bstr_t(kTaskFolder), folder))) return true;
  if (!create) return false;
  Com<ITaskFolder> root;
  return SUCCEEDED((*service)->GetFolder(_bstr_t(L"\\"), &root)) &&
         SUCCEEDED(root->CreateFolder(_bstr_t(kTaskFolder), _variant_t(), folder));
}

bool RegisterTasks() {
  Com<ITaskService> service;
  Com<ITaskFolder> folder;
  if (!OpenTaskFolder(&service, &folder, true)) return false;
  const std::wstring exe = ProgramDir() + L"\\zhuin_update.exe";
  Com<IRegisteredTask> a, b;
  const bool ok1 = SUCCEEDED(folder->RegisterTask(_bstr_t(kCheckTask), _bstr_t(CheckTaskXml(exe).c_str()), TASK_CREATE_OR_UPDATE, _variant_t(),
                                                  _variant_t(), TASK_LOGON_GROUP, _variant_t(), &a));
  const bool ok2 = SUCCEEDED(folder->RegisterTask(_bstr_t(kInstallTask), _bstr_t(InstallTaskXml(exe).c_str()), TASK_CREATE_OR_UPDATE, _variant_t(),
                                                  _variant_t(), TASK_LOGON_SERVICE_ACCOUNT, _variant_t(kInstallTaskSddl), &b));
  return ok1 && ok2;
}

void UnregisterTasks() {
  {
    Com<ITaskService> service;
    Com<ITaskFolder> folder, root;
    if (OpenTaskFolder(&service, &folder, false)) {
      for (const wchar_t* name : {kCheckTask, kInstallTask}) {
        Com<IRegisteredTask> t;
        if (SUCCEEDED(folder->GetTask(_bstr_t(name), &t)) && t) t->Stop(0);
        folder->DeleteTask(_bstr_t(name), 0);
      }
      if (SUCCEEDED(service->GetFolder(_bstr_t(L"\\"), &root))) root->DeleteFolder(_bstr_t(kTaskFolder), 0);
    }
  }
  SetSilentAllowed(false);
  const std::wstring dir = ProtectedUpdateDir();
  if (dir.empty()) return;
  const DWORD attrs = GetFileAttributesW(dir.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return;
  RemoveFiles(dir, L"*");
  RemoveDirectoryW(dir.c_str());
}

// Starts the SYSTEM task and waits until it has finished.
bool RunInstallTask() {
#ifdef ZHUIN_UPDATE_TEST
  if (!Env(L"ZHUIN_TEST_DIR").empty()) {  // nothing is installed: no tasks
    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi = {};
    wchar_t self[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, self, MAX_PATH * 2);
    std::wstring cmd = Quoted(self) + L" /service-install";
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return false;
    WaitForSingleObject(pi.hProcess, INFINITE);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
  }
#endif
  Com<ITaskService> service;
  Com<ITaskFolder> folder;
  Com<IRegisteredTask> task;
  Com<IRunningTask> running;
  if (!OpenTaskFolder(&service, &folder, false) || FAILED(folder->GetTask(_bstr_t(kInstallTask), &task)) ||
      FAILED(task->Run(_variant_t(), &running)))
    return false;
  for (int i = 0; i < 3600; ++i) {
    Sleep(2000);
    TASK_STATE state = TASK_STATE_UNKNOWN;
    if (FAILED(task->get_State(&state)) || (state != TASK_STATE_RUNNING && state != TASK_STATE_QUEUED)) break;
  }
  return true;
}

// ---- notification

constexpr UINT kTrayMsg = WM_APP + 1;
bool g_clicked = false;

LRESULT CALLBACK NotifyProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == kTrayMsg) {
    const UINT ev = LOWORD(lp);
    if (ev == NIN_BALLOONUSERCLICK || ev == WM_LBUTTONUP) g_clicked = true;
    if (g_clicked || ev == NIN_BALLOONTIMEOUT || ev == NIN_BALLOONHIDE) PostQuitMessage(0);
    return 0;
  }
  if (msg == WM_TIMER) {
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(h, msg, wp, lp);
}

// Shown once per version and event; a click opens the settings on the update page.
void Notify(const std::wstring& title, const std::wstring& text) {
#ifdef ZHUIN_UPDATE_TEST
  if (const std::wstring d = Env(L"ZHUIN_TEST_DIR"); !d.empty()) {
    std::string old;
    ReadSmallFile(d + L"\\notified.txt", 1 << 20, &old);
    WriteFileAtomic(d + L"\\notified.txt", old + ToUtf8(title + L"|" + text) + "\n");
    return;
  }
#endif
  HINSTANCE inst = GetModuleHandleW(nullptr);
  WNDCLASSW wc = {};
  wc.lpfnWndProc = NotifyProc;
  wc.hInstance = inst;
  wc.lpszClassName = L"ZhuinUpdateNotify";
  RegisterClassW(&wc);
  HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Zhuin", 0, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
  if (!hwnd) return;
  NOTIFYICONDATAW n = {sizeof(n)};
  n.hWnd = hwnd;
  n.uID = 1;
  n.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_INFO;
  n.uCallbackMessage = kTrayMsg;
  n.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
  n.dwInfoFlags = NIIF_INFO | NIIF_RESPECT_QUIET_TIME;
  wcsncpy_s(n.szTip, L"Zhuin 軟體更新", _TRUNCATE);
  wcsncpy_s(n.szInfoTitle, title.c_str(), _TRUNCATE);
  wcsncpy_s(n.szInfo, text.c_str(), _TRUNCATE);
  if (Shell_NotifyIconW(NIM_ADD, &n)) {
    SetTimer(hwnd, 1, 120'000, nullptr);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
    Shell_NotifyIconW(NIM_DELETE, &n);
  }
  DestroyWindow(hwnd);
  if (g_clicked)
    ShellExecuteW(nullptr, L"open", (ProgramDir() + L"\\zhuin_settings.exe").c_str(), L"/page update", nullptr, SW_SHOWNORMAL);
}

// ---- commands of the signed-in user

struct Busy {  // one at a time per user; the settings program sees it (UpdateBusy)
  HANDLE h;
  bool mine;
  Busy() : h(CreateMutexW(nullptr, FALSE, kUpdateMutex)), mine(h && GetLastError() != ERROR_ALREADY_EXISTS) {}
  void Done() {
    if (h) CloseHandle(h);
    h = nullptr;
  }
  ~Busy() { Done(); }
};

struct Message {
  std::wstring id, title, text;
};

// Looks for an update and records the result. True when a newer version was found.
bool Check(UpdateState& s, UpdateManifest* m) {
  const std::wstring path = UserStatePath();
  s.phase = L"checking";
  s.error.clear();
  s.lastAttempt = UnixNow();
  SaveUpdateState(path, s);
  bool found = false;
  std::string raw, sig;
  s.error = FindUpdate(m, &found, &raw, &sig);
  s.phase.clear();
  if (s.error.empty()) {
    s.lastCheck = s.lastAttempt = UnixNow();
    s.latest = found ? m->version.Text() : L"";
    s.notes = found ? m->notes : L"";
    if (!found) {
      s.pending = false;
      RemoveFiles(LocalUpdateDir(), L"*");
    } else {
      // Kept with the installer, so that it can be installed later without going online again.
      WriteFileAtomic(LocalUpdateDir() + L"\\zhuin-update.txt", raw);
      WriteFileAtomic(LocalUpdateDir() + L"\\zhuin-update.sig", sig);
    }
  }
  SaveUpdateState(path, s);
  return found;
}

// Downloads for the user. True (and the file, kept open) when the installer is ready.
bool Download(UpdateState& s, const UpdateManifest& m, HANDLE* file) {
  const std::wstring path = UserStatePath();
  s.phase = L"downloading";
  s.percent = 0;
  s.error.clear();
  SaveUpdateState(path, s);
  s.error = Fetch(m, LocalUpdateDir(), file, Progress{&s, path, m.size});
  s.phase = s.error.empty() ? L"ready" : L"";
  s.percent = s.error.empty() ? 100 : 0;
  SaveUpdateState(path, s);
  return s.error.empty();
}

int Scheduled() {
  const UpdatePrefs p = LoadUpdatePrefs();
  if (p.mode == kUpdateOff) return 0;
  Busy busy;
  if (!busy.mine) return 0;
  const std::wstring path = UserStatePath();
  UpdateState s = LoadUpdateState(path);
  Message msg;
  auto installedMessage = [&] {
    const UpdateState silent = LoadUpdateState(SilentStatePath());
    Version4 v;
    if (silent.installed.empty() || !ParseVersion(silent.installed, &v) || !(v == InstalledVersion4())) return;
    if (!RestartPending(silent, UnixNow(), GetTickCount64())) return;
    msg = {L"installed:" + silent.installed, L"Zhuin 已更新到 " + v.Shown(), L"新開的程式會使用新版；重新開機後，所有程式都會套用。"};
  };
  if (!UpdateDue(p, s, UnixNow())) {
    installedMessage();
  } else {
    UpdateManifest m;
    if (Check(s, &m)) {
      const UpdateState before = LoadUpdateState(SilentStatePath());
      // Without an administrator's agreement, or after repeated failures, the user installs it.
      const bool silent = p.mode == kUpdateSilent && SilentAllowed() && !(before.latest == s.latest && before.failures >= kMaxFailures);
      const std::wstring v = m.version.Shown();
      if (silent) {
        s.pending = true;
        s.phase = L"installing";
        SaveUpdateState(path, s);
        const bool started = RunInstallTask();
        const UpdateState after = LoadUpdateState(SilentStatePath());
        s.phase.clear();
        s.error = started ? after.error : L"task";
        s.pending = after.installed != s.latest;
        if (!s.pending) s.latest.clear(), s.notes.clear();
        installedMessage();
      } else if (p.mode >= kUpdateDownload) {
        HANDLE file = INVALID_HANDLE_VALUE;
        s.pending = true;
        if (NetworkMetered()) {
          s.error = L"metered";
          msg = {L"found:" + s.latest, L"Zhuin 有新版本 " + v, L"目前是計量付費網路，沒有自動下載。按這裡查看。"};
        } else if (Download(s, m, &file)) {
          CloseHandle(file);
          s.pending = false;
          msg = {L"ready:" + s.latest, L"Zhuin " + v + L" 已下載", L"按這裡查看並安裝，不需要關閉其他程式。"};
        }
      } else {
        msg = {L"found:" + s.latest, L"Zhuin 有新版本 " + v, L"按這裡查看並更新。"};
      }
      SaveUpdateState(path, s);
    }
  }
  const bool show = !msg.id.empty() && msg.id != s.notified;
  if (show) {
    s.notified = msg.id;
    SaveUpdateState(path, s);
  }
  busy.Done();
  if (show) Notify(msg.title, msg.text);
  return 0;
}

int CheckNow() {
  Busy busy;
  if (!busy.mine) return 1;
  UpdateState s = LoadUpdateState(UserStatePath());
  UpdateManifest m;
  Check(s, &m);
  // Downloaded before: still ready.
  if (!s.latest.empty()) {
    HANDLE h = OpenVerified(LocalUpdateDir() + L"\\" + FromUtf8(m.file), m);
    if (h != INVALID_HANDLE_VALUE) {
      CloseHandle(h);
      s.phase = L"ready";
      SaveUpdateState(UserStatePath(), s);
    }
  }
  return 0;
}

// Runs Windows Installer and waits. `file` stays open meanwhile: what was checked is what is installed.
DWORD RunInstaller(const std::wstring& args, bool window) {
  std::wstring exe = System32(L"msiexec.exe");
#ifdef ZHUIN_UPDATE_TEST
  if (const std::wstring t = Env(L"ZHUIN_TEST_INSTALLER"); !t.empty()) exe = t;
#endif
  std::wstring cmd = Quoted(exe) + L" " + args;
  STARTUPINFOW si = {sizeof(si)};
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = static_cast<WORD>(window ? SW_SHOWNORMAL : SW_HIDE);
  PROCESS_INFORMATION pi = {};
  if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return GetLastError();
  if (window) AllowSetForegroundWindow(pi.dwProcessId);
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return code;
}

std::wstring InstallerError(DWORD code) {
  switch (code) {
    case ERROR_SUCCESS:
    case ERROR_SUCCESS_REBOOT_REQUIRED:
    case ERROR_SUCCESS_REBOOT_INITIATED: return L"";
    case ERROR_INSTALL_USEREXIT: return L"cancel";
    case ERROR_INSTALL_ALREADY_RUNNING: return L"busy";
    default: return L"msi" + std::to_wstring(code);
  }
}

int Install() {
  Busy busy;
  if (!busy.mine) return 1;
  const std::wstring path = UserStatePath(), dir = LocalUpdateDir();
  UpdateState s = LoadUpdateState(path);
  UpdateManifest m;
  HANDLE file = INVALID_HANDLE_VALUE;
  // What was downloaded before, checked again (signature and checksum); else ask the server.
  std::string raw, sig;
  if (ReadSmallFile(dir + L"\\zhuin-update.txt", kMaxManifestBytes, &raw) && ReadSmallFile(dir + L"\\zhuin-update.sig", 1024, &sig) &&
      CheckManifest(raw, sig, &m).empty() && InstalledVersion4() < m.version)
    file = OpenVerified(dir + L"\\" + FromUtf8(m.file), m);
  if (file == INVALID_HANDLE_VALUE && (!Check(s, &m) || !Download(s, m, &file))) return 1;
  s.phase = L"installing";
  s.error.clear();
  SaveUpdateState(path, s);
  const DWORD code = RunInstaller(L"/i " + Quoted(dir + L"\\" + FromUtf8(m.file)), true);
  CloseHandle(file);
  s.error = InstallerError(code);
  if (s.error.empty()) {
    s.phase.clear();
    s.latest.clear();
    s.notes.clear();
    s.pending = false;
    RemoveFiles(dir, L"*");
  } else {
    s.phase = L"ready";
  }
  SaveUpdateState(path, s);
  return s.error.empty() ? 0 : 1;
}

// ---- the SYSTEM task

int ServiceInstall() {
  bool allowed = RunningAsSystem();
#ifdef ZHUIN_UPDATE_TEST
  allowed = allowed || !Env(L"ZHUIN_TEST_DIR").empty();
#endif
  if (!allowed) return 1;
  if (!SilentAllowed()) return 2;
  const std::wstring dir = ProtectedUpdateDir();
  if (dir.empty()) return 3;
  // Under Program Files, so only administrators can create or change it.
  CreateDirectoryW(dir.c_str(), nullptr);
  const DWORD attrs = GetFileAttributesW(dir.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) || (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return 3;
  const std::wstring path = dir + L"\\status.ini";
  UpdateState s = LoadUpdateState(path);
  const std::wstring lastError = s.error;
  s.lastAttempt = UnixNow();
  s.phase = L"checking";
  s.error.clear();
  SaveUpdateState(path, s);
  auto finish = [&](const std::wstring& error) {
    s.phase = error.empty() ? L"installed" : L"";
    s.error = error;
    s.percent = 0;
    SaveUpdateState(path, s);
    return error.empty() ? 0 : 4;
  };
  UpdateManifest m;
  bool found = false;
  std::string raw, sig;
  const std::wstring error = FindUpdate(&m, &found, &raw, &sig);
  if (!error.empty()) return finish(error);
  s.lastCheck = s.lastAttempt;
  const std::wstring v = m.version.Text();
  // `installed`: this very version was installed before. If the version found on disk still looks
  // older (a release whose files were not renumbered), installing it again and again helps nobody.
  if (!found || s.installed == v) {
    s.phase.clear();
    SaveUpdateState(path, s);
    return 0;
  }
  if (s.latest != v) {
    s.latest = v;
    s.failures = 0;
  }
  if (s.failures >= kMaxFailures) return finish(lastError.empty() ? L"task" : lastError);
  if (NetworkMetered()) return finish(L"metered");
  if (OnBattery()) return finish(L"battery");
  s.phase = L"downloading";
  SaveUpdateState(path, s);
  HANDLE file = INVALID_HANDLE_VALUE;
  if (const std::wstring e = Fetch(m, dir, &file, Progress{&s, path, m.size}); !e.empty()) return finish(e);
  s.phase = L"installing";
  SaveUpdateState(path, s);
  const std::wstring msi = dir + L"\\" + FromUtf8(m.file);
  const DWORD code = RunInstaller(L"/i " + Quoted(msi) + L" /qn /norestart ZHUIN_SILENT_UPDATE=1 /l*v " + Quoted(dir + L"\\install.log"), false);
  CloseHandle(file);
  const std::wstring e = InstallerError(code);
  if (!e.empty()) {
    if (e != L"busy") ++s.failures;
    return finish(e);
  }
  DeleteFileW(msi.c_str());
  s.installed = v;
  s.installedAt = UnixNow();
  s.failures = 0;
  return finish(L"");
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  // Only system DLLs, never one placed next to a download.
  SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  const std::wstring cmd = argv && argc > 1 ? argv[1] : L"";
  const std::wstring arg = argv && argc > 2 ? argv[2] : L"";
  if (argv) LocalFree(argv);
  ComInit com;
  if (cmd == L"/scheduled") return Scheduled();
  if (cmd == L"/check-now") return CheckNow();
  if (cmd == L"/install") return Install();
  if (cmd == L"/service-install") return ServiceInstall();
  if (cmd == L"/allow-silent") return (arg == L"on" || arg == L"off") && SetSilentAllowed(arg == L"on") ? 0 : 1;
  if (cmd == L"/register-tasks") return RegisterTasks() ? 0 : 1;
  if (cmd == L"/unregister-tasks") {
    UnregisterTasks();
    return 0;
  }
  return 1;
}
