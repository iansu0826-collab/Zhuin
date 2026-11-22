# Readings for new terms: pypinyin on the Simplified form (its phrase dictionary is keyed that
# way), with every part that is a lexicon word of 2+ characters read as in the lexicon, and a
# final 為 read ㄨㄟˊ (稱為, 名為). Output: word<TAB>reading<TAB>count
import sys
from pypinyin import pinyin, Style
from opencc import OpenCC
t2s = OpenCC('t2s')
lexr = {}
for l in open(sys.argv[1], encoding='utf-8'):
    p = l.rstrip('\n').split('\t')
    if len(p) >= 2 and len(p[0]) >= 2 and p[0] not in lexr:
        lexr[p[0]] = p[1].split()
for l in open(sys.argv[2], encoding='utf-8'):
    w, c = l.rstrip('\n').split('\t')[:2]
    s = t2s.convert(w)
    if len(s) != len(w):
        continue
    syl = [x[0] for x in pinyin(s, style=Style.BOPOMOFO, errors='ignore')]
    if len(syl) != len(w) or not all(syl):
        continue
    # lexicon words inside, longest first, left to right
    i = 0
    while i < len(w):
        for n in range(min(6, len(w) - i), 1, -1):
            r = lexr.get(w[i:i + n])
            if r and len(r) == n:
                syl[i:i + n] = r
                i += n
                break
        else:
            i += 1
    if len(w) >= 2 and w[-1] == '為':
        syl[-1] = 'ㄨㄟˊ'
    print(f'{w}\t{" ".join(syl)}\t{c}')
