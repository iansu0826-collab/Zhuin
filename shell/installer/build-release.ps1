<#
.SYNOPSIS  Build everything for a release on Windows (the release workflow on msi-download runs
           it from the source commit): engine DLLs (x64, x86), TSF shell, settings program, MSI.
.PARAMETER Model    folder containing model.bin, and rerank\ for neural reranking (preferred: rerank.zlm + vocab.tsv;
                    legacy: rerank.onnx, rerank_vocab.txt, onnxruntime.dll and the Visual C++ runtime DLLs)
.PARAMETER Version  product version (a.b.c)
.PARAMETER Out      output .msi path
Run from the repository root. Needs Rust (MSVC), CMake with Visual Studio, and the .NET SDK.
#>
param([Parameter(Mandatory)] [string] $Model, [Parameter(Mandatory)] [string] $Version, [Parameter(Mandatory)] [string] $Out)
$ErrorActionPreference = 'Stop'
function Run($exe) { & $exe @args; if ($LASTEXITCODE -ne 0) { throw "$exe $args failed ($LASTEXITCODE)" } }
$env:CARGO_BUILD_JOBS = '12'
Run rustup target add i686-pc-windows-msvc x86_64-pc-windows-msvc
Run cargo build --release -j 12 -p zhuin-ffi --target x86_64-pc-windows-msvc
Run cargo build --release -j 12 -p zhuin-ffi --target i686-pc-windows-msvc
Run cmake -S shell -B build/x64 -A x64
Run cmake --build build/x64 --config Release -j 12
Run cmake -S shell -B build/x86 -A Win32
Run cmake --build build/x86 --config Release -j 12
$dist = 'build/release-dist'
Remove-Item $dist -Recurse -Force -ErrorAction SilentlyContinue
# The online updater must know a public key and pass its tests, or installed copies could never be updated.
Run build/x64/Release/zhuin_update_tests.exe
if (-not (Select-String -Path shell/src/update_keys.h -Pattern '\{[1-9][0-9]*, "[0-9a-f]{128}"\}' -Quiet)) {
  throw 'No update key in shell/src/update_keys.h: run tools/update/new-key.ps1 first.'
}
# The MSI's version and the programs' own (zhuin.rc) must agree: updates compare the latter.
$fileVersion = (Get-Item build/x64/Release/zhuin_tip.dll).VersionInfo.FileVersionRaw
if ("$($fileVersion.Major).$($fileVersion.Minor).$($fileVersion.Build)" -ne $Version) { throw "zhuin.rc says $fileVersion, not $Version" }
New-Item -ItemType Directory -Force "$dist/x64", "$dist/x86", "$dist/licenses" | Out-Null
Copy-Item build/x64/Release/zhuin_tip.dll, build/x64/Release/zhuin_settings.exe, build/x64/Release/zhuin_keyboard.exe, build/x64/Release/zhuin_update.exe, target/x86_64-pc-windows-msvc/release/zhuin_ffi.dll "$dist/x64/"
Copy-Item build/x86/Release/zhuin_tip.dll, target/i686-pc-windows-msvc/release/zhuin_ffi.dll "$dist/x86/"
Copy-Item LICENSE "$dist/licenses/LICENSE.txt"
Copy-Item THIRD_PARTY_NOTICES.txt "$dist/licenses/THIRD_PARTY_NOTICES.txt"
Copy-Item crates/zhuin-core/data/emoji_LICENSE.txt "$dist/licenses/emoji_LICENSE.txt"
Copy-Item crates/zhuin-core/data/english_LICENSE.txt "$dist/licenses/english_LICENSE.txt"
Copy-Item crates/zhuin-core/data/t2s/LICENSE.txt "$dist/licenses/opencc_LICENSE.txt"
./shell/installer/build-msi.ps1 -Dist $dist -Model $Model -Version $Version -Out $Out
