<#
.SYNOPSIS  Unregister and remove the Zhuin IME (elevated PowerShell).
.PARAMETER Dest  Install location (default: C:\Program Files\Zhuin).
.PARAMETER KeepUserData  Keep %APPDATA%\Zhuin (learned words).
#>
param([string] $Dest = "$env:ProgramFiles\Zhuin", [switch] $KeepUserData)
$ErrorActionPreference = 'Continue'
foreach ($arch in 'x64', 'x86') {
  $dll = "$Dest\$arch\zhuin_tip.dll"
  if (Test-Path $dll) {
    $regsvr = if ($arch -eq 'x64') { "$env:windir\System32\regsvr32.exe" } else { "$env:windir\SysWOW64\regsvr32.exe" }
    Start-Process -FilePath $regsvr -ArgumentList '/s', '/u', "`"$dll`"" -Wait
  }
}
# DLLs may stay loaded by running apps until they restart; removal can fail then.
Remove-Item -Recurse -Force $Dest -ErrorAction SilentlyContinue
if (Test-Path $Dest) { Write-Warning "Some files are in use; they will remain until the apps using the IME are closed. Re-run this script afterwards." }
if (-not $KeepUserData) { Remove-Item -Recurse -Force "$env:APPDATA\Zhuin" -ErrorAction SilentlyContinue }
