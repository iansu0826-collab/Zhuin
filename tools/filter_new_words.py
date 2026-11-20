#!/usr/bin/env python3
"""Pick new words from newword's candidates: frequent, cohesive (PMI), free on both sides
(boundary entropy), not a fragment of a longer candidate, Traditional, with a pypinyin reading."""
import sys, re, argparse
from pypinyin import pinyin, Style
from opencc import OpenCC
s2t = OpenCC('s2t').convert; t2tw = OpenCC('t2tw').convert
t2s = OpenCC('t2s').convert; s2tw = OpenCC('s2tw').convert
ap = argparse.ArgumentParser()
ap.add_argument('cands'); ap.add_argument('--lexicon', required=True)
ap.add_argument('--min-freq', type=int, default=200); ap.add_argument('--min-pmi', type=float, default=5.0)
ap.add_argument('--min-ent', type=float, default=2.0)
a = ap.parse_args()
have = set()
for line in open(a.lexicon, encoding='utf-8'):
    have.add(line.split('\t', 1)[0])
# characters used in ordinary words (variant forms like 硏 are not), and fragments of known words
from collections import Counter
char_use = Counter(ch for w in have if len(w) >= 2 for ch in set(w))
frag_of_known = set()
for w in have:
    if len(w) >= 4:
        for i in range(len(w)):
            for j in range(i + 3, len(w) + 1):
                if j - i < len(w): frag_of_known.add(w[i:j])
c = {}
for line in open(a.cands, encoding='utf-8'):
    w, f, pmi, le, re_ = line.rstrip('\n').split('\t')
    c[w] = (int(f), float(pmi), float(le), float(re_))
EDGE = set('的了是在和與及也都就而把被著過之於或但並且即')
out = []
for w, (f, pmi, le, ri) in c.items():
    if f < a.min_freq or pmi < a.min_pmi or min(le, ri) < a.min_ent or w in have: continue
    if w[0] in EDGE or w[-1] in EDGE: continue
    if s2t(w) != w or t2tw(w) != w: continue
    # conversion errors in the corpus (密蘇裡, 幹擾, 無綫): not unchanged by a round trip
    if s2tw(t2s(w)) != w: continue
    # phrases and fragments (想了想, 縣的非)
    if any(ch in w for ch in '的了著'): continue
    if any(char_use[ch] < 3 for ch in w): continue
    if w in frag_of_known: continue
    out.append((w, f, pmi, le, ri))
# subsumption check with an index of candidates by contained substring (only lengths up to 5)
longer = {}
for x, (fx, *_ ) in c.items():
    for i in range(len(x)):
        for j in range(i + 2, len(x) + 1):
            if j - i < len(x):
                s = x[i:j]
                if fx > longer.get(s, 0): longer[s] = fx
res = []
for w, f, pmi, le, ri in out:
    if longer.get(w, 0) >= 0.6 * f: continue
    syl = [x[0] for x in pinyin(w, style=Style.BOPOMOFO, errors='ignore')]
    if len(syl) != len(w) or any(not s for s in syl): continue
    res.append((f, w, ' '.join(syl), pmi, le, ri))
res.sort(reverse=True)
for f, w, r, pmi, le, ri in res:
    print(f"{w}\t{r}\t{f}\t{pmi:.1f}\t{le:.1f}\t{ri:.1f}")
print(len(res), file=sys.stderr)
