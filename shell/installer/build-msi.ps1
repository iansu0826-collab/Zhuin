<#
.SYNOPSIS  Build Zhuin.msi with WiX v4.
.PARAMETER Dist     Folder with x64\ and x86\ builds (the CI artifact "zhuin-windows"). Default: the parent of this script's folder, i.e. the artifact root when run as <artifact>\installer\build-msi.ps1.
.PARAMETER Model    Folder containing model.bin (from `zhuin train --out <dir>`). Optional: omit to build without a model.
                    A rerank\ folder next to model.bin adds neural reranking:
                    - Preferred (ZLM1 int8, ~10 MB, 32/64-bit + sandbox): rerank.zlm, vocab.tsv
                    - Legacy (GPT2 ONNX, 64-bit only): rerank.onnx, rerank_vocab.txt, onnxruntime.dll,
                      msvcp140.dll, msvcp140_1.dll, vcruntime140.dll, vcruntime140_1.dll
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

foreach ($f in 'x64\zhuin_tip.dll', 'x64\zhuin_ffi.dll', 'x64\zhuin_settings.exe', 'x64\zhuin_keyboard.exe', 'x64\zhuin_update.exe', 'x86\zhuin_tip.dll', 'x86\zhuin_ffi.dll') {
  if (-not (Test-Path (Join-Path $Dist $f))) { throw "Missing $f in $Dist" }
}
if ($Model -and -not (Test-Path (Join-Path $Model 'model.bin'))) { throw "model.bin not found in $Model" }
$rerankZlm = ''
$rerankOnnx = ''
$rerank = if ($Model) { Join-Path $Model 'rerank' } else { '' }
if ($rerank -and (Test-Path $rerank)) {
  if (Test-Path (Join-Path $rerank 'rerank.zlm')) {
    foreach ($f in 'rerank.zlm', 'vocab.tsv') {
      if (-not (Test-Path (Join-Path $rerank $f))) { throw "Missing $f in $rerank" }
    }
    $rerankZlm = $rerank
  } elseif (Test-Path (Join-Path $rerank 'rerank.onnx')) {
    $onnxFiles = 'rerank.onnx', 'rerank_vocab.txt', 'onnxruntime.dll', 'msvcp140.dll', 'msvcp140_1.dll', 'vcruntime140.dll', 'vcruntime140_1.dll'
    foreach ($f in $onnxFiles) { if (-not (Test-Path (Join-Path $rerank $f))) { throw "Missing $f in $rerank" } }
    $rerankOnnx = $rerank
  }
}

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

$licenseDir = Join-Path $Dist 'licenses'
if (-not (Test-Path (Join-Path $licenseDir 'LICENSE.txt')) -or -not (Test-Path (Join-Path $licenseDir 'THIRD_PARTY_NOTICES.txt'))) {
  $repoRoot = Split-Path -Parent (Split-Path -Parent $here)
  $licenseDir = Join-Path $env:TEMP 'zhuin-licenses'
  New-Item -ItemType Directory -Force $licenseDir | Out-Null
  Copy-Item (Join-Path $repoRoot 'LICENSE') (Join-Path $licenseDir 'LICENSE.txt')
  Copy-Item (Join-Path $repoRoot 'THIRD_PARTY_NOTICES.txt') (Join-Path $licenseDir 'THIRD_PARTY_NOTICES.txt')
  Copy-Item (Join-Path $repoRoot 'crates\zhuin-core\data\emoji_LICENSE.txt') (Join-Path $licenseDir 'emoji_LICENSE.txt')
  Copy-Item (Join-Path $repoRoot 'crates\zhuin-core\data\english_LICENSE.txt') (Join-Path $licenseDir 'english_LICENSE.txt')
  Copy-Item (Join-Path $repoRoot 'crates\zhuin-core\data\t2s\LICENSE.txt') (Join-Path $licenseDir 'opencc_LICENSE.txt')
}

$args = @('build', (Join-Path $here 'Zhuin.wxs'), '-loc', (Join-Path $here 'Zhuin.zh-TW.wxl'), '-ext', 'WixToolset.UI.wixext', '-arch', 'x64', '-d', "Version=$Version",
          '-d', "DistDir=$((Resolve-Path $Dist).Path)", '-d', "SrcDir=$here", '-d', "LicenseDir=$((Resolve-Path $licenseDir).Path)", '-culture', 'zh-TW', '-o', $Out)
if ($Model) { $args += @('-d', "ModelDir=$((Resolve-Path $Model).Path)") }
if ($rerankZlm) { $args += @('-d', "RerankZlmDir=$((Resolve-Path $rerankZlm).Path)"); Write-Host "with ZLM1 int8 neural reranking from $rerankZlm" }
elseif ($rerankOnnx) { $args += @('-d', "RerankDir=$((Resolve-Path $rerankOnnx).Path)"); Write-Host "with legacy ONNX neural reranking from $rerankOnnx" }
& wix @args
if ($LASTEXITCODE -ne 0) { throw "wix build failed ($LASTEXITCODE)" }
Write-Host "Built $Out"
