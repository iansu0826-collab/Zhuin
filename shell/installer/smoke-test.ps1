<#
.SYNOPSIS  Install the MSI on this machine, verify registration and the engine DLL, then uninstall. (Used by CI.)
#>
param([Parameter(Mandatory)] [string] $Msi, [string] $UpgradeMsi)
$ErrorActionPreference = 'Stop'
$msi = (Resolve-Path $Msi).Path
$clsid = '{6365A6CA-0250-43D3-9E36-62347A588B14}'
$profile = '{E142AC08-0AB5-47D3-A1E5-B3628A7EA897}'
$root = "$env:ProgramFiles\Zhuin"
$fail = 0
function Check($name, $ok) { if ($ok) { Write-Host "PASS  $name" } else { Write-Host "FAIL  $name"; $script:fail++ } }

Write-Host '--- install'
$p = Start-Process msiexec.exe -ArgumentList '/i', "`"$msi`"", '/qn', '/norestart', '/l*v', "`"$env:RUNNER_TEMP\zhuin-install.log`"" -Wait -PassThru
Check "msiexec /i exit code ($($p.ExitCode))" ($p.ExitCode -eq 0 -or $p.ExitCode -eq 3010)

# Each version has its own folder (Program Files\Zhuin\<version>): find it through the registration.
function InstalledDir {
  $p = (Get-ItemProperty "Registry::HKEY_CLASSES_ROOT\CLSID\$clsid\InprocServer32" -ErrorAction SilentlyContinue).'(default)'
  if ($p) { Split-Path (Split-Path $p) } else { '' }
}
$dest = InstalledDir
Write-Host "INFO  installed in $dest"
Check 'installed in a version folder under Program Files\Zhuin' ($dest -like "$root\*")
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

if ($UpgradeMsi) {
  Write-Host '--- upgrade while a program holds the old engine DLL and model'
  $holder = Join-Path $env:RUNNER_TEMP 'zhuin-holder.ps1'
  @"
Add-Type -Name K -Namespace W -MemberDefinition '[System.Runtime.InteropServices.DllImport("kernel32", CharSet = System.Runtime.InteropServices.CharSet.Unicode)] public static extern System.IntPtr LoadLibraryW(string p);'
[W.K]::LoadLibraryW('$dest\x64\zhuin_ffi.dll') | Out-Null
`$f = [System.IO.File]::Open('$dest\model\model.bin', 'Open', 'Read', 'ReadWrite, Delete')  # as the engine opens it
Start-Sleep -Seconds 600
"@ | Set-Content $holder
  $hold = Start-Process pwsh -ArgumentList '-NoProfile', '-File', "`"$holder`"" -PassThru -WindowStyle Hidden
  Start-Sleep -Seconds 5
  $old = $dest
  $up = (Resolve-Path $UpgradeMsi).Path
  $p = Start-Process msiexec.exe -ArgumentList '/i', "`"$up`"", '/qn', '/norestart', '/l*v', "`"$env:RUNNER_TEMP\zhuin-upgrade.log`"" -Wait -PassThru
  Check "upgrade exit code ($($p.ExitCode))" ($p.ExitCode -eq 0 -or $p.ExitCode -eq 3010)
  $dest = InstalledDir
  Write-Host "INFO  upgraded into $dest"
  Check 'upgrade went into a new version folder' ($dest -ne $old -and (Test-Path "$dest\x64\zhuin_tip.dll") -and (Test-Path "$dest\model\model.bin"))
  $inUse = Select-String -Path "$env:RUNNER_TEMP\zhuin-upgrade.log" -Pattern 'FilesInUse|being held in use' -ErrorAction SilentlyContinue
  $inUse | Select-Object -First 5 | ForEach-Object { Write-Host "      $($_.Line)" }
  $held = @($inUse | Where-Object { $_.Line -match 'being held in use' })
  Check "no 'files in use' prompt during the upgrade ($($held.Count) files held)" ($held.Count -eq 0)
  Check 'old engine DLL moved away although in use' (-not (Test-Path "$old\x64\zhuin_ffi.dll"))
  Check 'old model moved away although in use' (-not (Test-Path "$old\model\model.bin"))
  Write-Host "INFO  left in the old folder until restart: $((Get-ChildItem $old -Recurse -File -ErrorAction SilentlyContinue | ForEach-Object Name) -join ', ')"
  Check 'old version no longer registered' ((Get-ItemProperty "Registry::HKEY_CLASSES_ROOT\CLSID\$clsid\InprocServer32").'(default)' -like "$dest\*")
  $engineOut = & pwsh -NoProfile -File (Join-Path $PSScriptRoot 'engine-check.ps1') -Dest $dest -UserFile (Join-Path $env:RUNNER_TEMP 'zhuin-user2.tsv') 2>&1
  $engineOut | ForEach-Object { Write-Host $_ }
  Check 'engine checks after the upgrade' ($LASTEXITCODE -eq 0)
  Stop-Process -Id $hold.Id -Force -ErrorAction SilentlyContinue
  $msi = $up
}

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
