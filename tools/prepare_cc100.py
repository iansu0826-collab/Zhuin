#!/usr/bin/env python3
"""Filter a CC-100 zh-Hant text stream into a Taiwan-style colloquial training corpus.

Usage:
  xz -dc zh-Hant.part.xz | head -c 3000M | python3 prepare_cc100.py --out corpus_cc.txt --heldout heldout_cc.txt [--jobs 4]

CC-100 zh-Hant mixes Taiwan, Hong Kong (incl. Cantonese) and some Simplified text. We keep lines that are
mostly CJK, and drop lines with Cantonese-only characters, common Simplified-only characters, or that are
duplicates. Every Nth kept line goes to a held-out file for evaluation (never into the training corpus).
Reads stdin, so a truncated .xz (partial download) is fine.
"""
import argparse, re, sys, zlib
from multiprocessing import Pool

CJK = re.compile(r"[㐀-䶿一-鿿]")
# Cantonese-only / HK-written-Cantonese characters.
CANTONESE = set("嘅咗嚟喺冇啲哋嘢唔佢咁乜嗰睇嘥揾晒囉喎啫嘞噉哂嚿畀攞嚇咩呢唻啱咪冚諗")
# Characters that are clearly Simplified-only (a line containing any is dropped).
SIMPLIFIED = set("们这说为时对会过还样让从将关开爱电发现长给体点与东个么买卖号应该达远边选车间题灯龙话语读书华图网络产业区经济县党师")

def keep(line):
    line = line.strip()
    if len(line) < 6:
        return None
    n = len(line.replace(" ", ""))
    if n == 0 or len(CJK.findall(line)) < 0.75 * n:
        return None
    s = set(line)
    if s & CANTONESE or s & SIMPLIFIED:
        return None
    return line

def work(args):
    chunk, every, seed = args
    out, held = [], []
    seen = set()
    k = 0
    for raw in chunk:
        line = keep(raw)
        if line is None:
            continue
        h = zlib.crc32(line.encode("utf-8"))
        if h in seen:
            continue
        seen.add(h)
        k += 1
        # deterministic held-out selection by content hash, so reruns/chunking do not change the split
        if (h + seed) % every == 0:
            held.append(line)
        else:
            out.append(line)
    return out, held

def chunks(stream, size):
    buf = []
    for line in stream:
        buf.append(line)
        if len(buf) >= size:
            yield buf
            buf = []
    if buf:
        yield buf

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--heldout", required=True)
    ap.add_argument("--every", type=int, default=400, help="1 in N kept lines is held out")
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--chunk-lines", type=int, default=200000)
    a = ap.parse_args()
    stdin = open(sys.stdin.fileno(), encoding="utf-8", errors="ignore", closefd=False)
    n_in = n_out = n_held = 0
    with open(a.out, "w", encoding="utf-8") as fo, open(a.heldout, "w", encoding="utf-8") as fh, Pool(a.jobs) as pool:
        for out, held in pool.imap(work, ((c, a.every, 0) for c in chunks(stdin, a.chunk_lines))):
            fo.write("\n".join(out) + ("\n" if out else ""))
            fh.write("\n".join(held) + ("\n" if held else ""))
            n_out += len(out); n_held += len(held)
            print(f"kept {n_out} held-out {n_held}", file=sys.stderr)

if __name__ == "__main__":
    main()
