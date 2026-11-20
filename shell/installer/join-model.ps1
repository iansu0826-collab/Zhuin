<#
.SYNOPSIS  Join the language model split into parts (model.bin.001, .002 ... on the msi-download
           branch: files in a repository are limited to 100 MB) and check it against MODEL_SHA256.
.PARAMETER Parts  folder with model.bin.0* and MODEL_SHA256
.PARAMETER Out    folder to write model.bin into
#>
param([Parameter(Mandatory)] [string] $Parts, [Parameter(Mandatory)] [string] $Out)
$ErrorActionPreference = 'Stop'
$files = Get-ChildItem (Join-Path $Parts 'model.bin.0*') | Sort-Object Name
if (-not $files) { throw "no model.bin.0* in $Parts" }
New-Item -ItemType Directory -Force $Out | Out-Null
$dest = Join-Path $Out 'model.bin'
$w = [System.IO.File]::Create($dest)
try { foreach ($f in $files) { $r = [System.IO.File]::OpenRead($f.FullName); try { $r.CopyTo($w) } finally { $r.Close() } } }
finally { $w.Close() }
$expected = (Get-Content (Join-Path $Parts 'MODEL_SHA256') -Raw).Trim().ToUpper()
$actual = (Get-FileHash $dest -Algorithm SHA256).Hash
Write-Host "model.bin: $([math]::Round((Get-Item $dest).Length / 1MB)) MB from $($files.Count) parts, SHA-256 $actual"
if ($actual -ne $expected) { throw "SHA-256 mismatch: expected $expected" }
