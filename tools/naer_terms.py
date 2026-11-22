# Chinese terms from the NAER (樂詞網) ODS files: term<TAB>field, one per line (unique).
import sys, os, re, glob
sys.path.insert(0, os.path.dirname(__file__))
from ods_rows import rows
SKIP = ('物種名錄', '外國學者人名譯名', '外國地名譯名', '音樂家', '樂團名', '歌劇譯名', '科學家', '結構式', '有機化合物', '無機化合物', '硼化合物', '化學元素一覽表', '藥物名稱', '用字之讀音')
HAN = re.compile(r'^[一-鿿]{2,8}$')
seen = {}
root = sys.argv[1]
for path in sorted(glob.glob(os.path.join(root, '*', '*.ods'))):
    field = re.sub(r'(壓縮檔)?(_[A-Za-z0-9]{7})?_\d+\.ods$', '', os.path.basename(path))
    if any(k in field for k in SKIP):
        continue
    col = None
    for r in rows(path):
        if col is None:
            col = r.index('中文名稱') if '中文名稱' in r else -1
            continue
        if col < 0 or col >= len(r):
            continue
        cell = re.sub(r'[\[［(（〔【][^\]］)）〕】]*[\]］)）〕】]', '', r[col])
        for t in re.split(r'[;；,，、/／\n]| 或 ', cell):
            t = t.strip()
            if HAN.match(t) and t not in seen:
                seen[t] = field
for t, f in seen.items():
    print(f'{t}\t{f}')
