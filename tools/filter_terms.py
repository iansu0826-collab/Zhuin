# Keep academic terms that are words, not phrases: no particles, not "word + locative/function char".
import sys
from opencc import OpenCC
t2s, s2t = OpenCC('t2s'), OpenCC('s2twp')
lex = set(l.split('\t')[0] for l in open(sys.argv[1], encoding='utf-8'))
minc = int(sys.argv[3])
PART = set('的了著呢嗎吧啊啦喔哦嘛呀咧')
TAIL = set('上中內後前下裡外時到為是在和與及等們地得過起來去完好')
HEAD = set('在把被對從和與是為於向往給讓使由將就也都還又很最更太不沒再較')
for l in open(sys.argv[2], encoding='utf-8'):
    w, c = l.rstrip('\n').split('\t')
    if int(c) < minc or any(ch in PART for ch in w):
        continue
    if len(w) >= 3 and ((w[-1] in TAIL and w[:-1] in lex) or (w[0] in HEAD and w[1:] in lex)):
        continue
    if len(w) >= 3 and w[0] in '一這那每某各幾' and w[1:] in lex:  # 一段時間, 這個問題
        continue
    if len(w) == 2 and (w[0] in HEAD or w[1] in set('後前時到過起來去完好')) :  # 很高, 死後, 拿起
        continue
    if w.startswith(('幾乎', '再一', '最後一')):
        continue
    # Taiwan forms only: 關于 / 聯系 / 范圍 are mainland forms in Traditional characters.
    norm = lambda x: x.replace('臺', '台')
    if norm(s2t.convert(t2s.convert(w))) != norm(w):
        continue
    print(f'{w}\t{c}')
