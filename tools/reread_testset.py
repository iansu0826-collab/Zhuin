# Better readings for test clauses: pypinyin on the Simplified form, and the lexicon's reading
# for every lexicon word of 2+ characters inside (longest first). Input/output: reading<TAB>text
import sys, jieba, logging
jieba.setLogLevel(logging.WARNING)
jieba.set_dictionary(sys.argv[3])
from pypinyin import pinyin, Style
from opencc import OpenCC
t2s = OpenCC('t2s')
lexr = {}
for l in open(sys.argv[1], encoding='utf-8'):
    p = l.rstrip('\n').split('\t')
    if len(p) >= 2 and len(p[0]) >= 2 and p[0] not in lexr and len(p[1].split()) == len(p[0]):
        lexr[p[0]] = p[1].split()
for l in open(sys.argv[2], encoding='utf-8'):
    w = l.rstrip('\n').split('\t')[-1]
    s = t2s.convert(w)
    syl = [x[0] for x in pinyin(s, style=Style.BOPOMOFO, errors='ignore')] if len(s) == len(w) else []
    if len(syl) != len(w) or not all(syl):
        continue
    i = 0
    for tok in jieba.cut(w, HMM=False):
        r = lexr.get(tok) if len(tok) >= 2 else None
        if r:
            syl[i:i + len(tok)] = r
        i += len(tok)
    print(f'{" ".join(syl)}\t{w}')
