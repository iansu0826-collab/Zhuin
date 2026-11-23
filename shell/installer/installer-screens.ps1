<#
.SYNOPSIS  Runs the installer with its full user interface and takes a screenshot of every page
           (CI; the pictures go to the windows-build branch next to the candidate window previews):
             1. first install: welcome, ready, finished, then the quick start page it opens
             2. upgrade while a program holds the old version: finished, then the list of
                programs still using the old version (answered "No": nothing is restarted)
             3. installing the older version again: the error, then the failure page
           Then uninstalls. Pages are recognised by their buttons, pressed with real key presses.
.PARAMETER Msi      the MSI to test
.PARAMETER NextMsi  a newer build of it (for the upgrade)
.PARAMETER Out      folder for the screenshots
#>
param([Parameter(Mandatory)] [string] $Msi, [Parameter(Mandatory)] [string] $NextMsi, [Parameter(Mandatory)] [string] $Out)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force $Out | Out-Null
$Msi = (Resolve-Path $Msi).Path
$NextMsi = (Resolve-Path $NextMsi).Path
$fail = 0
function Check($name, $ok) { if ($ok) { Write-Host "PASS  $name" } else { Write-Host "FAIL  $name"; $script:fail++ } }

Add-Type -ReferencedAssemblies System.Drawing, System.Windows.Forms -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
public static class U {
  [StructLayout(LayoutKind.Sequential)] struct KEYBDINPUT { public ushort wVk, wScan; public uint dwFlags, time; public IntPtr dwExtraInfo; }
  [StructLayout(LayoutKind.Explicit, Size = 40)] struct INPUT { [FieldOffset(0)] public uint type; [FieldOffset(8)] public KEYBDINPUT ki; }
  [DllImport("user32.dll")] static extern uint SendInput(uint n, INPUT[] i, int size);
  [DllImport("user32.dll")] static extern uint MapVirtualKey(uint code, uint type);
  [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] static extern bool BringWindowToTop(IntPtr h);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] static extern bool IsWindowEnabled(IntPtr h);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] static extern bool AttachThreadInput(uint a, uint b, bool attach);
  [DllImport("kernel32.dll")] static extern uint GetCurrentThreadId();
  [DllImport("kernel32.dll")] static extern void Sleep(uint ms);
  delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc f, IntPtr l);
  [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr parent, EnumProc f, IntPtr l);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowText(IntPtr h, StringBuilder s, int n);

  static void Key(ushort vk, bool up) {
    var i = new INPUT[1];
    i[0].type = 1; i[0].ki.wVk = vk; i[0].ki.wScan = (ushort)MapVirtualKey(vk, 0); i[0].ki.dwFlags = up ? 2u : 0u;
    SendInput(1, i, Marshal.SizeOf(typeof(INPUT)));
    Sleep(40);
  }
  public static void Tap(ushort vk) { Key(vk, false); Key(vk, true); Sleep(100); }
  public static void Focus(IntPtr h) {
    uint pid;
    uint fg = GetWindowThreadProcessId(GetForegroundWindow(), out pid), me = GetCurrentThreadId();
    AttachThreadInput(me, fg, true);
    BringWindowToTop(h);
    SetForegroundWindow(h);
    AttachThreadInput(me, fg, false);
    Sleep(400);
  }
  static string Text(IntPtr h) { var sb = new StringBuilder(512); GetWindowText(h, sb, 512); return sb.ToString(); }
  static string Class(IntPtr h) { var sb = new StringBuilder(128); GetClassName(h, sb, 128); return sb.ToString(); }
  // Visible top-level windows of the given class, with the texts of their controls (only the
  // buttons if buttonsOnly; disabled ones marked "(off)").
  public static List<Tuple<IntPtr, string>> Windows(string cls, bool buttonsOnly) {
    var found = new List<Tuple<IntPtr, string>>();
    EnumWindows(delegate(IntPtr h, IntPtr l) {
      if (!IsWindowVisible(h) || (cls.Length > 0 && Class(h) != cls)) return true;
      var texts = new StringBuilder(Text(h));
      EnumChildWindows(h, delegate(IntPtr c, IntPtr l2) {
        if (IsWindowVisible(c) && (!buttonsOnly || Class(c) == "Button"))
          texts.Append("|").Append(IsWindowEnabled(c) ? "" : "(off)").Append(Text(c));
        return true;
      }, IntPtr.Zero);
      found.Add(Tuple.Create(h, texts.ToString()));
      return true;
    }, IntPtr.Zero);
    return found;
  }
  public static void Screenshot(string path) {
    var b = System.Windows.Forms.Screen.PrimaryScreen.Bounds;
    using (var bmp = new System.Drawing.Bitmap(b.Width, b.Height)) {
      using (var g = System.Drawing.Graphics.FromImage(bmp)) g.CopyFromScreen(b.Location, System.Drawing.Point.Empty, b.Size);
      bmp.Save(path, System.Drawing.Imaging.ImageFormat.Png);
    }
  }
}
"@

$next = [regex]::Unescape('\u4e0b\u4e00\u6b65')       # Next
$install = [regex]::Unescape('\u5b89\u88dd')          # Install
$finish = [regex]::Unescape('\u5b8c\u6210')           # Finish
$ok = [regex]::Unescape('\u78ba\u5b9a')               # OK
# An installer page (class MsiDialogCloseClass / MsiDialogNoCloseClass) with an enabled button
# whose text contains $button (buttons only: page titles contain words like "install" too);
# waits up to $seconds.
function WaitPage($button, $seconds = 120) {
  $until = (Get-Date).AddSeconds($seconds)
  while ((Get-Date) -lt $until) {
    foreach ($cls in 'MsiDialogCloseClass', 'MsiDialogNoCloseClass') {
      foreach ($w in [U]::Windows($cls, $true)) {
        if (@($w.Item2 -split '\|' | Select-Object -Skip 1 | Where-Object { $_ -notlike '(off)*' -and $_ -like "*$button*" }).Count) { return $w }
      }
    }
    Start-Sleep -Milliseconds 300
  }
  return $null
}
# A message box (#32770) whose text contains $text.
function WaitBox($text, $seconds = 60) {
  $until = (Get-Date).AddSeconds($seconds)
  while ((Get-Date) -lt $until) {
    foreach ($w in [U]::Windows('#32770', $false)) { if ($w.Item2 -like "*$text*") { return $w } }
    Start-Sleep -Milliseconds 300
  }
  return $null
}
function Shot($name) { Start-Sleep -Milliseconds 800; [U]::Screenshot((Join-Path $Out "installer-$name.png")); Write-Host "      screenshot installer-$name.png" }
function Press($w, $vk) { [U]::Focus($w.Item1); [U]::Tap($vk) }
$ENTER = 0x0D; $N = 0x4E

Write-Host '--- 1. first install'
$p = Start-Process msiexec.exe -ArgumentList '/i', "`"$Msi`"" -PassThru
$null = $p.Handle  # keeps the exit code
$w = WaitPage $next
Check 'welcome page' ($null -ne $w)
if ($w) { Write-Host "      $($w.Item2)"; Shot '1-welcome'; Press $w $ENTER }
$w = WaitPage $install
Check 'ready page' ($null -ne $w)
if ($w) { Shot '2-ready'; Press $w $ENTER }
$w = WaitPage $finish 300
Check 'finished page' ($null -ne $w)
if ($w) { Write-Host "      $($w.Item2)"; Shot '3-finished'; Press $w $ENTER }
$p.WaitForExit(60000) | Out-Null
Check "first install exit code ($($p.ExitCode))" ($p.ExitCode -eq 0)
$s = $null
for ($i = 0; $i -lt 40 -and -not $s; $i++) { Start-Sleep -Milliseconds 500; $s = Get-Process zhuin_settings -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1 }
Check 'the quick start page opened after the first install' ($null -ne $s)
if ($s) { Start-Sleep -Seconds 2; Shot '4-quick-start'; Stop-Process -Id $s.Id -Force }

Write-Host '--- 2. upgrade while a program holds the old version'
$explorerBefore = $null -ne (Get-Process explorer -ErrorAction SilentlyContinue)
$clsid = '{6365A6CA-0250-43D3-9E36-62347A588B14}'
$dest = Split-Path (Split-Path (Get-ItemProperty "Registry::HKEY_CLASSES_ROOT\CLSID\$clsid\InprocServer32").'(default)')
$holder = Join-Path $env:RUNNER_TEMP 'zhuin-ui-holder.ps1'
@"
Add-Type -Name K -Namespace W -MemberDefinition '[System.Runtime.InteropServices.DllImport("kernel32", CharSet = System.Runtime.InteropServices.CharSet.Unicode)] public static extern System.IntPtr LoadLibraryW(string p);'
[W.K]::LoadLibraryW('$dest\x64\zhuin_ffi.dll') | Out-Null
Start-Sleep -Seconds 600
"@ | Set-Content $holder
$hold = Start-Process pwsh -ArgumentList '-NoProfile', '-File', "`"$holder`"" -PassThru
# And a program with a window holding it (offered in the list with a check box).
$holder2 = Join-Path $env:RUNNER_TEMP 'zhuin-ui-holder2.ps1'
@"
Add-Type -AssemblyName System.Windows.Forms
Add-Type -Name K -Namespace W -MemberDefinition '[System.Runtime.InteropServices.DllImport("kernel32", CharSet = System.Runtime.InteropServices.CharSet.Unicode)] public static extern System.IntPtr LoadLibraryW(string p);'
[W.K]::LoadLibraryW('$dest\x64\zhuin_ffi.dll') | Out-Null
`$f = New-Object System.Windows.Forms.Form
`$f.Text = 'Holder'; `$f.Width = 300; `$f.Height = 120
[void]`$f.ShowDialog()
"@ | Set-Content $holder2
$hostExe = Join-Path $env:RUNNER_TEMP 'zhuinholder.exe'
Copy-Item "$env:WINDIR\System32\WindowsPowerShell\v1.0\powershell.exe" $hostExe -Force
$hold2 = Start-Process $hostExe -ArgumentList '-NoProfile', '-STA', '-ExecutionPolicy', 'Bypass', '-File', "`"$holder2`"" -PassThru
Start-Sleep -Seconds 6
$m2 = @(try { (Get-Process -Id $hold2.Id).Modules | Where-Object { $_.ModuleName -like 'zhuin*' } | ForEach-Object { $_.FileName } } catch { "error: $_" })
Write-Host "INFO  holder with a window: running=$(-not $hold2.HasExited) modules: $($m2 -join ', ')"
Start-Sleep -Seconds 4
$p = Start-Process msiexec.exe -ArgumentList '/i', "`"$NextMsi`"" -PassThru
$null = $p.Handle
$w = WaitPage $next
if ($w) { Shot '5-upgrade-welcome'; Press $w $ENTER }
$w = WaitPage $install
if ($w) { Press $w $ENTER }
$w = WaitPage $finish 300
Check 'upgrade finished page' ($null -ne $w)
if ($w) { Write-Host "      $($w.Item2)"; Shot '6-upgrade-finished'; Press $w $ENTER }
$box = WaitBox 'Zhuin' 30
Check 'the list of programs still using the old version' ($null -ne $box)
if ($box) { Check 'programs with a window are offered with check boxes' ($box.Item2 -match '\(&R\)') }
if ($box) {
  Write-Host "      $($box.Item2)"
  Shot '7-upgrade-programs'
  # "No" if it asks, else OK: nothing is closed or restarted here.
  if ($box.Item2 -match '\(&N\)|\|No') { Press $box $N } else { Press $box $ENTER }
}
$p.WaitForExit(60000) | Out-Null
Check "upgrade exit code ($($p.ExitCode))" ($p.ExitCode -eq 0)
if ($explorerBefore) { Check 'File Explorer still running' ($null -ne (Get-Process explorer -ErrorAction SilentlyContinue)) }
else { Write-Host 'INFO  no File Explorer on this machine' }
Stop-Process -Id $hold.Id -Force -ErrorAction SilentlyContinue
Stop-Process -Id $hold2.Id -Force -ErrorAction SilentlyContinue

Write-Host '--- 3. installing the older version again: failure page'
$p = Start-Process msiexec.exe -ArgumentList '/i', "`"$Msi`"" -PassThru
$null = $p.Handle  # keeps the exit code
# The error ("a newer version is installed") is an installer page with an OK button.
$w = WaitPage $ok 60
Check 'downgrade error' ($null -ne $w)
if ($w) { Write-Host "      $($w.Item2)"; Shot '8-downgrade-error'; Press $w $ENTER }
$w = WaitPage $finish 60
Check 'failure page' ($null -ne $w)
if ($w) { Write-Host "      $($w.Item2)"; Shot '9-failure'; Press $w $ENTER }
$p.WaitForExit(60000) | Out-Null

Write-Host '--- uninstall'
$p = Start-Process msiexec.exe -ArgumentList '/x', "`"$NextMsi`"", '/qn', '/norestart' -Wait -PassThru
Check "uninstall exit code ($($p.ExitCode))" ($p.ExitCode -eq 0 -or $p.ExitCode -eq 3010)
Get-Process zhuin_settings -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
if ($fail -gt 0) { Write-Host "`n$fail check(s) failed."; exit 1 }
Write-Host "`nAll installer page checks passed."
