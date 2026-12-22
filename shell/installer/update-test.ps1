<#
.SYNOPSIS  Installs Zhuin with the test updater, publishes a newer version on a server on this computer
           and lets the scheduled tasks update it silently. (Used by CI; needs an administrator.)
           It installs and removes Zhuin and sets machine-wide variables: do not run it on a computer
           whose Zhuin is in use. Refuses unless CI is set or -Force is given.
.PARAMETER Dist     as for build-msi.ps1
.PARAMETER TestExe  zhuin_update_test.exe (server and key from the environment)
.PARAMETER Model    folder with a sample model.bin
#>
param([Parameter(Mandatory)] [string] $Dist, [Parameter(Mandatory)] [string] $TestExe, [Parameter(Mandatory)] [string] $Model, [switch] $Force)
$ErrorActionPreference = 'Stop'
if (-not ($env:CI -or $Force)) { throw 'This installs and removes Zhuin on this computer. Pass -Force if that is what you want.' }
$fail = 0
function Check($name, $ok) { if ($ok) { Write-Host "PASS  $name" } else { Write-Host "FAIL  $name"; $script:fail++ } }
$work = Join-Path ([IO.Path]::GetTempPath()) 'zhuin-update-test'
Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $work | Out-Null
$root = "$env:ProgramFiles\Zhuin"
$clsid = '{6365A6CA-0250-43D3-9E36-62347A588B14}'
function InstalledDir {
  $p = (Get-ItemProperty "Registry::HKEY_CLASSES_ROOT\CLSID\$clsid\InprocServer32" -ErrorAction SilentlyContinue).'(default)'
  if ($p) { Split-Path (Split-Path $p) } else { '' }
}
function Status { $h = @{}; Get-Content "$root\update\status.ini" -Encoding UTF8 -ErrorAction SilentlyContinue | ForEach-Object { $k, $v = $_ -split '=', 2; $h[$k] = $v }; $h }
function RunTask($name) {
  Start-ScheduledTask -TaskPath '\Zhuin\' -TaskName $name
  for ($i = 0; $i -lt 150; $i++) { Start-Sleep 2; if ((Get-ScheduledTask -TaskPath '\Zhuin\' -TaskName $name).State -ne 'Running') { break } }
}

# Two MSIs with the test updater. The programs' own version is that of zhuin.rc in both.
$d = "$work\dist"
Copy-Item $Dist $d -Recurse
Copy-Item $TestExe "$d\x64\zhuin_update.exe" -Force
$installer = Join-Path $PSScriptRoot 'build-msi.ps1'
& $installer -Dist $d -Model $Model -Version '90.0.0' -Out "$work\first.msi"
& $installer -Dist $d -Model $Model -Version '90.0.1' -Out "$work\Zhuin-90.0.1.msi"

$names = 'ZHUIN_TEST_URL', 'ZHUIN_TEST_KEY'
$prefs = "$env:APPDATA\Zhuin\update.ini"
$server = $hold = $null
try {
  $server = Start-Process python -ArgumentList "`"$PSScriptRoot\..\tests\update_server.py`"", '90.0.1.0', "`"$work\Zhuin-90.0.1.msi`"", '18093', "`"$work\key`"" -PassThru -WindowStyle Hidden
  for ($i = 0; $i -lt 60 -and -not (Test-Path "$work\key"); $i++) { Start-Sleep 1 }
  # Machine-wide: the tasks run as SYSTEM and in the user's session, with a fresh environment.
  [Environment]::SetEnvironmentVariable('ZHUIN_TEST_URL', 'http://127.0.0.1:18093', 'Machine')
  [Environment]::SetEnvironmentVariable('ZHUIN_TEST_KEY', (Get-Content "$work\key" -Raw).Trim(), 'Machine')
  $p = Start-Process msiexec.exe -ArgumentList '/i', "`"$work\first.msi`"", '/qn', '/norestart' -Wait -PassThru
  Check "first version installed ($($p.ExitCode))" ($p.ExitCode -in 0, 3010)
  $old = InstalledDir

  Write-Host '--- without an administrator''s agreement'
  RunTask 'Update install'
  Check 'the SYSTEM task does nothing' (-not (Test-Path "$root\update") -and (InstalledDir) -eq $old)

  Write-Host '--- silent update while a program uses the old version'
  $p = Start-Process "$old\x64\zhuin_update.exe" -ArgumentList '/allow-silent', 'on' -Wait -PassThru
  Check 'agreement recorded' ($p.ExitCode -eq 0 -and (Get-ItemProperty 'HKLM:\SOFTWARE\Zhuin\Update').AllowSilent -eq 1)
  "Add-Type -Name K -Namespace W -MemberDefinition '[System.Runtime.InteropServices.DllImport(`"kernel32`", CharSet = System.Runtime.InteropServices.CharSet.Unicode)] public static extern System.IntPtr LoadLibraryW(string p);'
[W.K]::LoadLibraryW('$old\x64\zhuin_ffi.dll') | Out-Null
Start-Sleep -Seconds 600" | Set-Content "$work\hold.ps1"
  $hold = Start-Process pwsh -ArgumentList '-NoProfile', '-File', "`"$work\hold.ps1`"" -PassThru -WindowStyle Hidden
  Start-Sleep 4
  New-Item -ItemType Directory -Force (Split-Path $prefs) | Out-Null
  [IO.File]::WriteAllText($prefs, "Mode=3`nDays=1`nAsked=1`n")
  Remove-Item "$env:LOCALAPPDATA\Zhuin\update_state.ini" -ErrorAction SilentlyContinue
  Start-ScheduledTask -TaskPath '\Zhuin\' -TaskName 'Update check'
  for ($i = 0; $i -lt 150 -and (Status).Phase -ne 'installed' -and -not (Status).Error; $i++) { Start-Sleep 2 }
  $s = Status
  Check "installed by the SYSTEM task (phase '$($s.Phase)', error '$($s.Error)')" ($s.Phase -eq 'installed' -and $s.Installed -eq '90.0.1.0')
  $new = InstalledDir
  Check "the new version is registered: $new" ($new -like '*\90.0.1' -and (Test-Path "$new\x64\zhuin_tip.dll"))
  Check 'the program using the old version was left alone' (-not $hold.HasExited)
  Check 'the installer was deleted' (-not (Get-ChildItem "$root\update\*.msi", "$root\update\*.part" -ErrorAction SilentlyContinue))
  $exe = (Get-ScheduledTask -TaskPath '\Zhuin\' -TaskName 'Update install').Actions[0].Execute
  Check "the tasks now start the new version: $exe" ($exe -eq "`"$new\x64\zhuin_update.exe`"")
  Check 'the agreement is kept' ((Get-ItemProperty 'HKLM:\SOFTWARE\Zhuin\Update').AllowSilent -eq 1)
  $log = Get-Content "$root\update\install.log" -ErrorAction SilentlyContinue
  Check 'the keyboard list of SYSTEM was left alone' (@($log | Select-String 'Skipping action: EnableForUser').Count -gt 0)
  $bad = (Get-Acl "$root\update").GetAccessRules($true, $true, [Security.Principal.SecurityIdentifier]) |
    Where-Object { $_.AccessControlType -eq 'Allow' -and $_.IdentityReference.Value -in 'S-1-1-0', 'S-1-5-11', 'S-1-5-32-545', 'S-1-5-4' -and ($_.FileSystemRights -band 0xD0156) }
  Check 'ordinary users cannot write to the update folder' (-not $bad)

  Write-Host '--- uninstall'
  Stop-Process -Id $hold.Id -Force -ErrorAction SilentlyContinue
  $p = Start-Process msiexec.exe -ArgumentList '/x', "`"$work\Zhuin-90.0.1.msi`"", '/qn', '/norestart' -Wait -PassThru
  Check "uninstalled ($($p.ExitCode))" ($p.ExitCode -in 0, 3010)
  Check 'no tasks, agreement or update folder left' (-not (Get-ScheduledTask -TaskPath '\Zhuin\' -ErrorAction SilentlyContinue) -and
    -not (Test-Path 'HKLM:\SOFTWARE\Zhuin\Update') -and -not (Test-Path "$root\update"))
} finally {
  foreach ($n in $names) { [Environment]::SetEnvironmentVariable($n, $null, 'Machine') }
  Remove-Item $prefs -ErrorAction SilentlyContinue
  foreach ($x in $hold, $server) { if ($x -and -not $x.HasExited) { Stop-Process -Id $x.Id -Force -ErrorAction SilentlyContinue } }
}
if ($fail) {
  Get-Content "$root\update\install.log" -Tail 60 -ErrorAction SilentlyContinue
  throw "$fail check(s) failed"
}
Write-Host 'All checks passed.'
