# OpenSubtitles zh_TW lines -> training text and held-out lines.
# Drops lines with Simplified-only characters, lines without Chinese, and duplicates;
# every 100th distinct line goes to the held-out file.
import sys, gzip, re
from opencc import OpenCC
s2t = OpenCC('s2t')
han = re.compile(r'[一-鿿]')
seen = set()
train = open(sys.argv[-2], 'w', encoding='utf-8')
held = open(sys.argv[-1], 'w', encoding='utf-8')
n = kept = simp = 0
for path in sys.argv[1:-2]:
    for line in gzip.open(path, 'rt', encoding='utf-8', errors='ignore'):
        n += 1
        t = re.sub(r'^\s*-\s*', '', line.strip())
        t = re.sub(r'\{[^}]*\}|<[^>]*>', '', t).strip()
        if len(han.findall(t)) < 2 or t in seen:
            continue
        seen.add(t)
        if s2t.convert(t) != t:
            simp += 1
            continue
        kept += 1
        (held if kept % 100 == 0 else train).write(t + '\n')
sys.stderr.write(f'read {n} lines, kept {kept}, dropped simplified {simp}\n')
