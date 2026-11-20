#!/usr/bin/env python3
"""Primary (most common) reading of every character, and of every longer word, that has several
readings in the lexicon.

Usage: char_primary_reading.py --lexicon lexicon.tsv --moe dict-revised.json > char_primary.tsv

Characters: pypinyin lists a character's readings most common first; its first reading is used
when it is one of the character's lexicon readings, else the MOE dictionary's first reading.
Words: pypinyin's reading of the whole word (大家 -> ㄉㄚˋ ㄐㄧㄚ, not the classical ㄉㄚˋ ㄍㄨ the
dictionary lists first). `zhuin train --primary` splits counts over readings with it.
"""
import argparse, json, re, sys
from pypinyin import pinyin, Style

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--lexicon', required=True)
    ap.add_argument('--moe', required=True)
    a = ap.parse_args()
    readings = {}
    words = {}
    for line in open(a.lexicon, encoding='utf-8'):
        p = line.rstrip('\n').split('\t')
        if len(p) < 2:
            continue
        table = readings if len(p[0]) == 1 else words
        if p[1] not in table.setdefault(p[0], []):
            table[p[0]].append(p[1])
    moe_first = {}
    bpmf = re.compile(r'[ㄅ-ㄯˇˊˋ˙]+')
    for e in json.load(open(a.moe, encoding='utf-8')):
        t = e.get('title', '')
        if len(t) == 1 and t not in moe_first:
            for h in e.get('heteronyms', []):
                syl = bpmf.findall(h.get('bopomofo', ''))
                if len(syl) == 1:
                    moe_first[t] = syl[0]
                    break
    n = 0
    for c, rs in readings.items():
        if len(rs) < 2:
            continue
        first = None
        py = pinyin(c, style=Style.BOPOMOFO, heteronym=True, errors='ignore')
        for r in (py[0][:1] if py and py[0] else []):
            if r.endswith('˙'):
                r = '˙' + r[:-1]
            if r in rs:
                first = r
        if first is None and moe_first.get(c) in rs:
            first = moe_first[c]
        if first:
            print(f'{c}\t{first}')
            n += 1
    m = 0
    for w, rs in words.items():
        if len(rs) < 2:
            continue
        syl = []
        for x in pinyin(w, style=Style.BOPOMOFO, errors='ignore'):
            r = x[0] if x else ''
            if r.endswith('˙'):
                r = '˙' + r[:-1]
            syl.append(r)
        r = ' '.join(syl)
        if r in rs:
            print(f'{w}\t{r}')
            m += 1
    print(f'{n} characters, {m} words', file=sys.stderr)

if __name__ == '__main__':
    main()
