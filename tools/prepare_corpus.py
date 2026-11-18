#!/usr/bin/env python3
"""Normalize raw text (Wikipedia / news) into one clause-ish line per row.

Usage: prepare_corpus.py [--s2t] [--heldout-every N --heldout-out FILE] in.txt... > corpus.txt

* Optional `--s2t` converts Simplified -> Traditional with OpenCC (pip install opencc-python-reimplemented);
  zhwiki dumps mix both scripts, so use it unless you pulled a pure zh-tw variant.
* Keeps only lines that are >= 80% CJK, strips wiki markup remnants.
* `--heldout-every N` diverts every Nth line into a held-out file, used to
  build an evaluation set that does not overlap training data.
"""
import argparse, re, sys

CJK = re.compile(r"[㐀-䶿一-鿿豈-﫿]")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("files", nargs="+")
    ap.add_argument("--s2t", action="store_true")
    ap.add_argument("--heldout-every", type=int, default=0)
    ap.add_argument("--heldout-out")
    a = ap.parse_args()
    conv = None
    if a.s2t:
        from opencc import OpenCC
        conv = OpenCC("s2twp").convert
    held = open(a.heldout_out, "w", encoding="utf-8") if a.heldout_every and a.heldout_out else None
    n = 0
    for path in a.files:
        with open(path, encoding="utf-8", errors="ignore") as f:
            for line in f:
                line = re.sub(r"<[^>]+>|\[\[|\]\]|\{\{.*?\}\}", "", line).strip()
                if len(line) < 6:
                    continue
                if len(CJK.findall(line)) < 0.8 * len(line.replace("，", "").replace("。", "")):
                    continue
                if conv:
                    line = conv(line)
                n += 1
                if held and n % a.heldout_every == 0:
                    held.write(line + "\n")
                else:
                    sys.stdout.write(line + "\n")

if __name__ == "__main__":
    main()
