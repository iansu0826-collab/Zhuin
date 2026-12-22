<#
.SYNOPSIS
           First-key delay of the installed Zhuin: the time from the first real key press (SendInput) to
           the composition text in a freshly started program. Each trial is a new process with a WPF text
           box (full TSF); Zhuin is made active for that process only. The keys are s, u, 3 (Dachen: ni3),
           then Esc, so nothing is committed or learned.
.DESCRIPTION
           The test takes the keyboard focus: do not type while it runs. It sends a key only while its own
           window is in the foreground; otherwise the trial is aborted (two in a row end the run). It reads
           no Zhuin log and needs no particular version, so two versions can be compared: install one, run,
           install the other, run again with another -Label and the same -Csv.
           The times end when the text box has the text (the screen follows within a frame or so) and
           include what WPF needs itself for its first composition. The files are in the disk cache after
           the first run: for the delay after a restart, run it with -Trials 1 right after signing in.
.PARAMETER Trials
           how many programs to start, one after another
.PARAMETER DelayMs
           wait between the text box having the focus (with Zhuin active) and the first key; 0: at once
.PARAMETER Label
           text shown with the results, e.g. the version
.PARAMETER Dll
           a zhuin_tip.dll that is not installed (64-bit, full path; zhuin_ffi.dll next to it, and model\ next
           to it or one folder up): only the test program uses it, nothing is registered. An installed Zhuin
           is still needed for its entry in the keyboard list.
.PARAMETER Csv
           file the results are added to (one row per trial)
.EXAMPLE
  powershell -ExecutionPolicy Bypass -File first-key-test.ps1 -Trials 5 -DelayMs 500 -Label 0.21.8 -Csv first-key.csv
#>
#requires -Version 5.1
[CmdletBinding()]
param(
  [ValidateRange(1, 100)] [int] $Trials = 5,
  [ValidateRange(0, 60000)] [int] $DelayMs = 500,
  [string] $Label = '',
  [string] $Dll = '',
  [string] $Csv = ''
)
$ErrorActionPreference = 'Stop'
if ($Dll -and -not (Test-Path -LiteralPath $Dll)) { throw "No such file: $Dll" }
if ($PSVersionTable.PSEdition -eq 'Core') { throw 'Run this with Windows PowerShell 5.1 (powershell.exe): it compiles a small WPF program.' }
$fail = 0
function Check($name, $ok) { if ($ok) { Write-Host "PASS  $name" } else { Write-Host "FAIL  $name"; $script:fail++ } }

# The program that is started for each trial. Its own .exe, not powershell.exe: Zhuin starts terminals in English.
$source = @'
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Interop;
using System.Windows.Threading;

static class Tsf {
  [StructLayout(LayoutKind.Sequential)] public struct PROFILE {
    public uint type; public ushort langid; public Guid clsid, profile, catid; public IntPtr hklSubstitute; public uint caps; public IntPtr hkl; public uint flags;
  }
  [ComImport, Guid("71C6E74C-0F28-11D8-A82A-00065B84435C"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
  interface IProfileMgr {
    [PreserveSig] int ActivateProfile(uint type, ushort langid, ref Guid clsid, ref Guid profile, IntPtr hkl, uint flags);
    [PreserveSig] int DeactivateProfile(uint type, ushort langid, ref Guid clsid, ref Guid profile, IntPtr hkl, uint flags);
    [PreserveSig] int GetProfile(uint type, ushort langid, ref Guid clsid, ref Guid profile, IntPtr hkl, out PROFILE p);
    [PreserveSig] int EnumProfiles(ushort langid, out IntPtr e);
    [PreserveSig] int ReleaseInputProcessor(ref Guid clsid, uint flags);
    void RegisterProfile_();    // not called: keeps the order of the methods
    void UnregisterProfile_();
    [PreserveSig] int GetActiveProfile(ref Guid catid, out PROFILE p);
  }
  static Guid zhuin = new Guid("6365A6CA-0250-43D3-9E36-62347A588B14"), profile = new Guid("E142AC08-0AB5-47D3-A1E5-B3628A7EA897");
  static Guid keyboard = new Guid("34745C63-B2F0-4784-8B67-5E12C8701A31");
  static IProfileMgr mgr = (IProfileMgr)Activator.CreateInstance(Type.GetTypeFromCLSID(new Guid("33C53A50-F456-4884-B049-85FD643ECFED")));
  // TF_IPPMF_FORPROCESS | TF_IPPMF_DONTCARECURRENTINPUTLANGUAGE: this process only, nothing is saved.
  public static int Activate() { return mgr.ActivateProfile(1, 0x0404, ref zhuin, ref profile, IntPtr.Zero, 0x10000004); }
  public static bool Active() {
    PROFILE p;
    return mgr.GetActiveProfile(ref keyboard, out p) >= 0 && p.type == 1 && p.clsid == zhuin;
  }
}

static class Program {
  [StructLayout(LayoutKind.Sequential)] struct KEYBDINPUT { public ushort wVk, wScan; public uint dwFlags, time; public IntPtr dwExtraInfo; }
  // 64-bit layout: the union is as large as MOUSEINPUT (32 bytes), so INPUT is 40 bytes.
  [StructLayout(LayoutKind.Explicit, Size = 40)] struct INPUT { [FieldOffset(0)] public uint type; [FieldOffset(8)] public KEYBDINPUT ki; }
  [StructLayout(LayoutKind.Sequential)] struct MEMORY {
    public uint cb, faults; public UIntPtr peakWs, ws, peakPaged, paged, peakNonPaged, nonPaged, pagefile, peakPagefile, privateUsage;
  }
  [DllImport("user32.dll", SetLastError = true)] static extern uint SendInput(uint n, INPUT[] inputs, int size);
  [DllImport("user32.dll")] static extern uint MapVirtualKey(uint code, uint type);
  [DllImport("user32.dll")] static extern short GetAsyncKeyState(int vk);
  [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] static extern bool BringWindowToTop(IntPtr h);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] static extern bool AttachThreadInput(uint a, uint b, bool attach);
  [DllImport("kernel32.dll")] static extern uint GetCurrentThreadId();
  [DllImport("kernel32.dll")] static extern IntPtr GetCurrentProcess();
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern IntPtr GetModuleHandle(string name);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern uint GetModuleFileName(IntPtr h, StringBuilder s, uint n);
  [DllImport("kernel32.dll")] static extern bool K32GetProcessMemoryInfo(IntPtr p, ref MEMORY m, uint cb);

  class Ev { public long at; public string kind, text; }
  static readonly List<Ev> events = new List<Ev>();
  static readonly StringBuilder result = new StringBuilder();
  static string file;
  static int delay;
  static IntPtr hwnd;
  static Window window;
  static TextBox box;
  static bool activated, started;

  // The class object of another zhuin_tip.dll, found before the registered one, in this process only.
  delegate int GetClassObject(ref Guid clsid, ref Guid iid, [MarshalAs(UnmanagedType.IUnknown)] out object factory);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern IntPtr LoadLibrary(string path);
  [DllImport("kernel32.dll", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr h, string name);
  [DllImport("ole32.dll")] static extern int CoRegisterClassObject(ref Guid clsid, [MarshalAs(UnmanagedType.IUnknown)] object factory, uint context, uint flags, out uint cookie);
  static void UseDll(string path) {
    IntPtr h = LoadLibrary(path);
    if (h == IntPtr.Zero) throw new Exception("cannot load " + path + ": " + Marshal.GetLastWin32Error());
    var get = (GetClassObject)Marshal.GetDelegateForFunctionPointer(GetProcAddress(h, "DllGetClassObject"), typeof(GetClassObject));
    Guid clsid = new Guid("6365A6CA-0250-43D3-9E36-62347A588B14"), iid = new Guid("00000001-0000-0000-C000-000000000046");
    object factory;
    uint cookie;
    Marshal.ThrowExceptionForHR(get(ref clsid, ref iid, out factory));
    Marshal.ThrowExceptionForHR(CoRegisterClassObject(ref clsid, factory, 1, 1, out cookie));  // INPROC_SERVER, MULTIPLEUSE
  }

  static void Put(string k, object v) { result.Append(k).Append('=').Append(Convert.ToString(v, CultureInfo.InvariantCulture)).Append("\r\n"); }
  static string Ms(long ticks) { return (ticks * 1000.0 / Stopwatch.Frequency).ToString("0.0", CultureInfo.InvariantCulture); }
  static string Module(string name) {
    IntPtr h = GetModuleHandle(name);
    if (h == IntPtr.Zero) return "";
    var s = new StringBuilder(1024);
    GetModuleFileName(h, s, 1024);
    return s.ToString();
  }
  static string PrivateMB() {
    var m = new MEMORY();
    m.cb = (uint)Marshal.SizeOf(typeof(MEMORY));
    return K32GetProcessMemoryInfo(GetCurrentProcess(), ref m, m.cb) ? (m.privateUsage.ToUInt64() / 1048576.0).ToString("0.0", CultureInfo.InvariantCulture) : "";
  }
  static string Escape(string s) {
    var o = new StringBuilder();
    foreach (char c in s) { if (c > 32 && c < 127) o.Append(c); else o.Append("\\u").Append(((int)c).ToString("x4")); }
    return o.ToString();
  }
  static void Add(string kind, string text) {
    long now = Stopwatch.GetTimestamp();
    lock (events) { events.Add(new Ev { at = now, kind = kind, text = text ?? "" }); Monitor.PulseAll(events); }
  }

  static void Send(ushort vk, bool up) {
    var i = new INPUT[1];
    i[0].type = 1;
    i[0].ki.wVk = vk;
    i[0].ki.wScan = (ushort)MapVirtualKey(vk, 0);
    i[0].ki.dwFlags = up ? 2u : 0u;
    if (SendInput(1, i, Marshal.SizeOf(typeof(INPUT))) != 1) throw new Exception("SendInput failed: " + Marshal.GetLastWin32Error());
  }
  // Only into this window. The key up always follows: it is harmless elsewhere, a key left down is not.
  static long Tap(ushort vk) {
    if (GetForegroundWindow() != hwnd) throw new Exception("another window took the foreground");
    long t0 = Stopwatch.GetTimestamp();
    Send(vk, false);
    Thread.Sleep(30);
    Send(vk, true);
    return t0;
  }

  // The first change of the text after t0; false after 6 s (the IME itself gives up after 2.5 s).
  static bool WaitChange(long t0, int from, out long at) {
    long until = t0 + 6 * Stopwatch.Frequency;
    lock (events) {
      for (;;) {
        for (int i = from; i < events.Count; i++) if (events[i].at >= t0 && events[i].text != "") { at = events[i].at; return true; }
        long left = (until - Stopwatch.GetTimestamp()) * 1000 / Stopwatch.Frequency;
        if (left <= 0) { at = 0; return false; }
        Monitor.Wait(events, (int)left + 1);
      }
    }
  }

  static void SendKeys() {
    try {
      if (delay > 0) Thread.Sleep(delay);
      Put("mbBefore", PrivateMB());
      Put("engineBefore", Module("zhuin_ffi.dll") != "" ? 1 : 0);
      foreach (int m in new int[] { 0x10, 0x11, 0x12, 0x5B, 0x5C })
        if ((GetAsyncKeyState(m) & 0x8000) != 0) throw new Exception("a modifier key is held down");
      const string keys = "su3";
      for (int k = 0; k < keys.Length; k++) {
        int from;
        lock (events) from = events.Count;
        long t0 = Tap((ushort)char.ToUpperInvariant(keys[k])), at;
        bool got = WaitChange(t0, from, out at);
        Thread.Sleep(120);  // the rest of this key's events, as between two keys of a person
        bool raw = false, composed = false;
        lock (events) {
          for (int i = from; i < events.Count; i++) {
            Ev e = events[i];
            if (e.kind == "input" && e.text.IndexOf(keys[k]) >= 0) raw = true;
            if ((e.kind == "start" || e.kind == "update") && e.text != "") composed = true;
          }
        }
        Put("ms" + (k + 1), got ? Ms(at - t0) : "");
        Put("key" + (k + 1), raw ? "raw" : composed ? "composed" : got ? "changed" : "lost");
      }
      Put("mbAfter", PrivateMB());
      Put("engineAfter", Module("zhuin_ffi.dll"));
      Put("tip", Module("zhuin_tip.dll"));
      lock (events) Put("text", Escape(events.Count > 0 ? events[events.Count - 1].text : ""));
      for (int i = 0; i < 2 && GetForegroundWindow() == hwnd; i++) { Tap(0x1B); Thread.Sleep(100); }  // drop the composition
      Finish("ok");
    } catch (Exception e) { Finish(e.Message); }
  }

  static void Finish(string status) {
    lock (events) {
      var s = new StringBuilder();
      foreach (Ev e in events) s.Append(Ms(e.at - events[0].at)).Append(' ').Append(e.kind).Append(' ').Append(Escape(e.text)).Append("; ");
      Put("events", s);
    }
    Put("status", status);
    File.WriteAllText(file, result.ToString(), new UTF8Encoding(false));
    window.Dispatcher.BeginInvoke(new Action(delegate { window.Close(); }));
  }

  // One attempt, without a key press (it would go to the user's program).
  static void TakeForeground() {
    window.Activate();
    if (GetForegroundWindow() == hwnd) return;
    uint pid, fg = GetWindowThreadProcessId(GetForegroundWindow(), out pid), me = GetCurrentThreadId();
    bool attached = fg != 0 && fg != me && AttachThreadInput(me, fg, true);
    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);
    if (attached) AttachThreadInput(me, fg, false);
  }

  [STAThread] static void Main(string[] args) {
    file = args[0];
    delay = int.Parse(args[1], CultureInfo.InvariantCulture);
    if (args.Length > 2) UseDll(args[2]);
    Tsf.Activate();  // before the text box exists: as in a program started with Zhuin as the input method
    box = new TextBox { FontSize = 24 };
    TextCompositionManager.AddPreviewTextInputStartHandler(box, delegate(object s, TextCompositionEventArgs e) { Add("start", e.TextComposition.CompositionText); });
    TextCompositionManager.AddPreviewTextInputUpdateHandler(box, delegate(object s, TextCompositionEventArgs e) { Add("update", e.TextComposition.CompositionText); });
    TextCompositionManager.AddPreviewTextInputHandler(box, delegate(object s, TextCompositionEventArgs e) { Add("input", e.Text); });
    box.TextChanged += delegate { Add("changed", box.Text); };
    window = new Window { Title = "Zhuin first-key test", Width = 600, Height = 160, Content = box, WindowStartupLocation = WindowStartupLocation.CenterScreen };
    window.ContentRendered += delegate {
      hwnd = new WindowInteropHelper(window).Handle;
      TakeForeground();
      box.Focus();
      var sw = Stopwatch.StartNew();
      var timer = new DispatcherTimer(DispatcherPriority.Send) { Interval = TimeSpan.FromMilliseconds(10) };
      EventHandler tick = delegate {
        if (started) return;
        bool front = GetForegroundWindow() == hwnd, active = Tsf.Active();
        if (front && !active && !activated) { activated = true; Tsf.Activate(); active = Tsf.Active(); }
        if (front && box.IsKeyboardFocused && active && Module("zhuin_tip.dll") != "") {
          started = true;
          timer.Stop();
          Put("readyMs", Ms((long)((DateTime.Now - Process.GetCurrentProcess().StartTime).TotalSeconds * Stopwatch.Frequency)));
          // Not before WPF has done its queued work: it connects the text box to TSF there, and ends
          // the program (FailFast in TextStore) if a composition has begun already.
          window.Dispatcher.BeginInvoke(DispatcherPriority.ContextIdle, new Action(delegate { new Thread(SendKeys) { IsBackground = true }.Start(); }));
        } else if (sw.ElapsedMilliseconds > 3000) {
          started = true;
          timer.Stop();
          Finish(!front ? "could not take the foreground" : !box.IsKeyboardFocused ? "the text box has no keyboard focus" : "Zhuin could not be made active");
        }
      };
      timer.Tick += tick;
      timer.Start();
      tick(null, null);
    };
    window.ShowDialog();
  }
}
'@

$dir = Join-Path $env:TEMP "zhuin-first-key-$PID"
New-Item -ItemType Directory -Force $dir | Out-Null
$rows = @()
$aborted = 0; $inARow = 0
try {
  $exe = Join-Path $dir 'zhuin-first-key.exe'
  Add-Type -TypeDefinition $source -OutputAssembly $exe -OutputType WindowsApplication `
    -ReferencedAssemblies PresentationFramework, PresentationCore, WindowsBase, System.Xaml

  Write-Host "--- first key after $DelayMs ms of focus, $Trials trial(s)$(if ($Label) { ": $Label" })"
  if (([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole('Administrators')) {
    Write-Host 'INFO  running elevated: Zhuin treats elevated programs as restricted; use an ordinary console for figures that count'
  }
  for ($n = 1; $n -le $Trials; $n++) {
    $out = Join-Path $dir "trial-$n.txt"
    $arguments = '"{0}" {1}' -f $out, $DelayMs
    if ($Dll) { $arguments += ' "{0}"' -f $Dll }
    $si = New-Object System.Diagnostics.ProcessStartInfo $exe, $arguments
    $si.UseShellExecute = $false
    $p = [System.Diagnostics.Process]::Start($si)
    if (-not $p.WaitForExit($DelayMs + 45000)) { $p.Kill(); $p.WaitForExit() }   # the one started here, no other
    $r = @{ status = 'the test program ended without a result' }
    if (Test-Path $out) { foreach ($l in [IO.File]::ReadAllLines($out)) { $k, $v = $l -split '=', 2; $r[$k] = $v } }
    Write-Verbose "trial $n events (ms): $($r.events)"
    if ($r.status -ne 'ok') {
      Write-Host "ABORT trial ${n}: $($r.status)"
      $aborted++; $inARow++
      if ($inARow -ge 2) { Write-Host 'INFO  two aborted trials in a row: stopping'; break }
      Start-Sleep -Milliseconds 500
      continue
    }
    $inARow = 0
    $row = [pscustomobject]@{
      Label = $Label; Time = (Get-Date).ToString('s'); Trial = $n; DelayMs = $DelayMs
      FirstMs = $(if ($r.ms1) { [double]::Parse($r.ms1, [Globalization.CultureInfo]::InvariantCulture) })
      SecondMs = $(if ($r.ms2) { [double]::Parse($r.ms2, [Globalization.CultureInfo]::InvariantCulture) })
      ThirdMs = $(if ($r.ms3) { [double]::Parse($r.ms3, [Globalization.CultureInfo]::InvariantCulture) })
      FirstKey = $r.key1; SecondKey = $r.key2; ThirdKey = $r.key3; Text = $r.text
      EngineLoadedBefore = ($r.engineBefore -eq '1')
      PrivateMBBefore = $r.mbBefore; PrivateMBAfter = $r.mbAfter; ReadyMs = $r.readyMs
      Tip = $r.tip; Engine = $r.engineAfter
    }
    $rows += $row
    Check ("trial ${n}: first key $($r.ms1) ms ($($r.key1)), later keys $($r.ms2) / $($r.ms3) ms ($($r.key2), $($r.key3)); " +
      "engine loaded before the first key: $(if ($row.EngineLoadedBefore) { 'yes' } else { 'no' }); " +
      "private memory $($r.mbBefore) -> $($r.mbAfter) MB; text $($r.text)") `
      ($r.key1 -eq 'composed' -and $r.key2 -eq 'composed' -and $r.key3 -eq 'composed')
    if ($Dll -and $r.tip -ne $Dll) { Check "trial ${n}: the given DLL was used" $false }
    if ($r.key1 -eq 'lost') { Write-Host 'INFO  the first key was lost' }
    if ($r.key1 -eq 'raw') { Write-Host 'INFO  the first key came through as a Latin letter' }
    Write-Host "INFO  $($r.tip)"
    Start-Sleep -Milliseconds 500
  }
} finally {
  Remove-Item $dir -Recurse -Force -ErrorAction SilentlyContinue
}

function Summary($name, $values) {
  $v = @($values | Where-Object { $null -ne $_ } | Sort-Object)
  if ($v.Count -eq 0) { Write-Host "$name  no value"; return }
  $m = [int][Math]::Floor($v.Count / 2)
  $median = if ($v.Count % 2) { $v[$m] } else { ($v[$m - 1] + $v[$m]) / 2 }
  Write-Host ('{0}  median {1:0.0} ms, maximum {2:0.0} ms ({3} values)' -f $name, $median, $v[-1], $v.Count)
}
Write-Host "--- result$(if ($Label) { ": $Label" }), first key after $DelayMs ms"
# Only keys that Zhuin composed: a letter that came through raw is quick, but not a success.
Summary 'first key ' @($rows | Where-Object { $_.FirstKey -eq 'composed' } | ForEach-Object { $_.FirstMs })
Summary 'later keys' @($rows | ForEach-Object { if ($_.SecondKey -eq 'composed') { $_.SecondMs }; if ($_.ThirdKey -eq 'composed') { $_.ThirdMs } })
if ($rows.Count) {
  Write-Host ("engine loaded before the first key: {0} of {1}; first key lost: {2}, raw letter: {3}; aborted trials: {4}" -f
    @($rows | Where-Object { $_.EngineLoadedBefore }).Count, $rows.Count, @($rows | Where-Object { $_.FirstKey -eq 'lost' }).Count,
    @($rows | Where-Object { $_.FirstKey -eq 'raw' }).Count, $aborted)
  if ($Csv) { $rows | Export-Csv $Csv -NoTypeInformation -Encoding UTF8 -Append; Write-Host "added to $Csv" }
}
Check 'at least one trial was completed' ($rows.Count -gt 0)
if ($fail -gt 0) { Write-Host "`n$fail check(s) failed."; exit 1 }
