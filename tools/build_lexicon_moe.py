#!/usr/bin/env python3
"""Convert the MOE 重編國語辭典 (g0v/moedict-data `dict-revised.json` format) into
zhuin lexicon TSV: word<TAB>reading<TAB>count.

Usage: build_lexicon_moe.py dict-revised.json > data/build/lexicon.tsv

Each heteronym's `bopomofo` field becomes one reading. Entries containing
non-CJK characters (e.g. `{[xxxx]}` glyph placeholders) are skipped. Counts are
set to 1; real frequencies come from `zhuin train` over a corpus.
"""
import json, re, sys

CJK = re.compile(r"^[㐀-䶿一-鿿豈-﫿]+$")
BPMF = re.compile(r"[ㄅ-ㄯˇˊˋ˙]+")

def main(path):
    seen = set()
    with open(path, encoding="utf-8") as f:
        data = json.load(f)
    for ent in data:
        word = ent.get("title", "")
        if not CJK.match(word):
            continue
        for het in ent.get("heteronyms", []):
            bp = het.get("bopomofo", "")
            # variants are separated by U+3000 or '/' ; take the first reading only
            bp = re.split(r"[　/]{2,}|\s{2,}", bp.strip())[0]
            syl = BPMF.findall(bp)
            if len(syl) != len(word):
                continue  # keep one syllable per character
            reading = " ".join(syl)
            if (word, reading) in seen:
                continue
            seen.add((word, reading))
            print(f"{word}\t{reading}\t1")

if __name__ == "__main__":
    main(sys.argv[1])
