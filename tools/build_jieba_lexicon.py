#!/usr/bin/env python3
"""Extend the lexicon with common words from jieba's dictionary, and write a frequency prior.

Usage:
  build_jieba_lexicon.py --jieba dict.txt.big --lexicon lexicon.tsv --min-freq 40 \
      --out-lexicon lexicon_ext.tsv --out-prior prior.tsv

* New words (CJK only, 2-8 chars, jieba frequency >= --min-freq, not already in the lexicon) get a reading from
  pypinyin (Bopomofo; pypinyin's phrase dictionary handles most multi-reading characters, but it is not perfect).
* Simplified-only words are dropped from the lexicon extension; in the prior their counts go to the Taiwan form.
* The prior file lists `word<TAB>jieba_frequency` for every lexicon word jieba knows. `zhuin train --prior` mixes
  it into the unigram level so that common words beat rare homophones (不行 > 步行, 默認 > 末任).
"""
import argparse, re
from pypinyin import pinyin, Style
from opencc import OpenCC

_s2t = OpenCC('s2t').convert
_t2tw = OpenCC('t2tw').convert  # Traditional -> Taiwan standard forms (羣衆 -> 群眾)


def is_traditional(w):
    """jieba's dictionary mixes Simplified words (说法, 后者). Keep only words that are unchanged by
    Simplified->Traditional conversion and already in Taiwan standard forms (no variant characters)."""
    return _s2t(w) == w and _t2tw(w) == w

CJK = re.compile(r"^[㐀-䶿一-鿿]+$")
TONE = re.compile(r"[ˊˇˋ˙]")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--jieba", required=True)
    ap.add_argument("--lexicon", required=True)
    ap.add_argument("--min-freq", type=int, default=40)
    ap.add_argument("--out-lexicon", required=True)
    ap.add_argument("--out-prior", required=True)
    ap.add_argument("--corpus-counts",
                    help="word<TAB>reading<TAB>count file (a trained model's lexicon.tsv): splits the counts of "
                         "words written the same in Simplified and in Traditional (了解, 里) by Taiwan usage")
    a = ap.parse_args()

    have = set()
    with open(a.lexicon, encoding="utf-8") as f:
        for line in f:
            if line.strip() and not line.startswith("#"):
                have.add(line.split("\t", 1)[0])

    jieba = {}
    with open(a.jieba, encoding="utf-8") as f:
        for line in f:
            p = line.split()
            if len(p) >= 2 and p[1].isdigit():
                # Some words are listed twice (這 261791 r, 這 7 zg): keep the larger count.
                jieba[p[0]] = max(jieba.get(p[0], 0), int(p[1]))

    added = skipped = 0
    with open(a.out_lexicon, "w", encoding="utf-8") as out:
        with open(a.lexicon, encoding="utf-8") as f:
            for line in f:
                out.write(line)
        for w, freq in sorted(jieba.items(), key=lambda x: -x[1]):
            if freq < a.min_freq or w in have or not CJK.match(w) or not (2 <= len(w) <= 8) or not is_traditional(w):
                continue
            syl = [x[0] for x in pinyin(w, style=Style.BOPOMOFO, errors="ignore")]
            if len(syl) != len(w) or any(not s for s in syl):
                skipped += 1
                continue
            out.write(f"{w}\t{' '.join(syl)}\t1\n")
            added += 1
    # Many common words are listed only (or with their real count only) in Simplified form
    # (因为 35698, no 因為; 为 295952 but 為 105): those counts go to the Taiwan form, keeping
    # the larger count when both are listed.
    # Some of them are also correct Traditional words (了解, 宣布, 里, 游): a dictionary word
    # whose Simplified-to-Traditional conversion differs. Its count is shared between the two
    # forms by how often each appears in the corpus (了解 139k : 瞭解 80k, 里 256k : 裡 776k);
    # without corpus counts it goes to the converted form, as before.
    corpus = {}
    if a.corpus_counts:
        with open(a.corpus_counts, encoding="utf-8") as f:
            for line in f:
                p = line.rstrip("\n").split("\t")
                if len(p) >= 3:
                    try:
                        corpus[p[0]] = corpus.get(p[0], 0.0) + float(p[2])
                    except ValueError:
                        pass
    prior = {}
    def put(w, f):
        if CJK.match(w) and f >= 1:
            prior[w] = max(prior.get(w, 0), int(round(f)))
    for w, freq in jieba.items():
        if not CJK.match(w):
            continue
        if is_traditional(w):
            put(w, freq)
            continue
        t = _t2tw(_s2t(w))
        if w in have and t != w and corpus:
            cw, ct = corpus.get(w, 0.0), corpus.get(t, 0.0)
            share = (cw + 1) / (cw + ct + 2)
            put(w, freq * share)
            put(t, freq * (1 - share))
        else:
            put(t, freq)
    # jieba often lists such a pair twice with the same count (了解 11774, 瞭解 11774): the shares
    # replace both, so the two forms together keep the count once.
    if corpus:
        for w, freq in jieba.items():
            if not CJK.match(w) or w not in have or is_traditional(w):
                continue
            t = _t2tw(_s2t(w))
            if t == w or not CJK.match(t):
                continue
            f = max(freq, jieba.get(t, 0))
            cw, ct = corpus.get(w, 0.0), corpus.get(t, 0.0)
            share = (cw + 1) / (cw + ct + 2)
            prior[w] = max(1, int(round(f * share)))
            prior[t] = max(1, int(round(f * (1 - share))))
    with open(a.out_prior, "w", encoding="utf-8") as out:
        for w, freq in prior.items():
            out.write(f"{w}\t{freq}\n")
    print(f"added {added} words, skipped {skipped}; prior words {len(jieba)}")

if __name__ == "__main__":
    main()
