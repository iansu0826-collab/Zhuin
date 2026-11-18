#!/usr/bin/env python3
"""Short-input test: sample common 2-3 character words (probability proportional to frequency,
i.e. the way people actually type) and use pypinyin's reading. Output: reading<TAB>word.

Usage: make_wordtest.py prior.tsv --n 1500 --seed 1 > test_words.tsv
Readings come from pypinyin and are noisy for heteronyms, so treat small differences with care.
"""
import argparse, random, re
from pypinyin import pinyin, Style

CJK = re.compile(r"^[㐀-䶿一-鿿]+$")
ap = argparse.ArgumentParser()
ap.add_argument("prior")
ap.add_argument("--n", type=int, default=1500)
ap.add_argument("--seed", type=int, default=1)
ap.add_argument("--min-freq", type=int, default=50)
a = ap.parse_args()

words, weights = [], []
for line in open(a.prior, encoding="utf-8"):
    p = line.split()
    if len(p) >= 2 and p[1].isdigit() and 2 <= len(p[0]) <= 3 and CJK.match(p[0]) and int(p[1]) >= a.min_freq:
        words.append(p[0]); weights.append(int(p[1]))
random.seed(a.seed)
seen = set()
for w in random.choices(words, weights, k=a.n * 3):
    if w in seen:
        continue
    syl = [x[0] for x in pinyin(w, style=Style.BOPOMOFO, errors="ignore")]
    if len(syl) != len(w):
        continue
    seen.add(w)
    print(" ".join(syl) + "\t" + w)
    if len(seen) >= a.n:
        break
