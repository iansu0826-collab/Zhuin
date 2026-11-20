<#
.SYNOPSIS  Build Zhuin.msi with WiX v4.
.PARAMETER Dist     Folder with x64\ and x86\ builds (the CI artifact "zhuin-windows"). Default: the parent of this script's folder, i.e. the artifact root when run as <artifact>\installer\build-msi.ps1.
.PARAMETER Model    Folder containing model.bin (from `zhuin train --out <dir>`). Optional: omit to build without a model.
.PARAMETER Version  Product version (a.b.c). Must increase for upgrades.
.PARAMETER Out      Output .msi path.
Requires the .NET SDK. The WiX tool is installed automatically if missing:  dotnet tool install --global wix --version 4.0.5
#>
param(
  [string] $Dist,
  [string] $Model,
  [string] $Version = '0.2.0',
  [string] $Out = 'Zhuin.msi'
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $Dist) { $Dist = Split-Path -Parent $here }   # when run from <artifact>\installer\
if (-not (Test-Path (Join-Path $Dist 'x64'))) { throw 'Pass -Dist <folder containing x64\ and x86\>' }

foreach ($f in 'x64\zhuin_tip.dll', 'x64\zhuin_ffi.dll', 'x64\zhuin_settings.exe', 'x86\zhuin_tip.dll', 'x86\zhuin_ffi.dll') {
  if (-not (Test-Path (Join-Path $Dist $f))) { throw "Missing $f in $Dist" }
}
if ($Model -and -not (Test-Path (Join-Path $Model 'model.bin'))) { throw "model.bin not found in $Model" }

if (-not (Get-Command dotnet -ErrorAction SilentlyContinue)) {
  throw 'The .NET SDK is required. Install it with:  winget install Microsoft.DotNet.SDK.8   (then open a new PowerShell window)'
}
if (-not (Get-Command wix -ErrorAction SilentlyContinue)) {
  dotnet tool install --global wix --version 4.0.5
  $env:PATH += ";$env:USERPROFILE\.dotnet\tools"
}
# The installer pages (WelcomeDlg, ExitDialog ...) come from the WiX UI extension.
if (-not ((& wix extension list -g) -match 'WixToolset.UI.wixext')) {
  & wix extension add -g WixToolset.UI.wixext/4.0.5
  if ($LASTEXITCODE -ne 0) { throw "wix extension add failed ($LASTEXITCODE)" }
}

$args = @('build', (Join-Path $here 'Zhuin.wxs'), '-loc', (Join-Path $here 'Zhuin.zh-TW.wxl'), '-ext', 'WixToolset.UI.wixext', '-arch', 'x64', '-d', "Version=$Version",
          '-d', "DistDir=$((Resolve-Path $Dist).Path)", '-d', "SrcDir=$here", '-culture', 'zh-TW', '-o', $Out)
if ($Model) { $args += @('-d', "ModelDir=$((Resolve-Path $Model).Path)") }
& wix @args
if ($LASTEXITCODE -ne 0) { throw "wix build failed ($LASTEXITCODE)" }
Write-Host "Built $Out"
