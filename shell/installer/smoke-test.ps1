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

# Informational: the installer adds Zhuin to the installing user's keyboard list (zhuin_settings /enable).
function UserTips { (Get-WinUserLanguageList | ForEach-Object { $_.InputMethodTips }) -join ' ' }
$tipId = "0404:$clsid$profile"
Write-Host "INFO  user keyboard list after install: $(UserTips)"
Write-Host "INFO  Zhuin in the user's keyboard list: $((UserTips) -match [regex]::Escape($tipId))"

Write-Host '--- engine DLL via P/Invoke (separate process, so the DLL is released before uninstall)'
$engineOut = & pwsh -NoProfile -File (Join-Path $PSScriptRoot 'engine-check.ps1') -Dest $dest -UserFile (Join-Path $env:RUNNER_TEMP 'zhuin-user.tsv') 2>&1
$engineOut | ForEach-Object { Write-Host $_ }
Check 'engine checks (child process exit code)' ($LASTEXITCODE -eq 0)

Write-Host '--- uninstall'
$p = Start-Process msiexec.exe -ArgumentList '/x', "`"$msi`"", '/qn', '/norestart', '/l*v', "`"$env:RUNNER_TEMP\zhuin-uninstall.log`"" -Wait -PassThru
Check "msiexec /x exit code ($($p.ExitCode))" ($p.ExitCode -eq 0 -or $p.ExitCode -eq 3010)
Check 'COM server unregistered' (-not (Test-Path "Registry::HKEY_CLASSES_ROOT\CLSID\$clsid"))
Check 'TSF profile removed' (-not (Test-Path $tip))
Check 'install folder removed or emptied' (-not (Test-Path "$dest\x64\zhuin_tip.dll"))
Write-Host "INFO  Zhuin in the user's keyboard list after uninstall: $((UserTips) -match [regex]::Escape($tipId))"

if ($fail -gt 0) {
  Write-Host "`n$fail check(s) failed. Install log:"
  Get-Content "$env:RUNNER_TEMP\zhuin-install.log" -Tail 80 -ErrorAction SilentlyContinue
  exit 1
}
Write-Host "`nAll checks passed."
