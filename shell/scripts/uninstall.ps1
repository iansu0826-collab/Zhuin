<#
.SYNOPSIS  Unregister and remove the Zhuin IME (elevated PowerShell).
.PARAMETER Dest  Install location (default: C:\Program Files\Zhuin).
.PARAMETER PurgeUserData  Also remove %APPDATA%\Zhuin (custom words and learned data).
#>
param([string] $Dest = "$env:ProgramFiles\Zhuin", [switch] $PurgeUserData)
$ErrorActionPreference = 'Stop'
$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
  throw 'Run this script from an elevated (Administrator) PowerShell.'
}
$ErrorActionPreference = 'Continue'
$settingsExe = "$Dest\x64\zhuin_settings.exe"
if (Test-Path $settingsExe) {
  Start-Process -FilePath $settingsExe -ArgumentList '/disable' -Wait
}
$failed = $false
foreach ($arch in 'x64', 'x86') {
  $dll = "$Dest\$arch\zhuin_tip.dll"
  if (Test-Path $dll) {
    $regsvr = if ($arch -eq 'x64') { "$env:windir\System32\regsvr32.exe" } else { "$env:windir\SysWOW64\regsvr32.exe" }
    $p = Start-Process -FilePath $regsvr -ArgumentList '/s', '/u', "`"$dll`"" -Wait -PassThru
    if ($p.ExitCode -ne 0) {
      Write-Warning "regsvr32 /u failed for $arch (exit $($p.ExitCode))."
      $failed = $true
    }
  }
}
# DLLs may stay loaded by running apps until they restart; removal can fail then.
Remove-Item -Recurse -Force $Dest -ErrorAction SilentlyContinue
if (Test-Path $Dest) { Write-Warning "Some files are in use; they will remain until the apps using the IME are closed. Re-run this script afterwards." }
if ($PurgeUserData -and -not $failed) { Remove-Item -Recurse -Force "$env:APPDATA\Zhuin" -ErrorAction SilentlyContinue }
