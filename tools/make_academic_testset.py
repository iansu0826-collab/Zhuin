# Clauses of the held-out test sets that contain a NAER academic term (3+ characters).
import sys, random
terms = set()
for l in open(sys.argv[1], encoding='utf-8'):
    t = l.split('\t')[0]
    if len(t) >= 4:
        terms.add(t)
out = []
for path in sys.argv[2:]:
    for l in open(path, encoding='utf-8'):
        r, text = l.rstrip('\n').split('\t')
        hits = {text[i:i+n] for n in range(4, 9) for i in range(len(text) - n + 1)} & terms
        if hits:
            out.append(l)
random.seed(14)
random.shuffle(out)
sys.stderr.write(f'{len(out)} clauses with a term\n')
sys.stdout.writelines(out[:3000])
