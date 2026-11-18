#!/usr/bin/env bash
# Download, extract and normalise the remaining zhwiki article dumps
# (parts 2-6; part 1 is handled by the main DATA.md pipeline), in parallel.
#
# Usage: tools/build_wiki_parts.sh [JOBS]    (default 4)
# Output: data/build/wiki_part_<n>.txt  (traditional Chinese, one paragraph per line)
set -euo pipefail
cd "$(dirname "$0")/.."
JOBS="${1:-4}"
BASE=https://dumps.wikimedia.org/zhwiki/latest
PARTS=(
  2.xml-p187713p630160
  3.xml-p630161p1389648
  4.xml-p1389649p2889648
  4.xml-p2889649p3391029
  5.xml-p3391030p4891029
  5.xml-p4891030p5596379
  6.xml-p5596380p7096379
  6.xml-p7096380p8596379
  6.xml-p8596380p9649463
)
mkdir -p data/raw data/build

one() {
  local p="$1" f="zhwiki-latest-pages-articles$1.bz2"
  local out="data/build/wiki_part_${p//[^0-9a-z]/_}.txt"
  [ -s "$out" ] && { echo "skip $p"; return; }
  echo "start $p"
  curl -fsS --retry 3 -o "data/raw/$f" "$BASE/$f"
  python3 -I tools/extract_wiki.py "data/raw/$f" 2>/dev/null \
    | python3 -I tools/prepare_corpus.py --s2t /dev/stdin > "$out.tmp"
  mv "$out.tmp" "$out"
  rm -f "data/raw/$f"
  echo "done $p $(wc -c < "$out") bytes"
}
export -f one
export BASE
printf '%s\n' "${PARTS[@]}" | xargs -P "$JOBS" -I{} bash -c 'one {}'
