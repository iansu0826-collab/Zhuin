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
foreach ($f in 'x64\zhuin_tip.dll', 'x64\zhuin_ffi.dll', 'x64\zhuin_settings.exe', 'x64\zhuin_keyboard.exe', 'x64\zhuin_update.exe',
               'x86\zhuin_tip.dll', 'x86\zhuin_ffi.dll', 'model\model.bin',
               'licenses\LICENSE.txt', 'licenses\THIRD_PARTY_NOTICES.txt',
               'licenses\emoji_LICENSE.txt', 'licenses\english_LICENSE.txt', 'licenses\opencc_LICENSE.txt') {
  Check "file $f" (Test-Path "$dest\$f")
}
if (Test-Path "$dest\model\rerank") {
  foreach ($rf in 'model\rerank\rerank.zlm', 'model\rerank\vocab.tsv') {
    if (Test-Path "$dest\$rf") { Check "rerank file $rf" $true }
  }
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

Write-Host '--- update tasks'
function CheckTasks($dir) {
  $check = Get-ScheduledTask -TaskPath '\Zhuin\' -TaskName 'Update check' -ErrorAction SilentlyContinue
  $install = Get-ScheduledTask -TaskPath '\Zhuin\' -TaskName 'Update install' -ErrorAction SilentlyContinue
  Check 'both update tasks registered' ($check -and $install)
  if (-not ($check -and $install)) { return }
  $exe = "`"$dir\x64\zhuin_update.exe`""
  Check "the tasks start this version's program" ($check.Actions[0].Execute -eq $exe -and $install.Actions[0].Execute -eq $exe)
  Check 'the check runs as the signed-in user, not elevated' ($check.Principal.GroupId -and -not $check.Principal.UserId -and $check.Principal.RunLevel -eq 'Limited')
  Check 'the installation runs as SYSTEM, only on demand' ($install.Principal.UserId -in 'SYSTEM', 'S-1-5-18' -and -not $install.Triggers)
  $service = New-Object -ComObject Schedule.Service
  $service.Connect()
  $sddl = $service.GetFolder('\Zhuin').GetTask('Update install').GetSecurityDescriptor(4)
  $acl = New-Object System.Security.AccessControl.RawSecurityDescriptor $sddl
  # Ordinary users may read and start it: no write, delete or permission bits.
  $bad = @($acl.DiscretionaryAcl | Where-Object { $_.SecurityIdentifier.Value -notin 'S-1-5-32-544', 'S-1-5-18' -and ($_.AccessMask -band 0x500D0116) })
  Check "ordinary users cannot change the SYSTEM task ($sddl)" ($bad.Count -eq 0)
}
CheckTasks $dest
Check 'silent installation is not allowed by default' (-not (Test-Path 'HKLM:\SOFTWARE\Zhuin\Update'))
$p = Start-Process "$dest\x64\zhuin_update.exe" -ArgumentList '/service-install' -Wait -PassThru
Check 'only SYSTEM may run the silent installation' ($p.ExitCode -eq 1)

Write-Host '--- security: install folder permissions'
# Only administrators / SYSTEM / TrustedInstaller may change the program files (every program loads
# the IME DLLs, elevated ones included). Store apps need read access (immersive support).
# Only the bits that change something (Modify / FullControl include them; they also include read bits).
$writeRights = [System.Security.AccessControl.FileSystemRights]'WriteData, AppendData, WriteExtendedAttributes, WriteAttributes, DeleteSubdirectoriesAndFiles, Delete, ChangePermissions, TakeOwnership'
$untrusted = @{ 'S-1-1-0' = 'Everyone'; 'S-1-5-11' = 'Authenticated Users'; 'S-1-5-32-545' = 'Users';
                'S-1-5-32-547' = 'Power Users'; 'S-1-5-4' = 'Interactive'; 'S-1-15-2-1' = 'All application packages' }
foreach ($dir in @($root, $dest, "$dest\x64", "$dest\model")) {
  $acl = Get-Acl $dir
  $bad = @()
  $appRead = $false
  # Rules as SIDs: names like ALL APPLICATION PACKAGES do not translate back reliably.
  foreach ($r in $acl.GetAccessRules($true, $true, [System.Security.Principal.SecurityIdentifier])) {
    if ($r.AccessControlType -ne 'Allow') { continue }
    $sid = $r.IdentityReference.Value
    if ($dir -eq $dest) { Write-Host "      $sid  $($r.FileSystemRights)" }
    if ($sid -eq 'S-1-15-2-1' -and ($r.FileSystemRights -band [System.Security.AccessControl.FileSystemRights]::ReadAndExecute)) { $appRead = $true }
    if ($untrusted.ContainsKey($sid) -and ($r.FileSystemRights -band $writeRights)) { $bad += "$($untrusted[$sid]): $($r.FileSystemRights)" }
  }
  Check "no write access for ordinary users: $dir" ($bad.Count -eq 0)
  if ($bad.Count) { $bad | ForEach-Object { Write-Host "      $_" } }
  Check "store apps can read: $dir" $appRead
}

Write-Host '--- security: the installer helper that clears old versions'
$helper = "$dest\x64\zhuin_settings.exe"
function Retire($a, $b) { (Start-Process $helper -ArgumentList '/retire', "`"$a`"", "`"$b`"" -Wait -PassThru).ExitCode }
$t = Join-Path $env:RUNNER_TEMP 'retire-test'
Remove-Item $t -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force "$t\victim", "$t\Zhuin\1.0.0", "$t\Zhuin\0.9.0", "$t\NotZhuin\old" | Out-Null
'keep me' | Set-Content "$t\victim\canary.txt"
'old' | Set-Content "$t\Zhuin\0.9.0\old.dll"
New-Item -ItemType Directory -Force "$t\Zhuin\update" | Out-Null
'msi' | Set-Content "$t\Zhuin\update\Zhuin.msi"
'new' | Set-Content "$t\Zhuin\1.0.0\new.dll"
'x' | Set-Content "$t\NotZhuin\old\x.txt"
New-Item -ItemType Junction -Path "$t\Zhuin\link" -Target "$t\victim" | Out-Null
Check '/retire refuses a folder not named Zhuin' ((Retire "$t\NotZhuin\." "$t\NotZhuin\keep\.") -ne 0 -and (Test-Path "$t\NotZhuin\old\x.txt"))
Check '/retire refuses a version folder outside the Zhuin folder' ((Retire "$t\Zhuin\." "$t\victim\.") -ne 0 -and (Test-Path "$t\Zhuin\0.9.0\old.dll"))
Check '/retire refuses system folders' ((Retire "$env:WINDIR\." "$env:WINDIR\System32\.") -ne 0)
$code = Retire "$t\Zhuin\." "$t\Zhuin\1.0.0\."
Check "/retire clears the old version ($code)" ($code -eq 0 -and -not (Test-Path "$t\Zhuin\0.9.0\old.dll") -and (Test-Path "$t\Zhuin\1.0.0\new.dll"))
Check '/retire keeps the folder of silent updates' (Test-Path "$t\Zhuin\update\Zhuin.msi")
Check '/retire removes a link without following it' ((Test-Path "$t\victim\canary.txt") -and -not (Test-Path "$t\Zhuin\link"))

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
  CheckTasks $dest
  Check 'old version no longer registered' ((Get-ItemProperty "Registry::HKEY_CLASSES_ROOT\CLSID\$clsid\InprocServer32").'(default)' -like "$dest\*")
  $engineOut = & pwsh -NoProfile -File (Join-Path $PSScriptRoot 'engine-check.ps1') -Dest $dest -UserFile (Join-Path $env:RUNNER_TEMP 'zhuin-user2.tsv') 2>&1
  $engineOut | ForEach-Object { Write-Host $_ }
  Check 'engine checks after the upgrade' ($LASTEXITCODE -eq 0)

  Write-Host '--- after the upgrade: which programs would be restarted (dry run, nothing is closed)'
  $plan = Join-Path $env:RUNNER_TEMP 'restart-plan.txt'
  Remove-Item $plan -ErrorAction SilentlyContinue
  $p = Start-Process "$dest\x64\zhuin_settings.exe" -ArgumentList '/after-install', "`"$root\.`"", "`"$dest\.`"", '/dry-run', "`"$plan`"" -Wait -PassThru
  Check "after-install dry run exit code ($($p.ExitCode))" ($p.ExitCode -eq 0)
  $rows = @(if (Test-Path $plan) { Get-Content $plan -Encoding UTF8 | Where-Object { $_ } | ForEach-Object { $f = $_ -split "`t"; [pscustomobject]@{ Kind = $f[0]; Name = $f[1]; Path = $f[2] } } })
  $rows | ForEach-Object { Write-Host "      $($_.Kind)  $($_.Name)  $($_.Path)" }
  Check 'the program holding the old DLL is listed' (@($rows | Where-Object { $_.Path -like '*pwsh.exe' -and $_.Kind -ne 'skip' }).Count -ge 1)
  Check 'never restarts File Explorer or a Windows component' (@($rows | Where-Object { $_.Kind -eq 'restart' -and ($_.Path -like "$env:WINDIR\*" -or $_.Path -like '*explorer.exe') }).Count -eq 0)
  Check 'never restarts the installer' (@($rows | Where-Object { $_.Kind -ne 'skip' -and $_.Path -like '*msiexec.exe' }).Count -eq 0)
  Stop-Process -Id $hold.Id -Force -ErrorAction SilentlyContinue
  $msi = $up
}

Write-Host '--- uninstall (default: keep personal data)'
$userDir = "$env:APPDATA\Zhuin"
$localDir = "$env:LOCALAPPDATA\Zhuin"
$backupUser = Join-Path ([IO.Path]::GetTempPath()) "zhuin-smoke-backup-$([Guid]::NewGuid())"
$hadUser = Test-Path $userDir
if ($hadUser) { Copy-Item $userDir $backupUser -Recurse -Force }
try {
  New-Item -ItemType Directory -Force $userDir, "$localDir\updates" | Out-Null
  "[Zhuin]`r`nLearn=1`r`n" | Set-Content "$userDir\settings.ini" -Encoding UTF8
  "Mode=0`r`n" | Set-Content "$userDir\update.ini" -Encoding UTF8
  "LastCheck=1`r`n" | Set-Content "$localDir\update_state.ini" -Encoding UTF8

  $p = Start-Process msiexec.exe -ArgumentList '/x', "`"$msi`"", '/qn', '/norestart', '/l*v', "`"$env:RUNNER_TEMP\zhuin-uninstall.log`"" -Wait -PassThru
  Check "msiexec /x exit code ($($p.ExitCode))" ($p.ExitCode -eq 0 -or $p.ExitCode -eq 3010)
  Check 'COM server unregistered (64-bit & 32-bit)' (-not (Test-Path "Registry::HKEY_CLASSES_ROOT\CLSID\$clsid") -and -not (Test-Path "HKLM:\SOFTWARE\WOW6432Node\Classes\CLSID\$clsid"))
  Check 'TSF profile & TIP trees removed (64-bit & 32-bit)' (-not (Test-Path "HKLM:\SOFTWARE\Microsoft\CTF\TIP\$clsid") -and -not (Test-Path "HKLM:\SOFTWARE\WOW6432Node\Microsoft\CTF\TIP\$clsid"))
  Check 'HKLM\SOFTWARE\Zhuin and Uninstall\Zhuin removed' (-not (Test-Path 'HKLM:\SOFTWARE\Zhuin') -and -not (Test-Path 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Zhuin'))
  Check 'update tasks removed' (-not (Get-ScheduledTask -TaskPath '\Zhuin\' -ErrorAction SilentlyContinue))
  Check 'agreement to silent updates removed' (-not (Test-Path 'HKLM:\SOFTWARE\Zhuin\Update') -and -not (Test-Path "$root\update"))
  Check 'install folder removed or emptied' (-not (Test-Path "$dest\x64\zhuin_tip.dll"))
  Check 'personal data kept by default' (Test-Path "$userDir\settings.ini")
  Write-Host "INFO  Zhuin in the user's keyboard list after uninstall: $((UserTips) -match [regex]::Escape($tipId))"

  Write-Host '--- reinstall & uninstall with ZHUIN_PURGE_DATA=1 (permanently delete everything)'
  $p = Start-Process msiexec.exe -ArgumentList '/i', "`"$msi`"", '/qn', '/norestart' -Wait -PassThru
  Check "reinstall exit code ($($p.ExitCode))" ($p.ExitCode -eq 0 -or $p.ExitCode -eq 3010)
  Check 'custom Uninstall\Zhuin ARP entry registered' ((Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Zhuin' -ErrorAction SilentlyContinue).UninstallString -like '*zhuin_settings.exe*/uninstall*')
  New-Item -ItemType Directory -Force "$userDir\before-import", "$localDir\updates" | Out-Null
  "trace" | Set-Content "$env:TEMP\zhuin-trace.log" -Encoding UTF8
  "part" | Set-Content "$localDir\updates\partial.part" -Encoding UTF8
  $p = Start-Process msiexec.exe -ArgumentList '/x', "`"$msi`"", '/qn', '/norestart', 'ZHUIN_PURGE_DATA=1', '/l*v', "`"$env:RUNNER_TEMP\zhuin-purge.log`"" -Wait -PassThru
  Check "purge uninstall exit code ($($p.ExitCode))" ($p.ExitCode -eq 0 -or $p.ExitCode -eq 3010)
  Check '%APPDATA%\Zhuin permanently deleted' (-not (Test-Path $userDir))
  Check '%LOCALAPPDATA%\Zhuin permanently deleted' (-not (Test-Path $localDir))
  Check '%TEMP%\zhuin-trace.log permanently deleted' (-not (Test-Path "$env:TEMP\zhuin-trace.log"))
  Check 'HKLM registry trees completely removed' (-not (Test-Path 'HKLM:\SOFTWARE\Zhuin') -and -not (Test-Path "HKLM:\SOFTWARE\Microsoft\CTF\TIP\$clsid") -and -not (Test-Path 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Zhuin'))
} finally {
  Remove-Item $userDir -Recurse -Force -ErrorAction SilentlyContinue
  if ($hadUser -and (Test-Path $backupUser)) {
    Move-Item $backupUser $userDir -Force
  } else {
    Remove-Item $backupUser -Recurse -Force -ErrorAction SilentlyContinue
  }
}

if ($fail -gt 0) {
  Write-Host "`n$fail check(s) failed. Install log:"
  Get-Content "$env:RUNNER_TEMP\zhuin-install.log" -Tail 80 -ErrorAction SilentlyContinue
  exit 1
}
Write-Host "`nAll checks passed."
