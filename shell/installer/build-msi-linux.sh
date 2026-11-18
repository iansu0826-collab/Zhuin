#!/usr/bin/env bash
# Build Zhuin.msi on Linux with wixl (apt install wixl).
# Usage: build-msi-linux.sh <dist dir with x64/ x86/> <model dir with model.bin> <version> <out.msi>
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
dist="$(cd "$1" && pwd)"; model="$(cd "$2" && pwd)"; version="$3"; out="$4"
for f in x64/zhuin_tip.dll x64/zhuin_ffi.dll x64/zhuin_settings.exe x86/zhuin_tip.dll x86/zhuin_ffi.dll; do
  [ -f "$dist/$f" ] || { echo "missing $dist/$f" >&2; exit 1; }
done
[ -f "$model/model.bin" ] || { echo "missing $model/model.bin" >&2; exit 1; }
wixl -a x64 -D Version="$version" -D DistDir="$dist" -D ModelDir="$model" -D SrcDir="$here" \
     -o "$out" "$here/Zhuin-wixl.wxs"
echo "built $out"
