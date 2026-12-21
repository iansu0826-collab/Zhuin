<#
.SYNOPSIS  End-to-end typing test (CI): with Zhuin installed, make it the default input method,
           type Bopomofo keys into Notepad as real key presses (SendInput), and read back what
           Notepad received. Then the same in a WPF text box (full TSF), where the text is also
           reconverted (Ctrl+Alt+R) and a cancelled reconversion must leave it unchanged.
.PARAMETER Settings  zhuin_settings.exe of the installed version
.PARAMETER Keys      Dachen keys to type (default: the sentence jin tian tian qi hen hao with the sample model)
.PARAMETER Expect    text Notepad must contain afterwards
.PARAMETER Shot      screenshot written when a check fails
#>
param(
  [Parameter(Mandatory)] [string] $Settings,
  [string] $Keys = 'rup wu0 wu0 fu4cp3cl3',
  [string] $Expect = ([regex]::Unescape('\u4eca\u5929\u5929\u6c23\u5f88\u597d')),  # jin tian tian qi hen hao (escaped: PS 5.1 reads ANSI)
  [string] $Shot = (Join-Path $env:RUNNER_TEMP 'typing-test.png'),
  [string] $Out = '',  # folder for the Start search screenshots (search-*.png)
  [string] $UpgradeMsi = ''  # a newer build: installed while the WPF window stays open (engine switch without restart)
)
$ErrorActionPreference = 'Stop'
$fail = 0
function Check($name, $ok) { if ($ok) { Write-Host "PASS  $name" } else { Write-Host "FAIL  $name"; $script:fail++ } }

Add-Type -ReferencedAssemblies System.Drawing, System.Windows.Forms -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
public static class T {
  [StructLayout(LayoutKind.Sequential)] struct KEYBDINPUT { public ushort wVk, wScan; public uint dwFlags, time; public IntPtr dwExtraInfo; }
  // 64-bit layout: the union is as large as MOUSEINPUT (32 bytes), so INPUT is 40 bytes.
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
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr SendMessage(IntPtr h, uint msg, IntPtr w, StringBuilder l);
  [DllImport("user32.dll")] static extern IntPtr SendMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] public static extern bool WritePrivateProfileString(string section, string key, string value, string file);
  delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr parent, EnumProc f, IntPtr l);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr h, StringBuilder s, int n);

  static void Key(ushort vk, bool up) {
    var i = new INPUT[1];
    i[0].type = 1;
    i[0].ki.wVk = vk;
    i[0].ki.wScan = (ushort)MapVirtualKey(vk, 0);
    i[0].ki.dwFlags = up ? 2u : 0u;
    if (SendInput(1, i, Marshal.SizeOf(typeof(INPUT))) != 1) throw new Exception("SendInput failed: " + Marshal.GetLastWin32Error());
    Sleep(30);
  }
  public static void Tap(ushort vk) { Key(vk, false); Key(vk, true); Sleep(40); }
  public static void Chord(ushort[] mods, ushort vk) {
    foreach (var m in mods) Key(m, false);
    Tap(vk);
    for (int k = mods.Length - 1; k >= 0; k--) Key(mods[k], true);
    Sleep(200);
  }
  // Keys as the keyboard sends them (virtual keys, no Unicode packets): what the IME sees.
  public static void Type(string keys) {
    foreach (char c in keys) {
      short s = VkKeyScan(c);
      if (s == -1) throw new Exception("no key for " + c);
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
    Tap(0x12);  // a key press allows the foreground change
    BringWindowToTop(h);
    bool ok = SetForegroundWindow(h);
    AttachThreadInput(me, fg, false);
    Sleep(500);
    Tap(0x1B);  // the lone Alt above may have put the menu bar in keyboard mode: leave it
    return ok && GetForegroundWindow() == h;
  }
  public static string Layout(IntPtr h) {
    uint pid;
    return GetKeyboardLayout(GetWindowThreadProcessId(h, out pid)).ToInt64().ToString("X8");
  }
  public static void RequestChinese(IntPtr h) { PostMessage(h, 0x50, IntPtr.Zero, new IntPtr(0x04040404)); }  // WM_INPUTLANGCHANGEREQUEST
  // The text control of Notepad (classic: Edit; Windows 11: RichEditD2DPT).
  public static IntPtr Editor(IntPtr top) {
    IntPtr found = IntPtr.Zero;
    EnumChildWindows(top, delegate(IntPtr h, IntPtr l) {
      var sb = new StringBuilder(64);
      GetClassName(h, sb, 64);
      string c = sb.ToString();
      if (c == "Edit" || c.StartsWith("RichEdit")) { found = h; return false; }
      return true;
    }, IntPtr.Zero);
    return found;
  }
  public static string Selection(IntPtr edit) {
    var a = Marshal.AllocHGlobal(8);
    try {
      SendMessage(edit, 0xB0, a, new IntPtr(a.ToInt64() + 4));  // EM_GETSEL
      return Marshal.ReadInt32(a) + ".." + Marshal.ReadInt32(a, 4);
    } finally { Marshal.FreeHGlobal(a); }
  }
  public static string Text(IntPtr edit) {
    int n = SendMessage(edit, 0x0E, IntPtr.Zero, IntPtr.Zero).ToInt32();  // WM_GETTEXTLENGTH
    var sb = new StringBuilder(n + 1);
    SendMessage(edit, 0x0D, new IntPtr(n + 1), sb);  // WM_GETTEXT
    return sb.ToString();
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

# A user word for the Start search test (dian4 ying3 written with another first character), against the sample model's usual word.
# Written before Notepad runs: the IME in an ordinary program lets sandboxed programs read it.
$userDir = Join-Path $env:APPDATA 'Zhuin'
New-Item -ItemType Directory -Force $userDir | Out-Null
$shopMovie = [regex]::Unescape('\u5e97\u5f71')     # the user word
$movie = [regex]::Unescape('\u96fb\u5f71')         # the lexicon word
[IO.File]::AppendAllText((Join-Path $userDir 'user_words.tsv'), $shopMovie + "`t" + [regex]::Unescape('\u3109\u3127\u3122\u02cb \u3127\u3125\u02c7') + "`r`n", (New-Object Text.UTF8Encoding $false))
# The IME's diagnostic log (zhuin-trace.log in each program's temporary folder), shown at the end.
[void][T]::WritePrivateProfileString('Zhuin', 'Trace', '1', (Join-Path $userDir 'settings.ini'))
# An ordinary program's IME lets sandboxed programs (Start search) read these two files. Elevated programs
# do not (0.19.4), and on the CI machine every program is elevated: the same read access is given here.
foreach ($f in 'settings.ini', 'user_words.tsv') {
  & icacls (Join-Path $userDir $f) /grant '*S-1-15-2-1:(R)' '*S-1-15-2-2:(R)' | Out-Null
  Check "sandboxed programs may read $f" ($LASTEXITCODE -eq 0)
}
function ShowTrace {
  $logs = @(Get-Item (Join-Path $env:TEMP 'zhuin-trace.log') -ErrorAction SilentlyContinue) +
          @(Get-ChildItem (Join-Path $env:LOCALAPPDATA 'Packages\*\AC\Temp\zhuin-trace.log') -ErrorAction SilentlyContinue)
  foreach ($l in $logs) {
    Write-Host "--- trace: $($l.FullName)"
    Get-Content $l.FullName -Encoding UTF8 -Tail 60 | ForEach-Object { Write-Host "  $_" }
  }
  if ($logs.Count -eq 0) { Write-Host '--- trace: no zhuin-trace.log found' }
}
trap { Write-Host "ERROR  $_"; ShowTrace; exit 1 }

Write-Host '--- make Zhuin the default input method'
$p = Start-Process $Settings -ArgumentList '/default' -Wait -PassThru
Check "zhuin_settings /default ($($p.ExitCode))" ($p.ExitCode -eq 0)
Write-Host "INFO  default input method: $((Get-WinDefaultInputMethodOverride) -join ' ')"

Write-Host '--- Notepad'
$np = Start-Process notepad.exe -PassThru
$np.WaitForInputIdle(10000) | Out-Null
$h = [IntPtr]::Zero
for ($i = 0; $i -lt 50 -and $h -eq [IntPtr]::Zero; $i++) { Start-Sleep -Milliseconds 200; $np.Refresh(); $h = $np.MainWindowHandle }
Check 'Notepad window' ($h -ne [IntPtr]::Zero)
$edit = [T]::Editor($h)
Check 'Notepad text control' ($edit -ne [IntPtr]::Zero)
Check 'Notepad in the foreground' ([T]::Focus($h))
$layout = [T]::Layout($h)
if (-not $layout.EndsWith('0404')) { [T]::RequestChinese($h); Start-Sleep -Seconds 1; $layout = [T]::Layout($h) }
Write-Host "INFO  Notepad keyboard layout: $layout"
Check 'Notepad uses a Traditional Chinese input method' ($layout.EndsWith('0404'))

Write-Host "--- type '$Keys' and Enter"
Start-Sleep -Seconds 2   # the IME loads the model in the background after the focus change
[T]::Type($Keys)
Start-Sleep -Milliseconds 500
[T]::Tap(0x0D)
Start-Sleep -Seconds 1
$text = [T]::Text($edit)
Write-Host "INFO  Notepad text: '$text'"
Check "Notepad received '$Expect'" ($text -eq $Expect)

Stop-Process -Id $np.Id -Force -ErrorAction SilentlyContinue

# The classic Notepad is an IMM32 program: TSF sees only the composition, not the text around
# it, so reconversion and the text before the caret need a program with full TSF support.
Write-Host '--- WPF text box (full TSF): type, reconvert (Ctrl+Alt+R), cancel and commit'
$state = Join-Path $env:TEMP 'zhuin-wpf-state.txt'
$helper = Join-Path $env:TEMP 'zhuin-wpf.ps1'
Remove-Item $state -ErrorAction SilentlyContinue
@"
Add-Type -AssemblyName PresentationFramework
`$w = New-Object System.Windows.Window
`$w.Title = 'ZhuinTypingTest'; `$w.Width = 700; `$w.Height = 220
`$tb = New-Object System.Windows.Controls.TextBox
`$tb.FontSize = 24; `$tb.AcceptsReturn = `$true   # a stray Enter shows up as a line break
`$w.Content = `$tb
`$t = New-Object System.Windows.Threading.DispatcherTimer
`$t.Interval = [TimeSpan]::FromMilliseconds(150)
`$t.Add_Tick({ [IO.File]::WriteAllText('$state', `$tb.Text, (New-Object Text.UTF8Encoding `$false)) })
`$t.Start()
`$w.Add_ContentRendered({ `$tb.Focus() | Out-Null })
`$w.ShowDialog() | Out-Null
"@ | Set-Content $helper -Encoding ASCII
# A renamed copy of Windows PowerShell hosts the window: Zhuin starts powershell.exe in English
# (terminals do), which is not what this test is about.
$host2 = Join-Path $env:TEMP 'zhuinwpfhost.exe'
Copy-Item "$env:WINDIR\System32\WindowsPowerShell\v1.0\powershell.exe" $host2 -Force
$wp = Start-Process $host2 -ArgumentList '-NoProfile', '-STA', '-ExecutionPolicy', 'Bypass', '-File', "`"$helper`"" -PassThru
$wh = [IntPtr]::Zero
# [NullString]::Value: `$null would become an empty class name
for ($i = 0; $i -lt 300 -and $wh -eq [IntPtr]::Zero; $i++) { Start-Sleep -Milliseconds 200; $wh = [T]::FindWindow([NullString]::Value, 'ZhuinTypingTest') }
Check 'WPF window' ($wh -ne [IntPtr]::Zero)
Start-Sleep -Seconds 2   # the text box takes the focus once the window has rendered
Check 'WPF window in the foreground' ([T]::Focus($wh))
for ($i = 0; $i -lt 5 -and -not ([T]::Layout($wh)).EndsWith('0404'); $i++) { [T]::RequestChinese($wh); Start-Sleep -Seconds 1 }
Write-Host "INFO  WPF keyboard layout: $([T]::Layout($wh))"
Check 'WPF window uses a Traditional Chinese input method' (([T]::Layout($wh)).EndsWith('0404'))
function WpfText {
  Start-Sleep -Milliseconds 700
  for ($i = 0; $i -lt 10; $i++) {  # the window rewrites the file every 150 ms
    try { if (Test-Path $state) { return [IO.File]::ReadAllText($state) } else { return '' } } catch { Start-Sleep -Milliseconds 50 }
  }
  return ''
}
Start-Sleep -Seconds 1
[T]::Type($Keys)
[T]::Tap(0x0D)
$t1 = WpfText
Write-Host "INFO  text: '$t1'"
Check "WPF text box received '$Expect'" ($t1 -eq $Expect)
$mods = (Get-Process -Id $wp.Id).Modules | Where-Object { $_.ModuleName -like 'zhuin_*' } | ForEach-Object { $_.ModuleName }
Write-Host "INFO  Zhuin modules in the WPF process: $($mods -join ', ')"
$modes = Join-Path $env:APPDATA 'Zhuin\app_modes.tsv'
if (Test-Path $modes) { Write-Host "INFO  app_modes.tsv: $((Get-Content $modes) -join ' | ')" }

# Ctrl+Alt+R reconverts the characters before the caret and opens the first word's list; Enter
# takes the highlighted candidate, Enter again commits: unchanged, and no line break (a line
# break means the Enters reached the text box, i.e. nothing was reconverted).
[T]::Chord([uint16[]](0x11, 0x12), 0x52)
Write-Host "INFO  after Ctrl+Alt+R: '$(WpfText)'"
[T]::Tap(0x0D)
[T]::Tap(0x0D)
$t2 = WpfText
Write-Host "INFO  after Enter, Enter: '$t2'"
Check 'reconversion takes the Enters and keeps the text' ($t2 -eq $Expect)

# Esc closes the list, Esc again cancels the reconversion: the text stays as it was.
[T]::Chord([uint16[]](0x11, 0x12), 0x52)
[T]::Tap(0x1B)
[T]::Tap(0x1B)
$t3 = WpfText
Write-Host "INFO  after Ctrl+Alt+R, Esc, Esc: '$t3'"
Check 'cancelling a reconversion keeps the text' ($t3 -eq $Expect)
[T]::Tap(0x0D)
$t4 = WpfText
Check 'after the cancel, Enter reaches the text box again' ($t4 -eq "$Expect`r`n" -or $t4 -eq "$Expect`n")

# Setting 選取組字區的字加入自訂詞彙: Shift+Left twice selects ni hao while composing, Enter commits
# and adds it to user_words.tsv with the typed reading.
Write-Host '--- Shift+arrows select while composing; Enter adds the selection as a user word'
$ini = Join-Path $userDir 'settings.ini'
[void][T]::WritePrivateProfileString('Zhuin', 'SelectToWord', '1', $ini)
Start-Sleep -Seconds 1
$nh = [regex]::Unescape('\u4f60\u597d')
[T]::Type('su3cl3')
[T]::Chord([uint16[]](0x10), 0x25)
[T]::Chord([uint16[]](0x10), 0x25)
Start-Sleep -Milliseconds 500
[T]::Tap(0x0D)
Start-Sleep -Milliseconds 800
$words = [IO.File]::ReadAllText((Join-Path $userDir 'user_words.tsv'), [Text.Encoding]::UTF8)
Write-Host "INFO  user_words.tsv: $($words -replace "`r?`n", ' | ')"
Check 'Enter added the selection to user_words.tsv' ($words -match ($nh + "\t" + [regex]::Unescape('\u310b\u3127\u02c7 \u310f\u3120\u02c7')))
$t5 = WpfText
Check 'the text was committed as usual' ($t5.EndsWith($nh))
[void][T]::WritePrivateProfileString('Zhuin', 'SelectToWord', '0', $ini)
[T]::Tap(0x0D)

# Brackets and quotes come in pairs in every mode, the caret between them; a closing key typed
# right before the added partner steps over it. Chinese mode starts in half-width by default.
Write-Host '--- Brackets and quotes in pairs (Chinese half/full width, English half/full width)'
# The last characters of the text box. A busy machine shows them late: wait up to 5 s for $want.
function Tail($n, $want) {
  $until = (Get-Date).AddSeconds(5)
  do {
    $t = WpfText
    $end = if ($t.Length -ge $n) { $t.Substring($t.Length - $n) } else { $t }
  } while ($end -ne $want -and (Get-Date) -lt $until)
  Write-Host "INFO  text: '$t'"
  $end
}
[T]::Tap(0x20)                       # Space in default Chinese half-width: half-width space
Check 'Chinese half width (default): Space gives ASCII space' ((Tail 1 ' ') -eq ' ')
[T]::Type('(')
[T]::Tap(0x0D)                       # committed: the caret stays between the brackets
Check 'Chinese half width: ( gives ()' ((Tail 2 '()') -eq '()')
[T]::Tap(0x23)                       # End: past )
[T]::Chord([uint16[]](0x10), 0x20)   # Shift+Space: Chinese, full width
[T]::Tap(0x20)                       # Space with nothing composed: the full-width space
Check 'Chinese full width: Space gives U+3000' ((Tail 1 ([regex]::Unescape('\u3000'))) -eq ([regex]::Unescape('\u3000')))
[T]::Type('A')
Check 'Chinese full width: Shift+A gives full-width A' ((Tail 1 ([regex]::Unescape('\uFF21'))) -eq ([regex]::Unescape('\uFF21')))
[T]::Chord([uint16[]](0x10), 0x20)   # back to half width
[T]::Tap(0x0D)
[T]::Tap(0x10)                       # Shift alone: English
Start-Sleep -Milliseconds 300
[T]::Type('(a')
Check 'English: ( gives () with the caret inside' ((Tail 3 '(a)') -eq '(a)')
[T]::Type(')"b')
Check 'English: ) steps over, " gives ""' ((Tail 6 '(a)"b"') -eq '(a)"b"')
[T]::Type('"[')
Check 'English: " steps over, [ gives []' ((Tail 8 '(a)"b"[]') -eq '(a)"b"[]')
[T]::Tap(0x23)                       # End: past ]
[T]::Chord([uint16[]](0x10), 0x20)   # Shift+Space: English, full width
[T]::Type('(')
Check 'English full width: ( gives a full-width pair' ((Tail 2 ([regex]::Unescape('\uFF08\uFF09'))) -eq ([regex]::Unescape('\uFF08\uFF09')))
[T]::Chord([uint16[]](0x10), 0x20)   # back to half width
[T]::Tap(0x10)                       # back to Chinese

Write-Host '--- Edge (Chromium): where the caret ends after a commit'
# The page shows its text and caret in the window title: "<json text>|<caret>".
$page = Join-Path $env:TEMP 'zhuin-edge.html'
Set-Content $page -Encoding UTF8 -Value @"
<!doctype html><meta charset="utf-8"><title>Z:</title>
<textarea id="t" autofocus style="width:90%;height:200px;font-size:24px"></textarea>
<script>const t=document.getElementById('t');setInterval(()=>{document.title='Z:'+JSON.stringify(t.value)+'|'+t.selectionStart},100);t.focus();</script>
"@
$edgeExe = @("${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe", "$env:ProgramFiles\Microsoft\Edge\Application\msedge.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
$edgeData = Join-Path $env:TEMP 'zhuin-edge-profile'
$edgeOk = $false
if ($edgeExe) {
  Start-Process $edgeExe -ArgumentList "--user-data-dir=`"$edgeData`"", '--no-first-run', '--no-default-browser-check', "--app=file:///$($page -replace '\\','/')" | Out-Null
  $eh = [IntPtr]::Zero
  for ($i = 0; $i -lt 100 -and $eh -eq [IntPtr]::Zero; $i++) {
    Start-Sleep -Milliseconds 300
    $ep = Get-Process msedge -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowTitle -like 'Z:*' } | Select-Object -First 1
    if ($ep) { $eh = $ep.MainWindowHandle }
  }
  $edgeOk = $eh -ne [IntPtr]::Zero
}
Write-Host "INFO  Edge window: $edgeOk"
if ($edgeOk) {
  Start-Sleep -Seconds 2
  [void][T]::Focus($eh)
  for ($i = 0; $i -lt 5 -and -not ([T]::Layout($eh)).EndsWith('0404'); $i++) { [T]::RequestChinese($eh); Start-Sleep -Seconds 1 }
  function EdgeState { Start-Sleep -Milliseconds 600; (Get-Process -Id $ep.Id).MainWindowTitle.Substring(2) }
  function EdgeClear { [T]::Chord([uint16[]](0x11), 0x41); [T]::Tap(0x2E); Start-Sleep -Milliseconds 300 }
  function EdgeCase($name, $want) {
    $until = (Get-Date).AddSeconds(5)   # as Tail: a busy machine shows the text late
    do { $got = EdgeState } while ($got -ne $want -and (Get-Date) -lt $until)
    Write-Host "INFO  edge $name -> $got"; Check "Edge: $name gives $want" ($got -eq $want)
  }
  $nh = [regex]::Unescape('\u4f60\u597d')   # the sample model's su3cl3
  # Default Chinese mode is half-width: symbol keys join the composition (Enter only commits), while
  # Ctrl+punctuation with nothing composed still inserts full-width Chinese punctuation.
  EdgeClear; [T]::Type('su3cl3+'); [T]::Tap(0x0D)
  EdgeCase "half width (default) su3cl3 + Enter" ('"' + $nh + '+\n"|4')   # punctuation commits (the default)
  # With that setting off, symbols and spaces stay in the composition until Enter.
  [void][T]::WritePrivateProfileString('Zhuin', 'CommitOnPunct', '0', $ini)
  Start-Sleep -Seconds 1
  EdgeClear; [T]::Type('su3cl3?'); [T]::Tap(0x1B); EdgeCase "su3cl3 ? Esc (not committed)" '""|0'
  EdgeClear; [T]::Type('su3cl3?'); [T]::Tap(0x0D); EdgeCase "su3cl3 ? Enter" ('"' + $nh + '?"|3')
  EdgeClear; [T]::Type('su3cl3 '); [T]::Tap(0x0D); EdgeCase "su3cl3 Space Enter" ('"' + $nh + ' "|3')
  EdgeClear; [T]::Type('.'); [T]::Tap(0x0D); EdgeCase ". Enter" '"."|1'
  EdgeClear; [T]::Type('b12345678'); [T]::Tap(0x08); [T]::Tap(0x0D); EdgeCase "b12345678 Backspace Enter" '"b1234567"|8'
  # The focus leaves in the middle of a composition: the text stays once, and typing goes on.
  EdgeClear; [T]::Type('su3cl3'); [void][T]::Focus($wh); [void][T]::Focus($eh)
  EdgeCase "su3cl3 and the focus leaves" ('"' + $nh + '"|2')
  [T]::Type('su3cl3'); [T]::Tap(0x0D); EdgeCase "typing goes on" ('"' + $nh + $nh + '"|4')
  [void][T]::WritePrivateProfileString('Zhuin', 'CommitOnPunct', '1', $ini)
  Start-Sleep -Seconds 1
  EdgeClear
  [T]::Chord([uint16[]](0x11), 0xBC); EdgeCase "Ctrl+, alone" ('"' + [regex]::Unescape('\uff0c') + '"|1')
  [T]::Chord([uint16[]](0x11), 0xBE); EdgeCase "Ctrl+. alone" ('"' + [regex]::Unescape('\uff0c\u3002') + '"|2')
  [T]::Chord([uint16[]](0x11), 0xDE); EdgeCase "Ctrl+' alone" ('"' + [regex]::Unescape('\uff0c\u3002\u3001') + '"|3')
  [T]::Chord([uint16[]](0x11, 0x10), 0xBF); EdgeCase "Ctrl+Shift+? alone" ('"' + [regex]::Unescape('\uff0c\u3002\u3001\uff1f') + '"|4')
  # The numeric keypad's + (half-width mode: passed through after the committed text).
  EdgeClear; [T]::Type('su3cl3'); [T]::Tap(0x6B); [T]::Tap(0x0D); EdgeCase "su3cl3 keypad+ Enter" ('"' + $nh + '+\n"|4')
  # Switch to full-width Chinese mode: symbol keys and brackets become full-width.
  [T]::Chord([uint16[]](0x10), 0x20)
  EdgeClear; [T]::Type('su3cl3+'); EdgeCase "su3cl3 +" ('"' + $nh + [regex]::Unescape('\uff0b') + '"|3')
  [T]::Tap(0x0D); EdgeCase "su3cl3 + Enter" ('"' + $nh + [regex]::Unescape('\uff0b') + '\n"|4')
  foreach ($k in '!', '?', ':', '*', '$', '%') {
    EdgeClear; [T]::Type("su3cl3$k"); [T]::Tap(0x0D)
    $st = EdgeState; Write-Host "INFO  edge su3cl3 $k Enter -> $st"
    Check "Edge: su3cl3 $k Enter keeps the caret at the end" ($st.EndsWith('\n"|4'))
  }
  # A bracket pair in full-width mode: the caret stays inside, also when the composition ends (Shift to English).
  EdgeClear; [T]::Type('('); EdgeCase "(" ('"' + [regex]::Unescape('\uff08\uff09') + '"|1')
  [T]::Tap(0x10); Start-Sleep -Milliseconds 300; [T]::Type('ab')
  EdgeCase "( Shift ab" ('"' + [regex]::Unescape('\uff08') + 'ab' + [regex]::Unescape('\uff09') + '"|3')
  [T]::Tap(0x10); Start-Sleep -Milliseconds 300
  # Enter after text inside the pair finishes it (0.16.0): the caret goes after the closing bracket; so does typing ).
  EdgeClear; [T]::Type('(su3'); [T]::Tap(0x0D); EdgeCase "( su3 Enter" ('"' + [regex]::Unescape('\uff08\u4f60\uff09') + '"|3')
  EdgeClear; [T]::Type('(su3)'); EdgeCase "( su3 )" ('"' + [regex]::Unescape('\uff08\u4f60\uff09') + '"|3')
  [T]::Chord([uint16[]](0x10), 0x20)   # back to half width
  Stop-Process -Id $ep.Id -Force -ErrorAction SilentlyContinue
  Get-Process msedge -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
}

# Excel (where installed): the first key opens the cell's editor, which ends the composition.
$xl = try { New-Object -ComObject Excel.Application } catch { $null }
Write-Host "--- Excel: $(if ($xl) { $xl.Version } else { 'not installed, skipped' })"
if ($xl) {
  $xl.Visible = $true; $xl.DisplayAlerts = $false
  $book = $xl.Workbooks.Add(); $sheet = $book.ActiveSheet
  $nh = [regex]::Unescape('\u4f60\u597d')
  $xh = [IntPtr]$xl.Hwnd
  Check 'Excel in the foreground' ([T]::Focus($xh))
  for ($i = 0; $i -lt 5 -and -not ([T]::Layout($xh)).EndsWith('0404'); $i++) { [T]::RequestChinese($xh); Start-Sleep -Seconds 1 }
  Start-Sleep -Seconds 2
  $sheet.Cells.Item(2, 1).Value2 = 'old'
  foreach ($row in 1..4) {   # an empty cell, one with content, and two more in the same session
    $sheet.Cells.Item($row, 1).Select() | Out-Null
    [T]::Type('su3cl3'); [T]::Tap(0x0D); [T]::Tap(0x0D); Start-Sleep -Milliseconds 500
    $got = "$($sheet.Cells.Item($row, 1).Value2)"
    Check "Excel A$row received '$nh' (got '$got')" ($got -eq $nh)
  }
  $sheet.Cells.Item(5, 1).Value2 = 'x'; $sheet.Cells.Item(5, 1).Select() | Out-Null
  [T]::Tap(0x71); [T]::Type('su3cl3'); [T]::Tap(0x0D); [T]::Tap(0x0D); Start-Sleep -Milliseconds 500   # F2
  Check "Excel F2 appends (got '$($sheet.Cells.Item(5, 1).Value2)')" ("$($sheet.Cells.Item(5, 1).Value2)" -eq "x$nh")
  $book.Close($false); $xl.Quit()
}

if ($UpgradeMsi) {
  # Upgrade while the WPF window is open: its IME (the old DLL) switches to the new version's
  # engine at the next focus change / word, without restarting the program.
  Write-Host '--- upgrade while the WPF window is open: the new engine without a restart'
  $p = Start-Process msiexec.exe -ArgumentList '/i', "`"$((Resolve-Path $UpgradeMsi).Path)`"", '/qn', '/norestart' -Wait -PassThru
  Check "upgrade exit code ($($p.ExitCode))" ($p.ExitCode -eq 0 -or $p.ExitCode -eq 3010)
  $newDir = Split-Path (Get-ItemProperty 'Registry::HKEY_CLASSES_ROOT\CLSID\{6365A6CA-0250-43D3-9E36-62347A588B14}\InprocServer32').'(default)'
  Write-Host "INFO  new version: $newDir"
  $np2 = Start-Process notepad.exe -PassThru   # another window, then back: focus changes
  $np2.WaitForInputIdle(10000) | Out-Null
  Start-Sleep -Seconds 1
  [void][T]::Focus($wh)
  Stop-Process -Id $np2.Id -Force -ErrorAction SilentlyContinue
  [void][T]::Focus($wh)
  Start-Sleep -Seconds 6  # the new engine opens in the background
  [T]::Type($Keys)
  [T]::Tap(0x0D)
  Start-Sleep -Seconds 1
  [T]::Type($Keys)
  [T]::Tap(0x0D)
  $t6 = WpfText
  Write-Host "INFO  text after the switch: '$($t6.Substring([Math]::Max(0, $t6.Length - 40)))'"
  $mods = @((Get-Process -Id $wp.Id).Modules | Where-Object { $_.ModuleName -eq 'zhuin_ffi.dll' } | ForEach-Object { $_.FileName })
  $mods | ForEach-Object { Write-Host "INFO  zhuin_ffi.dll loaded: $_" }
  Check 'the open program uses the new version''s engine' (@($mods | Where-Object { $_ -like "$newDir\*" }).Count -ge 1)
  Check 'typing still works after the switch' ($t6.Contains($Expect + $Expect))   # (Enter only commits)
}

Write-Host '--- Start search (Win+S): the user word, and the candidate list'
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
Add-Type -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
public static class S {
  delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc f, IntPtr l);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] static extern IntPtr GetWindow(IntPtr h, uint cmd);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  [StructLayout(LayoutKind.Sequential)] public struct R { public int L, T, Rt, B; }
  [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out R r);
  // Zhuin candidate windows: "pid visible owner-class rect" for each.
  public static List<string> Candidates() {
    var o = new List<string>();
    EnumWindows(delegate(IntPtr h, IntPtr l) {
      var c = new StringBuilder(64); GetClassName(h, c, 64);
      if (c.ToString() != "ZhuinCandidateWindow") return true;
      uint pid; GetWindowThreadProcessId(h, out pid);
      IntPtr owner = GetWindow(h, 4);  // GW_OWNER
      var oc = new StringBuilder(64); if (owner != IntPtr.Zero) GetClassName(owner, oc, 64);
      R r; GetWindowRect(h, out r);
      o.Add(pid + " visible=" + IsWindowVisible(h) + " owner=" + oc + " rect=" + r.L + "," + r.T + "," + r.Rt + "," + r.B);
      return true;
    }, IntPtr.Zero);
    return o;
  }
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr FindWindowEx(IntPtr parent, IntPtr after, string cls, string title);
  // The visible candidate window of one process: "L,T WxH" or "". Finds the ones above the desktop's
  // windows too (Start search), which EnumWindows skips.
  public static string CandidateOf(uint want) {
    IntPtr h = IntPtr.Zero;
    while ((h = FindWindowEx(IntPtr.Zero, h, "ZhuinCandidateWindow", null)) != IntPtr.Zero) {
      uint pid; GetWindowThreadProcessId(h, out pid);
      R r;
      if (pid == want && IsWindowVisible(h) && GetWindowRect(h, out r)) return r.L + "," + r.T + " " + (r.Rt - r.L) + "x" + (r.B - r.T);
    }
    return "";
  }
}
"@
# The symbol menu opened with nothing composed goes under the caret (not the screen corner).
[void][T]::Focus($wh)
[T]::Type('`')
Start-Sleep -Milliseconds 800
$menu = @([S]::Candidates() | Where-Object { $_ -match "^$($wp.Id) visible=True" })
$menu | ForEach-Object { Write-Host "INFO  symbol menu: $_" }
$inWindow = $false
if ($menu.Count -ge 1 -and $menu[0] -match 'rect=(-?\d+),(-?\d+),') { $inWindow = ([int]$Matches[1] -gt 50) -and ([int]$Matches[2] -gt 50) }
Check 'the symbol menu opens under the caret' $inWindow
[T]::Tap(0x1B); [T]::Tap(0x1B)

function SearchText {
  try {
    $el = [System.Windows.Automation.AutomationElement]::FocusedElement
    $vp = $null
    if ($el.TryGetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern, [ref]$vp)) { return $vp.Current.Value }
    return $el.Current.Name
  } catch { return "(UI Automation: $_)" }
}
function SearchShot($name) { if ($Out) { New-Item -ItemType Directory -Force $Out | Out-Null; [T]::Screenshot((Join-Path $Out "search-$name.png")) } }
[T]::Chord([uint16[]](0x5B), 0x53)   # Win+S
Start-Sleep -Seconds 4
$host2proc = Get-Process SearchHost, SearchApp -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
if (-not $host2proc) { $host2proc = Get-Process SearchHost, SearchApp -ErrorAction SilentlyContinue | Select-Object -First 1 }
Write-Host "INFO  search process: $($host2proc.ProcessName) $($host2proc.Id)"
$searchMods = @(try { $host2proc.Modules | Where-Object { $_.ModuleName -like 'zhuin_*' } | ForEach-Object { $_.ModuleName } } catch { })
[T]::Type('2u04u/3')
Start-Sleep -Seconds 2
Write-Host "INFO  Zhuin modules in the search process: $($searchMods -join ', ')"
SearchShot '1-typed'
[T]::Tap(0x28)   # Down: the candidate list
Start-Sleep -Seconds 1
$cands = [S]::Candidates()   # desktop programs' windows only: EnumWindows skips immersive ones
$cands | ForEach-Object { Write-Host "INFO  candidate window: $_" }
SearchShot '2-candidates'
# Where the list is (its window; else the IME's log, which elevated programs do not write), and whether
# it can be read there: in that rectangle the screenshots before and after Down differ (a list hidden
# behind the search panel does not), and it holds text (a blank box does not).
function ListInPicture($before, $after, $rect) {
  if ($rect -notmatch '(-?\d+),(-?\d+) (\d+)x(\d+)') { return $false }
  Add-Type -AssemblyName System.Drawing
  $x0 = [int]$Matches[1]; $y0 = [int]$Matches[2]; $w = [int]$Matches[3]; $h = [int]$Matches[4]
  $a = New-Object System.Drawing.Bitmap $before
  $b = New-Object System.Drawing.Bitmap $after
  $n = 0; $d = 0; $ink = 0
  $bottom = [Math]::Min($a.Height, $y0 + $h) - 4; $right = [Math]::Min($a.Width, $x0 + $w) - 4   # not the border
  $bg = $null
  for ($y = [Math]::Max(0, $y0) + 4; $y -lt $bottom; $y += 2) {
    for ($x = [Math]::Max(0, $x0) + 4; $x -lt $right; $x += 2) {
      $p = $b.GetPixel($x, $y); if ($null -eq $bg) { $bg = $p.GetBrightness() }
      $n++
      if ($a.GetPixel($x, $y).ToArgb() -ne $p.ToArgb()) { $d++ }
      if ([Math]::Abs($p.GetBrightness() - $bg) -gt 0.4) { $ink++ }
    }
  }
  $a.Dispose(); $b.Dispose()
  Write-Host "INFO  where the list is: $n points, $d changed, $ink of text"
  return ($n -gt 0) -and ($d -gt $n * 0.2) -and ($ink -gt $n * 0.01)
}
$shown = if ($host2proc) { [S]::CandidateOf([uint32]$host2proc.Id) } else { '' }
Write-Host "INFO  search candidate window: $shown"
if (-not $shown) {
  $searchLog = Get-ChildItem (Join-Path $env:LOCALAPPDATA 'Packages\*\AC\Temp\zhuin-trace.log') -ErrorAction SilentlyContinue | Select-Object -First 1
  if ($searchLog) { $shown = Get-Content $searchLog.FullName -Encoding UTF8 | Where-Object { $_ -match "SearchHost\.exe .* shown at" } | Select-Object -Last 1 }
  Write-Host "INFO  search candidate window (IME log): $shown"
}
$onScreen = $false
if ($Out -and $shown) { $onScreen = ListInPicture (Join-Path $Out 'search-1-typed.png') (Join-Path $Out 'search-2-candidates.png') ($shown -replace '^.*shown at ', '') }
Check 'a candidate window is shown in Start search (on the screen)' $onScreen
[T]::Tap(0x1B)   # close the list
Start-Sleep -Milliseconds 500
# The composition is in the search box already (no Enter: in Start search it opens the first result).
$st = SearchText
Write-Host "INFO  search box: '$st'"
Check "Start search uses the user word ($shopMovie, not $movie)" ($st -like "*$shopMovie*")
[T]::Tap(0x1B); [T]::Tap(0x1B); [T]::Tap(0x1B)   # cancel the composition, close the search

ShowTrace
if ($fail -gt 0) {
  try { [T]::Screenshot($Shot); Write-Host "screenshot: $Shot" } catch { Write-Host "no screenshot: $_" }
}
Stop-Process -Id $wp.Id -Force -ErrorAction SilentlyContinue
if ($fail -gt 0) { Write-Host "`n$fail check(s) failed."; exit 1 }
Write-Host "`nAll typing checks passed."
