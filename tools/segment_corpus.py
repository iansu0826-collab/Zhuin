#!/usr/bin/env python3
"""Word-segment a corpus with jieba (traditional-aware dictionary) so that
`zhuin train` can use real word boundaries instead of greedy matching.

Usage:
  segment_corpus.py --dict dict.txt.big --lexicon lexicon.tsv [--jobs 4] in.txt > corpus_seg.txt

* `dict.txt.big` is jieba's traditional-friendly dictionary
  (https://github.com/fxsjy/jieba/tree/master/extra_dict).
* Lexicon words missing from that dictionary are added with a low frequency,
  so words the engine knows can still be produced, but common words win.
* HMM is disabled: unknown strings fall back to single characters, which the
  trainer then re-segments against the lexicon.
Output: one line per input line, tokens separated by a single space.
"""
import argparse, os, sys, tempfile
from multiprocessing import Pool

_jieba = None


def build_dictionary(dict_path, lexicon_path, out_path, lex_freq):
    seen = set()
    with open(out_path, "w", encoding="utf-8") as out:
        with open(dict_path, encoding="utf-8") as f:
            for line in f:
                parts = line.split()
                if len(parts) >= 2 and parts[1].isdigit():
                    seen.add(parts[0])
                    out.write(f"{parts[0]} {parts[1]}\n")
        with open(lexicon_path, encoding="utf-8") as f:
            for line in f:
                w = line.split("\t", 1)[0]
                if w and not w.startswith("#") and w not in seen and len(w) >= 2:
                    seen.add(w)
                    out.write(f"{w} {lex_freq}\n")


def init(dict_path):
    global _jieba
    import jieba
    jieba.setLogLevel(60)
    jieba.set_dictionary(dict_path)
    jieba.initialize()
    _jieba = jieba


def seg(line):
    line = line.strip()
    if not line:
        return ""
    return " ".join(w for w in _jieba.cut(line, HMM=False) if w.strip())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("input")
    ap.add_argument("--dict", required=True)
    ap.add_argument("--lexicon", required=True)
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 1)
    ap.add_argument("--lex-freq", type=int, default=3)
    a = ap.parse_args()
    with tempfile.TemporaryDirectory() as td:
        merged = os.path.join(td, "dict.txt")
        build_dictionary(a.dict, a.lexicon, merged, a.lex_freq)
        with Pool(a.jobs, initializer=init, initargs=(merged,)) as pool, \
                open(a.input, encoding="utf-8") as f:
            for out in pool.imap(seg, f, chunksize=200):
                if out:
                    sys.stdout.write(out + "\n")


if __name__ == "__main__":
    main()
