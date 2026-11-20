#!/usr/bin/env python3
"""Correct pypinyin (Mainland) readings in word lists to Taiwan (MOE) readings.

Usage: taiwan_readings.py --moe-lexicon lexicon.tsv --moe dict-revised.json words.tsv > words_tw.tsv

For each character of a word whose reading is not one of the character's readings in the MOE
lexicon (a variant also has the readings of its standard character, 台 -> 臺): when exactly one
MOE reading has the same syllable with another tone (not light), use it (期 ㄑㄧ -> ㄑㄧˊ,
企 ㄑㄧˇ -> ㄑㄧˋ); otherwise keep the reading. A few colloquial words get a fixed reading.
"""
import argparse, json, re, sys

FIXED = {'幹嘛': 'ㄍㄢˋ ㄇㄚˊ'}

def toneless(r):
    return r.strip('ˊˇˋ˙')

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--moe-lexicon', required=True)
    ap.add_argument('--moe', required=True)
    ap.add_argument('words')
    a = ap.parse_args()
    moe = {}
    for line in open(a.moe_lexicon, encoding='utf-8'):
        p = line.rstrip('\n').split('\t')
        if len(p) >= 2 and len(p[0]) == 1 and p[1] not in moe.setdefault(p[0], []):
            moe[p[0]].append(p[1])
    for e in json.load(open(a.moe, encoding='utf-8')):
        t = e.get('title', '')
        if len(t) != 1:
            continue
        for h in e.get('heteronyms', []):
            for d in h.get('definitions', []):
                m = re.search(r'「(.)」的異體字', d.get('def', ''))
                if m:
                    for r in moe.get(m.group(1), []):
                        if r not in moe.setdefault(t, []):
                            moe[t].append(r)
    changed = 0
    for line in open(a.words, encoding='utf-8'):
        p = line.rstrip('\n').split('\t')
        if len(p) < 2:
            continue
        w, syl = p[0], p[1].split(' ')
        if w in FIXED:
            syl = FIXED[w].split(' ')
        elif len(syl) == len(w):
            for i, (ch, r) in enumerate(zip(w, syl)):
                rs = moe.get(ch)
                if not rs or r in rs:
                    continue
                same = [x for x in rs if toneless(x) == toneless(r) and '˙' not in x]
                if len(same) == 1 and '˙' not in r:
                    syl[i] = same[0]
        new = ' '.join(syl)
        changed += new != p[1]
        p[1] = new
        print('\t'.join(p))
    print(f'{changed} readings corrected', file=sys.stderr)

if __name__ == '__main__':
    main()
