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
using System.Text;
public static class Zhuin {
  const string Dll = @"$Dest\x64\zhuin_ffi.dll";
  [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern uint zhuin_abi_version();
  [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr zhuin_open(byte[] dir, byte[] user);
  [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr zhuin_session_new(IntPtr engine);
  [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern int zhuin_session_key(IntPtr s, uint key, int shift);
  [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern int zhuin_session_set_option(IntPtr s, byte[] name, int on);
  [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern int zhuin_session_reconvert(IntPtr s, byte[] text);
  [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void zhuin_session_reset(IntPtr s);
  [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr zhuin_session_preedit(IntPtr s);
  [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr zhuin_session_commit(IntPtr s);
  [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern IntPtr zhuin_session_xray_json(IntPtr s);
  [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void zhuin_session_free(IntPtr s);
  [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)] public static extern void zhuin_close(IntPtr e);
  public static byte[] U(string s) { return s == null ? null : Encoding.UTF8.GetBytes(s + "\0"); }
  public static string Str(IntPtr p) {
    if (p == IntPtr.Zero) return null;
    int n = 0; while (Marshal.ReadByte(p, n) != 0) n++;
    byte[] b = new byte[n]; if (n > 0) Marshal.Copy(p, b, 0, n);
    return Encoding.UTF8.GetString(b);
  }
}
"@
$nihao = [regex]::Unescape('\u4f60\u597d')
Check 'engine ABI version = 14' ([Zhuin]::zhuin_abi_version() -eq 14)
$e = [Zhuin]::zhuin_open([Zhuin]::U("$Dest\model"), [Zhuin]::U($UserFile))
Check 'engine opens the installed model' ($e -ne [IntPtr]::Zero)
if ($e -ne [IntPtr]::Zero) {
  $s = [Zhuin]::zhuin_session_new($e)
  foreach ($c in 's','u','3','c','l','3') { [void][Zhuin]::zhuin_session_key($s, [uint32][char]$c, 0) }
  $pre = [Zhuin]::Str([Zhuin]::zhuin_session_preedit($s))
  Write-Host "preedit after typing su3cl3: $pre"
  Check 'typing su3cl3 gives nihao' ($pre -eq $nihao)
  [void][Zhuin]::zhuin_session_key($s, 0x100, 0)   # Enter
  $out = [Zhuin]::Str([Zhuin]::zhuin_session_commit($s))
  Check 'Enter commits nihao' ($out -eq $nihao)

  # Ctrl+Alt+R ASCII rescue (reconvert) + X-Ray JSON check
  Check 'reconvert su3cl3 rescues forgotten English mode' ([Zhuin]::zhuin_session_reconvert($s, [Zhuin]::U('su3cl3')) -eq 1)
  Check 'reconverted preedit is nihao' ([Zhuin]::Str([Zhuin]::zhuin_session_preedit($s)) -eq $nihao)
  $xray = [Zhuin]::Str([Zhuin]::zhuin_session_xray_json($s))
  Check 'xray_json returns valid JSON object' ($xray -like '{*}' -and $xray -match '"preedit"')
  [Zhuin]::zhuin_session_reset($s)

  # Optional ZLM1 rerank + toneless check when rerank.zlm is present
  Check 'toneless option is recognized' ([Zhuin]::zhuin_session_set_option($s, [Zhuin]::U('toneless'), 1) -eq 1)
  foreach ($c in 's','u','c','l') { [void][Zhuin]::zhuin_session_key($s, [uint32][char]$c, 0) }
  $tlPre = [Zhuin]::Str([Zhuin]::zhuin_session_preedit($s))
  Check 'toneless sucl produces non-ASCII Chinese preedit' ($tlPre.Length -ge 2 -and $tlPre -notmatch '^[a-z]+$')
  [Zhuin]::zhuin_session_reset($s)
  [void][Zhuin]::zhuin_session_set_option($s, [Zhuin]::U('toneless'), 0)

  if (Test-Path "$Dest\model\rerank\rerank.zlm") {
    Check 'rerank option is recognized' ([Zhuin]::zhuin_session_set_option($s, [Zhuin]::U('rerank'), 1) -eq 1)
    $loaded = $false
    for ($i = 0; $i -lt 50; $i++) {
      $xj = [Zhuin]::Str([Zhuin]::zhuin_session_xray_json($s))
      if ($xj -match '"neural_loaded":true') { $loaded = $true; break }
      Start-Sleep -Milliseconds 10
    }
    Check 'ZLM1 reranker loads cleanly in background' $loaded
    # Compose a word with several candidates first (w96j0 + Space = tai2 wan1), so the neural
    # column is really filled while rerank is on and must really be cleared when it is off.
    foreach ($c in 'w','9','6','j','0',' ') { [void][Zhuin]::zhuin_session_key($s, [uint32][char]$c, 0) }
    $xjOn = [Zhuin]::Str([Zhuin]::zhuin_session_xray_json($s))
    Check 'rerank on: X-Ray lists neural candidates' ($xjOn -match '"neural_enabled":true' -and $xjOn -notmatch '"neural_top":\[\]')
    [void][Zhuin]::zhuin_session_set_option($s, [Zhuin]::U('rerank'), 0)
    $xjOff = [Zhuin]::Str([Zhuin]::zhuin_session_xray_json($s))
    Check 'rerank off: neural_enabled:false and neural_top:[] for the same composition' ($xjOff -match '"neural_enabled":false' -and $xjOff -match '"neural_top":\[\]')
    [Zhuin]::zhuin_session_reset($s)
  }

  [Zhuin]::zhuin_session_free($s)
  [Zhuin]::zhuin_close($e)
}


exit $(if ($script:fail -gt 0) { 1 } else { 0 })
