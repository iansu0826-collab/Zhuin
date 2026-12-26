<#
.SYNOPSIS  Unregister and remove the Zhuin IME (elevated PowerShell).
.PARAMETER Dest           Install location (default: C:\Program Files\Zhuin).
.PARAMETER PurgeUserData  Permanently delete personal settings, words, learning, cache, and all registry rules.
.PARAMETER KeepUserData   Keep %APPDATA%\Zhuin without prompting.
#>
param(
  [string] $Dest = "$env:ProgramFiles\Zhuin",
  [switch] $PurgeUserData,
  [switch] $KeepUserData
)
$ErrorActionPreference = 'Stop'
$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
  throw 'Run this script from an elevated (Administrator) PowerShell.'
}

if (-not $PurgeUserData -and -not $KeepUserData -and [Environment]::UserInteractive) {
  $ans = Read-Host '是否要保留個人化的資料（設定檔、自訂詞彙與學習紀錄）？ [Y] 保留（預設） / [N] 不保留（永久刪除所有資料與註冊表） / [C] 取消'
  if ($ans -match '^[cC]') { Write-Host '已取消解除安裝。'; return }
  if ($ans -match '^[nN]') { $PurgeUserData = $true }
}

$ErrorActionPreference = 'Continue'
$clsid = '{6365A6CA-0250-43D3-9E36-62347A588B14}'
$profile = '{E142AC08-0AB5-47D3-A1E5-B3628A7EA897}'

# Find settings/update helpers either directly in $Dest\x64 or in versioned subfolders $Dest\*\x64.
$settingsExe = @("$Dest\x64\zhuin_settings.exe") + @(Get-ChildItem "$Dest\*\x64\zhuin_settings.exe" -ErrorAction SilentlyContinue | ForEach-Object FullName) |
  Where-Object { Test-Path $_ } | Select-Object -First 1
$updateExe = @("$Dest\x64\zhuin_update.exe") + @(Get-ChildItem "$Dest\*\x64\zhuin_update.exe" -ErrorAction SilentlyContinue | ForEach-Object FullName) |
  Where-Object { Test-Path $_ } | Select-Object -First 1

if ($settingsExe) {
  Start-Process -FilePath $settingsExe -ArgumentList (if ($PurgeUserData) { '/purge-user' } else { '/disable' }) -Wait
}
if ($updateExe) {
  Start-Process -FilePath $updateExe -ArgumentList '/unregister-tasks' -Wait
}

foreach ($arch in 'x64', 'x86') {
  $dlls = @("$Dest\$arch\zhuin_tip.dll") + @(Get-ChildItem "$Dest\*\$arch\zhuin_tip.dll" -ErrorAction SilentlyContinue | ForEach-Object FullName) |
    Where-Object { Test-Path $_ } | Select-Object -Unique
  foreach ($dll in $dlls) {
    $regsvr = if ($arch -eq 'x64') { "$env:windir\System32\regsvr32.exe" } else { "$env:windir\SysWOW64\regsvr32.exe" }
    Start-Process -FilePath $regsvr -ArgumentList '/s', '/u', "`"$dll`"" -Wait | Out-Null
  }
}

foreach ($k in "HKLM:\SOFTWARE\Zhuin", "HKLM:\SOFTWARE\WOW6432Node\Zhuin",
               "HKLM:\SOFTWARE\Classes\CLSID\$clsid", "HKLM:\SOFTWARE\WOW6432Node\Classes\CLSID\$clsid",
               "HKLM:\SOFTWARE\Microsoft\CTF\TIP\$clsid", "HKLM:\SOFTWARE\WOW6432Node\Microsoft\CTF\TIP\$clsid",
               "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Zhuin") {
  Remove-Item -Recurse -Force $k -ErrorAction SilentlyContinue
}
Remove-Item -Recurse -Force "$env:ProgramData\Microsoft\Windows\Start Menu\Programs\Zhuin" -ErrorAction SilentlyContinue

# DLLs may stay loaded by running apps until they restart; removal can fail then.
Remove-Item -Recurse -Force $Dest -ErrorAction SilentlyContinue
if (Test-Path $Dest) { Write-Warning "Some files are in use; they will remain until the apps using the IME are closed. Re-run this script afterwards." }

if ($PurgeUserData) {
  foreach ($p in "$env:APPDATA\Zhuin", "$env:LOCALAPPDATA\Zhuin", "$env:TEMP\zhuin-trace.log") {
    Remove-Item -Recurse -Force $p -ErrorAction SilentlyContinue
  }
  Get-ChildItem "$env:LOCALAPPDATA\Packages\*\AC\Temp\zhuin-trace.log" -Force -ErrorAction SilentlyContinue |
    Remove-Item -Force -ErrorAction SilentlyContinue
  foreach ($rk in "HKCU:\SOFTWARE\Zhuin", "HKCU:\SOFTWARE\Microsoft\CTF\TIP\$clsid") {
    Remove-Item -Recurse -Force $rk -ErrorAction SilentlyContinue
  }
  Get-ChildItem "HKCU:\SOFTWARE\Microsoft\CTF\InputSession\*\$clsid" -ErrorAction SilentlyContinue |
    ForEach-Object { Remove-Item -Recurse -Force $_.PSPath -ErrorAction SilentlyContinue }
}
