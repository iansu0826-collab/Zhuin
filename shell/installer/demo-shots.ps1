<#
.SYNOPSIS  Screenshots for the README (CI): with Zhuin installed (the release, with the real
           language model), type into a WPF text box with real key presses and capture each
           feature: the text box together with the candidate window, cropped.
.PARAMETER Settings  zhuin_settings.exe of the installed version
.PARAMETER Out       folder for the PNG files
#>
param(
  [Parameter(Mandatory)] [string] $Settings,
  [string] $Out = 'demo'
)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
Add-Type -AssemblyName System.Windows.Forms

Add-Type -ReferencedAssemblies System.Drawing, System.Windows.Forms -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
public static class D {
  [StructLayout(LayoutKind.Sequential)] struct KEYBDINPUT { public ushort wVk, wScan; public uint dwFlags, time; public IntPtr dwExtraInfo; }
  [StructLayout(LayoutKind.Explicit, Size = 40)] struct INPUT { [FieldOffset(0)] public uint type; [FieldOffset(8)] public KEYBDINPUT ki; }
  [DllImport("user32.dll", SetLastError = true)] static extern uint SendInput(uint n, INPUT[] inputs, int size);
  [DllImport("user32.dll")] static extern uint MapVirtualKey(uint code, uint type);
  [DllImport("user32.dll")] static extern short VkKeyScan(char c);
  [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindow(string cls, string title);
  [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] static extern bool BringWindowToTop(IntPtr h);
  [DllImport("user32.dll")] static extern bool ShowWindow(IntPtr h, int cmd);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] static extern bool AttachThreadInput(uint a, uint b, bool attach);
  [DllImport("kernel32.dll")] static extern uint GetCurrentThreadId();
  [DllImport("kernel32.dll")] static extern void Sleep(uint ms);
  [DllImport("user32.dll")] static extern IntPtr GetKeyboardLayout(uint thread);
  [DllImport("user32.dll")] static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] static extern void mouse_event(uint flags, int dx, int dy, uint data, IntPtr extra);
  delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc f, IntPtr l);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  [StructLayout(LayoutKind.Sequential)] public struct R { public int L, T, Rt, B; }
  [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out R r);

  static void Key(ushort vk, bool up) {
    var i = new INPUT[1];
    i[0].type = 1;
    i[0].ki.wVk = vk;
    i[0].ki.wScan = (ushort)MapVirtualKey(vk, 0);
    i[0].ki.dwFlags = (up ? 2u : 0u) | ((vk >= 0x21 && vk <= 0x28) ? 1u : 0u);
    SendInput(1, i, Marshal.SizeOf(typeof(INPUT)));
    Sleep(30);
  }
  public static void Tap(ushort vk) { Key(vk, false); Key(vk, true); Sleep(60); }
  public static void Chord(ushort[] mods, ushort vk) {
    foreach (var m in mods) Key(m, false);
    Tap(vk);
    for (int k = mods.Length - 1; k >= 0; k--) Key(mods[k], true);
    Sleep(200);
  }
  public static void Type(string keys) {
    foreach (char c in keys) {
      short s = VkKeyScan(c);
      bool shift = (s & 0x100) != 0;
      if (shift) Key(0x10, false);
      Tap((ushort)(s & 0xff));
      if (shift) Key(0x10, true);
    }
  }
  public static bool Focus(IntPtr h) {
    ShowWindow(h, 9);
    uint pid;
    uint fg = GetWindowThreadProcessId(GetForegroundWindow(), out pid), me = GetCurrentThreadId();
    AttachThreadInput(me, fg, true);
    Tap(0x12);
    BringWindowToTop(h);
    bool ok = SetForegroundWindow(h);
    AttachThreadInput(me, fg, false);
    Sleep(500);
    Tap(0x1B);
    return ok && GetForegroundWindow() == h;
  }
  public static string Layout(IntPtr h) {
    uint pid;
    return GetKeyboardLayout(GetWindowThreadProcessId(h, out pid)).ToInt64().ToString("X8");
  }
  public static void RequestChinese(IntPtr h) { PostMessage(h, 0x50, IntPtr.Zero, new IntPtr(0x04040404)); }
  public static R Rect(IntPtr h) { R r; GetWindowRect(h, out r); return r; }
  // Visible Zhuin windows (candidate list, enlarged glyph) of process pid.
  public static List<R> Popups(uint pid) {
    var o = new List<R>();
    EnumWindows(delegate(IntPtr h, IntPtr l) {
      var c = new StringBuilder(64); GetClassName(h, c, 64);
      string cls = c.ToString();
      if (!cls.StartsWith("ZhuinCandidate") && !cls.StartsWith("ZhuinZoom")) return true;
      uint p; GetWindowThreadProcessId(h, out p);
      if (p == pid && IsWindowVisible(h)) { R r; GetWindowRect(h, out r); o.Add(r); }
      return true;
    }, IntPtr.Zero);
    return o;
  }
  public static void RightClick(int x, int y) {
    SetCursorPos(x, y); Sleep(200);
    mouse_event(0x8, 0, 0, 0, IntPtr.Zero); Sleep(50); mouse_event(0x10, 0, 0, 0, IntPtr.Zero);
    Sleep(400);
  }
  public static void MoveMouse(int x, int y) { SetCursorPos(x, y); Sleep(400); }
  public static void Shot(string path, int l, int t, int r, int b) {
    var screen = System.Windows.Forms.Screen.PrimaryScreen.Bounds;
    l = Math.Max(l, 0); t = Math.Max(t, 0); r = Math.Min(r, screen.Width); b = Math.Min(b, screen.Height);
    using (var bmp = new System.Drawing.Bitmap(r - l, b - t)) {
      using (var g = System.Drawing.Graphics.FromImage(bmp)) g.CopyFromScreen(l, t, 0, 0, bmp.Size);
      bmp.Save(path, System.Drawing.Imaging.ImageFormat.Png);
    }
  }
}
"@

Write-Host '--- make Zhuin the default input method'
Start-Process $Settings -ArgumentList '/default' -Wait | Out-Null

# A WPF text box (full TSF: reconversion works) in a renamed PowerShell host (Zhuin starts
# powershell.exe in English, as terminals).
$helper = Join-Path $env:TEMP 'zhuin-demo.ps1'
$flag = Join-Path $env:TEMP 'zhuin-demo-clear.flag'
@"
Add-Type -AssemblyName PresentationFramework
`$w = New-Object System.Windows.Window
`$w.Title = 'Zhuin'; `$w.Width = 660; `$w.Height = 560; `$w.Left = 40; `$w.Top = 30
`$w.WindowStartupLocation = 'Manual'; `$w.ResizeMode = 'NoResize'
`$tb = New-Object System.Windows.Controls.TextBox
`$tb.FontSize = 26; `$tb.AcceptsReturn = `$true; `$tb.BorderThickness = 0; `$tb.Padding = '8'
`$tb.FontFamily = 'Microsoft JhengHei UI'
`$w.Content = `$tb
# The script asks for an empty text box by creating a flag file.
`$t = New-Object System.Windows.Threading.DispatcherTimer
`$t.Interval = [TimeSpan]::FromMilliseconds(100)
`$t.Add_Tick({ if (Test-Path '$flag') { `$tb.Clear(); Remove-Item '$flag' -ErrorAction SilentlyContinue } })
`$t.Start()
`$w.Add_ContentRendered({ `$tb.Focus() | Out-Null })
`$w.ShowDialog() | Out-Null
"@ | Set-Content $helper -Encoding ASCII
$host2 = Join-Path $env:TEMP 'zhuindemo.exe'
Copy-Item "$env:WINDIR\System32\WindowsPowerShell\v1.0\powershell.exe" $host2 -Force
$wp = Start-Process $host2 -ArgumentList '-NoProfile', '-STA', '-ExecutionPolicy', 'Bypass', '-File', "`"$helper`"" -PassThru
$wh = [IntPtr]::Zero
for ($i = 0; $i -lt 300 -and $wh -eq [IntPtr]::Zero; $i++) { Start-Sleep -Milliseconds 200; $wh = [D]::FindWindow([NullString]::Value, 'Zhuin') }
if ($wh -eq [IntPtr]::Zero) { throw 'no window' }
Start-Sleep -Seconds 2
[void][D]::Focus($wh)
for ($i = 0; $i -lt 5 -and -not ([D]::Layout($wh)).EndsWith('0404'); $i++) { [D]::RequestChinese($wh); Start-Sleep -Seconds 1 }
Write-Host "keyboard layout: $([D]::Layout($wh))"
Start-Sleep -Seconds 6   # the model loads in the background

# The window (a large white one, so the IME's windows lie on it), down to just below the lowest
# of the IME's windows.
function Shot($name) {
  Start-Sleep -Milliseconds 900
  $r = [D]::Rect($wh)
  $b = $r.T + 150
  foreach ($p in [D]::Popups([uint32]$wp.Id)) { $b = [Math]::Max($b, $p.B + 14) }
  $b = [Math]::Min($b, $r.B - 8)
  $path = Join-Path $Out "$name.png"
  [D]::Shot($path, $r.L + 8, $r.T, $r.Rt - 8, $b)
  Write-Host "screenshot $name.png"
}
function Clear {
  [D]::Tap(0x1B); [D]::Tap(0x1B)   # no composition or list left
  Start-Sleep -Milliseconds 300
  Set-Content $flag 'x'
  for ($i = 0; $i -lt 30 -and (Test-Path $flag); $i++) { Start-Sleep -Milliseconds 100 }
  Start-Sleep -Milliseconds 300
}
function FirstCandidate {
  $p = [D]::Popups([uint32]$wp.Id) | Sort-Object { ($_.Rt - $_.L) * ($_.B - $_.T) } -Descending | Select-Object -First 1
  return $p
}

$sentence = 'rup wu0 wu0 fu4cp3cl3'   # jin tian tian qi hen hao

# 1. A whole sentence converted as it is typed (underlined while composing).
Clear; [D]::Type($sentence); Shot '01-sentence'
# 2. Correcting a word: caret on it, Down opens its candidates.
[D]::Tap(0x24); [D]::Tap(0x28); Shot '02-candidates'
# 3. Right-click on a candidate: its actions.
$p = FirstCandidate
if ($p) { [D]::RightClick($p.L + 40, $p.T + 60); [D]::MoveMouse(1000, 740); Shot '03-candidate-actions' }
[D]::Tap(0x1B); [D]::Tap(0x1B); [D]::Tap(0x0D); [D]::Tap(0x0D)
# 4. Reconversion: the committed text back into the composition (Ctrl+Alt+R).
[D]::Tap(0x25)   # Left: caret after hao, before the line break
[D]::Chord([uint16[]](0x11, 0x12), 0x52); Shot '04-reconvert'
[D]::Tap(0x1B); [D]::Tap(0x1B)
# 5. Symbol menu (`): categories, then the engineering symbols as a grid.
Clear; [D]::Type('`'); Shot '05-symbols'
[D]::Type('4'); Shot '06-symbols-grid'   # 4: engineering symbols
[D]::Tap(0x1B); [D]::Tap(0x1B); [D]::Tap(0x1B)
# 6. Brackets and punctuation list (Ctrl+[).
Clear; [D]::Chord([uint16[]](0x11), 0xDB); Shot '07-brackets'
[D]::Tap(0x1B); [D]::Tap(0x1B)
# 7. Bracket pairs: ( gives a pair with the caret inside.
Clear; [D]::Type('('); [D]::Type('su3cl3'); Shot '08-bracket-pair'
[D]::Tap(0x1B); [D]::Tap(0x1B)
# 8. Numbers: Down on a number offers Chinese numerals.
Clear; [D]::Type('12345'); [D]::Tap(0x28); Shot '09-numbers'
[D]::Tap(0x1B); [D]::Tap(0x1B)
# 9. Mixed English: letters that spell no Bopomofo stay English.
Clear; [D]::Type('release2jo4187'); Shot '10-mixed-english'   # release + dui ba
[D]::Tap(0x1B); [D]::Tap(0x1B)
# 10. Bopomofo as typed (Up).
Clear; [D]::Type('su3cl3'); [D]::Tap(0x26); Shot '11-bopomofo'
# 11. Enlarged glyph under the mouse.
Clear; [D]::Type('ej/4qup3'); [D]::Tap(0x28)
$p = FirstCandidate
if ($p) { [D]::MoveMouse($p.L + 40, $p.T + 60); Shot '12-zoom'; [D]::MoveMouse(1000, 740) }
# 12. A word chosen once is used in other sentences: gong pin corrected, then gei wo gong pin.
[D]::Type('2'); [D]::Tap(0x0D)   # the second candidate, committed
Clear; [D]::Type('eo3ji3ej/4qup3'); Shot '13-learned'
[D]::Tap(0x1B); [D]::Tap(0x1B)

Stop-Process -Id $wp.Id -Force -ErrorAction SilentlyContinue

Get-ChildItem $Out | Select-Object Name, Length
