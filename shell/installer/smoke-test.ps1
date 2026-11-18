<#
.SYNOPSIS  Install the MSI on this machine, verify registration and the engine DLL, then uninstall. (Used by CI.)
#>
param([Parameter(Mandatory)] [string] $Msi)
$ErrorActionPreference = 'Stop'
$msi = (Resolve-Path $Msi).Path
$clsid = '{6365A6CA-0250-43D3-9E36-62347A588B14}'
$profile = '{E142AC08-0AB5-47D3-A1E5-B3628A7EA897}'
$dest = "$env:ProgramFiles\Zhuin"
$fail = 0
function Check($name, $ok) { if ($ok) { Write-Host "PASS  $name" } else { Write-Host "FAIL  $name"; $script:fail++ } }

Write-Host '--- install'
$p = Start-Process msiexec.exe -ArgumentList '/i', "`"$msi`"", '/qn', '/norestart', '/l*v', "`"$env:RUNNER_TEMP\zhuin-install.log`"" -Wait -PassThru
Check "msiexec /i exit code ($($p.ExitCode))" ($p.ExitCode -eq 0 -or $p.ExitCode -eq 3010)

foreach ($f in 'x64\zhuin_tip.dll', 'x64\zhuin_ffi.dll', 'x64\zhuin_settings.exe', 'x86\zhuin_tip.dll', 'x86\zhuin_ffi.dll', 'model\model.bin') {
  Check "file $f" (Test-Path "$dest\$f")
}
Check 'COM server registered (64-bit)' (Test-Path "Registry::HKEY_CLASSES_ROOT\CLSID\$clsid\InprocServer32")
Check 'COM server registered (32-bit)' (Test-Path "HKLM:\SOFTWARE\WOW6432Node\Classes\CLSID\$clsid\InprocServer32")
$tip = "HKLM:\SOFTWARE\Microsoft\CTF\TIP\$clsid\LanguageProfile\0x00000404\$profile"
Check 'TSF language profile registered' (Test-Path $tip)

Write-Host '--- engine DLL via P/Invoke'
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class Zhuin {
  const string Dll = @"C:\Program Files\Zhuin\x64\zhuin_ffi.dll";
  [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern uint zhuin_abi_version();
  [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr zhuin_open([MarshalAs(UnmanagedType.LPUTF8Str)] string dir, [MarshalAs(UnmanagedType.LPUTF8Str)] string user);
  [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr zhuin_session_new(IntPtr engine);
  [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern int zhuin_session_key(IntPtr s, uint key, int shift);
  [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr zhuin_session_preedit(IntPtr s);
  [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr zhuin_session_commit(IntPtr s);
  [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void zhuin_session_free(IntPtr s);
  [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void zhuin_close(IntPtr e);
  public static string Str(IntPtr p) { return p == IntPtr.Zero ? null : Marshal.PtrToStringUTF8(p); }
}
"@
Check 'engine ABI version = 2' ([Zhuin]::zhuin_abi_version() -eq 2)
$user = Join-Path $env:RUNNER_TEMP 'zhuin-user.tsv'
$e = [Zhuin]::zhuin_open("$dest\model", $user)
Check 'engine opens the installed model' ($e -ne [IntPtr]::Zero)
if ($e -ne [IntPtr]::Zero) {
  $s = [Zhuin]::zhuin_session_new($e)
  foreach ($c in 's','u','3','c','l','3') { [void][Zhuin]::zhuin_session_key($s, [uint32][char]$c, 0) }
  $pre = [Zhuin]::Str([Zhuin]::zhuin_session_preedit($s))
  Write-Host "preedit after typing ㄋㄧˇㄏㄠˇ: $pre"
  Check 'typing su3cl3 gives 你好' ($pre -eq '你好')
  [void][Zhuin]::zhuin_session_key($s, 0x100, 0)   # Enter
  $out = [Zhuin]::Str([Zhuin]::zhuin_session_commit($s))
  Check 'Enter commits 你好' ($out -eq '你好')
  [Zhuin]::zhuin_session_free($s)
  [Zhuin]::zhuin_close($e)
}

Write-Host '--- uninstall'
$p = Start-Process msiexec.exe -ArgumentList '/x', "`"$msi`"", '/qn', '/norestart', '/l*v', "`"$env:RUNNER_TEMP\zhuin-uninstall.log`"" -Wait -PassThru
Check "msiexec /x exit code ($($p.ExitCode))" ($p.ExitCode -eq 0 -or $p.ExitCode -eq 3010)
Check 'COM server unregistered' (-not (Test-Path "Registry::HKEY_CLASSES_ROOT\CLSID\$clsid"))
Check 'TSF profile removed' (-not (Test-Path $tip))
Check 'install folder removed or emptied' (-not (Test-Path "$dest\x64\zhuin_tip.dll"))

if ($fail -gt 0) {
  Write-Host "`n$fail check(s) failed. Install log:"
  Get-Content "$env:RUNNER_TEMP\zhuin-install.log" -Tail 80 -ErrorAction SilentlyContinue
  exit 1
}
Write-Host "`nAll checks passed."
