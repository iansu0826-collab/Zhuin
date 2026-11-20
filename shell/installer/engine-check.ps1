<#
.SYNOPSIS  Loads the installed engine DLL and types a sentence. Run in its own process so the DLL is released before uninstall.
#>
param([Parameter(Mandatory)] [string] $Dest, [Parameter(Mandatory)] [string] $UserFile)
$ErrorActionPreference = 'Stop'
$script:fail = 0
function Check($name, $ok) { if ($ok) { Write-Host "PASS  $name" } else { Write-Host "FAIL  $name"; $script:fail++ } }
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
Check 'engine ABI version = 10' ([Zhuin]::zhuin_abi_version() -eq 10)
$e = [Zhuin]::zhuin_open("$Dest\model", $UserFile)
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


exit $(if ($script:fail -gt 0) { 1 } else { 0 })
