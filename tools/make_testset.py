#!/usr/bin/env python3
"""Build an evaluation TSV (reading<TAB>text) from held-out sentences.

Usage: make_testset.py heldout.txt [--max-len 20] > test.tsv

Readings come from pypinyin (pip install pypinyin). Its Bopomofo output is
imperfect on heteronyms (多音字), so treat the result as a *noisy* benchmark and
spot-check or hand-correct before trusting small differences.
"""
import argparse, re
from pypinyin import pinyin, Style

CJK = re.compile(r"^[㐀-䶿一-鿿]+$")

ap = argparse.ArgumentParser()
ap.add_argument("file")
ap.add_argument("--max-len", type=int, default=20)
a = ap.parse_args()

def norm(s):
    # pypinyin: first tone unmarked, light tone as leading U+02D9 -> already our format
    return s

with open(a.file, encoding="utf-8") as f:
    for line in f:
        for clause in re.split(r"[^㐀-䶿一-鿿]+", line.strip()):
            if not (4 <= len(clause) <= a.max_len) or not CJK.match(clause):
                continue
            syl = [norm(x[0]) for x in pinyin(clause, style=Style.BOPOMOFO, errors="ignore")]
            if len(syl) == len(clause):
                print(" ".join(syl) + "\t" + clause)
