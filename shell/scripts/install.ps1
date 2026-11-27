<#
.SYNOPSIS  Install the Zhuin IME (run from an elevated PowerShell).
.PARAMETER Package  Folder containing x64\ (and optionally x86\) builds: zhuin_tip.dll + zhuin_ffi.dll.
.PARAMETER Model    Folder containing the trained model.bin (from `zhuin train --out <dir>`).
.PARAMETER Dest     Install location (default: C:\Program Files\Zhuin).
#>
param(
  [Parameter(Mandatory)] [string] $Package,
  [Parameter(Mandatory)] [string] $Model,
  [string] $Dest = "$env:ProgramFiles\Zhuin"
)
$ErrorActionPreference = 'Stop'
$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
  throw 'Run this script from an elevated (Administrator) PowerShell.'
}
if (-not (Test-Path (Join-Path $Model 'model.bin'))) { throw "model.bin not found in $Model" }

New-Item -ItemType Directory -Force -Path "$Dest\model" | Out-Null
Copy-Item (Join-Path $Model 'model.bin') "$Dest\model\model.bin" -Force
$rerankSrc = Join-Path $Model 'rerank'
if (Test-Path $rerankSrc) {
  New-Item -ItemType Directory -Force -Path "$Dest\model\rerank" | Out-Null
  Copy-Item "$rerankSrc\*" "$Dest\model\rerank" -Recurse -Force
}

$licSrc = Join-Path $Package 'licenses'
if (Test-Path $licSrc) {
  New-Item -ItemType Directory -Force -Path "$Dest\licenses" | Out-Null
  Copy-Item "$licSrc\*" "$Dest\licenses" -Force
} else {
  $repoRoot = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path))
  if (Test-Path (Join-Path $repoRoot 'LICENSE')) {
    New-Item -ItemType Directory -Force -Path "$Dest\licenses" | Out-Null
    Copy-Item (Join-Path $repoRoot 'LICENSE') "$Dest\licenses\LICENSE.txt" -Force
    if (Test-Path (Join-Path $repoRoot 'THIRD_PARTY_NOTICES.txt')) {
      Copy-Item (Join-Path $repoRoot 'THIRD_PARTY_NOTICES.txt') "$Dest\licenses\THIRD_PARTY_NOTICES.txt" -Force
    }
    Copy-Item (Join-Path $repoRoot 'crates\zhuin-core\data\emoji_LICENSE.txt') "$Dest\licenses\emoji_LICENSE.txt" -Force
    Copy-Item (Join-Path $repoRoot 'crates\zhuin-core\data\english_LICENSE.txt') "$Dest\licenses\english_LICENSE.txt" -Force
    Copy-Item (Join-Path $repoRoot 'crates\zhuin-core\data\t2s\LICENSE.txt') "$Dest\licenses\opencc_LICENSE.txt" -Force
  }
}

foreach ($arch in 'x64', 'x86') {
  $src = Join-Path $Package $arch
  if (-not (Test-Path $src)) { continue }
  New-Item -ItemType Directory -Force -Path "$Dest\$arch" | Out-Null
  Copy-Item "$src\*" "$Dest\$arch" -Force
  # 64-bit regsvr32 for x64; the 32-bit one (SysWOW64) for x86 so 32-bit apps get a 32-bit TIP.
  $regsvr = if ($arch -eq 'x64') { "$env:windir\System32\regsvr32.exe" } else { "$env:windir\SysWOW64\regsvr32.exe" }
  # regsvr32 is a GUI-subsystem program: PowerShell does not wait for it or set $LASTEXITCODE, so use Start-Process.
  $p = Start-Process -FilePath $regsvr -ArgumentList '/s', "`"$Dest\$arch\zhuin_tip.dll`"" -Wait -PassThru
  if ($p.ExitCode -ne 0) { throw "regsvr32 failed for $arch (exit $($p.ExitCode); 3=DLL or a dependency failed to load, 5=DllRegisterServer failed). Re-run without /s to see the message: & '$regsvr' '$Dest\$arch\zhuin_tip.dll'" }
  Write-Host "Registered $arch build."
}
Write-Host "Done. Add it under Settings > Time & language > Language & region > Chinese (Traditional, Taiwan) > Keyboard options > Add a keyboard > 'Zhuin'."
Write-Host "Then switch to it with Win+Space. (Sign out/in if an app does not see it.)"
