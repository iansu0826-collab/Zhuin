#!/usr/bin/env python3
"""Add every Chinese character the lexicon lacks as a single-character word, so that rare
characters (芶, 兙 …) can still be typed.

Usage: add_missing_chars.py --moe dict-revised.json --lexicon lexicon.tsv > extra_chars.tsv

Characters: all Big5 (cp950) hanzi, plus CJK Unified Ideographs (basic block, Extension A and
Extensions B to I) that are not Simplified-only forms. Readings, in this order:
  1. a variant (「X」的異體字 in the MOE dictionary) takes the readings of X from the lexicon;
  2. pypinyin's per-character readings (from Unicode Unihan), converted to Bopomofo.
Characters without any reading are skipped (listed on stderr).
"""
import argparse, json, re, sys
from pypinyin import pinyin, Style
from pypinyin.pinyin_dict import pinyin_dict
from opencc import OpenCC

s2t = OpenCC('s2t').convert

def is_big5(c):
    try:
        return len(c.encode('cp950')) == 2
    except UnicodeEncodeError:
        return False

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--moe', required=True)
    ap.add_argument('--lexicon', required=True)
    a = ap.parse_args()
    readings = {}
    for line in open(a.lexicon, encoding='utf-8'):
        p = line.rstrip('\n').split('\t')
        if len(p) >= 2 and len(p[0]) == 1:
            readings.setdefault(p[0], []).append(p[1])
    variant_of = {}
    for e in json.load(open(a.moe, encoding='utf-8')):
        t = e.get('title', '')
        if len(t) != 1:
            continue
        for h in e.get('heteronyms', []):
            for d in h.get('definitions', []):
                m = re.search(r'「(.)」的異體字', d.get('def', ''))
                if m:
                    variant_of.setdefault(t, []).append(m.group(1))
    chars = []
    # Extensions B to I (U+20000 ...) as well: rare characters of names and old texts.
    ext = list(range(0x20000, 0x2A6E0)) + list(range(0x2A700, 0x2EBF0)) + list(range(0x2EBF0, 0x2EE60)) + list(range(0x30000, 0x323B0))
    for i in list(range(0x3400, 0x4DC0)) + list(range(0x4E00, 0xA000)) + list(range(0xF900, 0xFB00)) + ext:
        c = chr(i)
        if c in readings:
            continue
        if is_big5(c) or ((i < 0xF900 or i >= 0x20000) and s2t(c) == c):
            chars.append(c)
    added = 0
    missing = []
    for c in chars:
        rs = []
        for std in variant_of.get(c, []):
            for r in readings.get(std, []):
                if r not in rs:
                    rs.append(r)
        if not rs and ord(c) in pinyin_dict:
            for r in pinyin(c, style=Style.BOPOMOFO, heteronym=True, errors='ignore')[0]:
                if r.endswith('˙'):
                    r = '˙' + r[:-1]  # light tone mark first, as in the lexicon
                if r and r not in rs:
                    rs.append(r)
        if not rs:
            missing.append(c)
            continue
        for r in rs:
            print(f'{c}\t{r}\t1')
        added += 1
    print(f'added {added} characters; no reading for {len(missing)}: {"".join(missing[:80])}', file=sys.stderr)

if __name__ == '__main__':
    main()
