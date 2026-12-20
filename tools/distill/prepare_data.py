"""Prepare leak-free Traditional Chinese training & validation shards for student LM distillation.

Reads local UTF-8 text corpora (`--text`) and/or Hugging Face Traditional Chinese datasets
(`--hf-preset`), filters out simplified/Cantonese noise, strictly removes any sentence that
overlaps with Zhuin's evaluation sets (`data/forum/*.tsv`, `data/regress/*.tsv`), and writes
memory-mappable uint16 binary shards:
    <out-dir>/train.bin  + <out-dir>/train.idx
    <out-dir>/val.bin    + <out-dir>/val.idx

Each stored sample is `[BOS, c_1, c_2, ..., c_L]` (uint16 student token IDs).
By default mixes single clauses (~70%, matching IME preedit scoring) and multi-clause
segments (~30%, preserving punctuation for longer context).

Usage:
    # From Hugging Face forum + Wikipedia datasets (auto-downloads, streams to save RAM/disk):
    python tools/distill/prepare_data.py --vocab data/distill/vocab.tsv --out data/distill/shards --hf-preset ptt_dcard --max-chars 60000000

    # From local corpus text files (e.g. corpus_full.txt / corpus_cc.txt):
    python tools/distill/prepare_data.py --vocab data/distill/vocab.tsv --out data/distill/shards --text data/build/corpus_cc.txt --max-chars 80000000
"""
from __future__ import annotations

import argparse
import glob
import hashlib
import os
import random
import re
import sys
import unicodedata
from typing import Iterator

import numpy as np

from build_vocab import load_student_vocab

# Characters strongly indicative of Cantonese or Simplified-only text
CANTONESE_CHARS = set("嘅喺唔咗佢哋咁啲乜嘢搵噃嘞㗎囉咩吖喎")
SIMPLIFIED_HINT = set("这为发国个时们说来对经现动还进进让给将从与无开问实头应体当点电关机气义认产变")

CLAUSE_SPLIT_RE = re.compile(r"[，。、；：？！「」『』（）《》〈〉【】\s,\.!?;:()\[\]\"'\-\t\r\n]+")
CLAUSE_TOKEN_RE = re.compile(f"({CLAUSE_SPLIT_RE.pattern})")
HAN_CLAUSE_RE = re.compile(r"[\u4e00-\u9fff]{4,24}")
PTT_BODY_RE = re.compile(r"^內文: ?")
PARA_SPLIT_RE = re.compile(r"[\r\n]+")
URL_RE = re.compile(r"https?://\S+|www\.\S+")


def leak_key(text: str) -> str:
    """Normalization used only for leak matching: NFKC (full-width -> half-width) and 臺 -> 台."""
    return unicodedata.normalize("NFKC", text).replace("臺", "台")


class ExcludedSet:
    """Gold sentences (and their clauses) of the eval sets, matched after `leak_key` normalization.

    `contains_leak(piece)` is true when the piece equals a gold sentence/clause, or when any gold
    clause of >= 4 characters occurs anywhere inside it (e.g. a test sentence embedded in a longer
    unpunctuated forum clause, which an exact clause comparison misses).
    """

    def __init__(self) -> None:
        self.exact: set[str] = set()
        self.by_prefix: dict[str, set[str]] = {}

    def add(self, text: str) -> None:
        k = leak_key(text)
        self.exact.add(k)
        if len(k) >= 4:
            self.by_prefix.setdefault(k[:4], set()).add(k)

    def __len__(self) -> int:
        return len(self.exact)

    def __contains__(self, text: str) -> bool:
        return leak_key(text) in self.exact

    def contains_leak(self, piece: str) -> bool:
        k = leak_key(piece)
        if k in self.exact:
            return True
        for i in range(len(k) - 3):
            golds = self.by_prefix.get(k[i:i + 4])
            if golds and any(k.startswith(g, i) for g in golds):
                return True
        return False


def load_excluded_texts(paths: list[str]) -> ExcludedSet:
    """Load all gold sentences and their clauses from TSV eval/regression sets."""
    excluded = ExcludedSet()
    for pat in paths:
        for path in glob.glob(pat):
            if not os.path.isfile(path):
                continue
            with open(path, encoding="utf-8") as f:
                for line in f:
                    if not line or line.startswith("#"):
                        continue
                    parts = line.rstrip("\r\n").split("\t")
                    # `reading<TAB>text[<TAB>text before the cursor]`, or (mixed_english.tsv)
                    # `cat<TAB>keys<TAB>expected`: every column after the first with Chinese text.
                    for txt in (p.strip() for p in parts[1:]):
                        if len(txt) >= 3 and any(is_cjk(ch) for ch in txt):
                            excluded.add(txt)
                            for sub in CLAUSE_SPLIT_RE.split(leak_key(txt)):
                                if len(sub) >= 4:
                                    excluded.add(sub)
    return excluded


def is_cjk(ch: str) -> bool:
    cp = ord(ch)
    return 0x4E00 <= cp <= 0x9FFF


def clean_line(text: str, keep_tai: bool = False) -> str:
    text = URL_RE.sub(" ", text)
    if not keep_tai:
        text = text.replace("臺", "台")
    return text.strip()


def looks_clean_zhtw(text: str) -> bool:
    if not text:
        return False
    han = 0
    for ch in text:
        if ch in CANTONESE_CHARS or ch in SIMPLIFIED_HINT:
            return False
        if is_cjk(ch):
            han += 1
    return han >= 4 and (han / len(text)) >= 0.75


def context_windows(
    para: str, excluded: ExcludedSet, max_chars: int, rng: random.Random
) -> Iterator[tuple[str, tuple[str, str] | None]]:
    """Cut a paragraph into consecutive multi-clause windows of at most `max_chars` characters,
    as the engine sees preceding text (no whitespace). Clauses holding an eval sentence are left
    out, and end the window. Also yields one random `(text before, clause)` pair per window for
    MRT mining, or None."""
    cur = ""
    pairs: list[tuple[str, str]] = []

    def flush() -> Iterator[tuple[str, tuple[str, str] | None]]:
        if cur and not excluded.contains_leak(cur):
            yield cur, (rng.choice(pairs) if pairs else None)

    for i, seg in enumerate(CLAUSE_TOKEN_RE.split(para)):
        if i % 2:  # separator
            if cur:
                cur += "".join(seg.split())[:3]
            continue
        if not seg:
            continue
        bad = len(seg) > max_chars or excluded.contains_leak(seg)
        if bad or len(cur) + len(seg) > max_chars:
            yield from flush()
            cur, pairs = "", []
        if bad:
            continue
        if len(cur) >= 4 and HAN_CLAUSE_RE.fullmatch(seg):
            pairs.append((cur[-64:], seg))
        cur += seg
    yield from flush()


def extract_samples(
    raw_texts: Iterator[str],
    tok_to_id: dict[str, int],
    excluded: ExcludedSet,
    min_len: int,
    max_len: int,
    clause_ratio: float,
    keep_tai: bool,
    rng: random.Random,
    windows: bool = False,
    pair_sink=None,
) -> Iterator[tuple[list[int], bool]]:
    """Yield (token_ids, is_val) after cleaning, splitting, and leak filtering."""
    bos_id = tok_to_id["[BOS]"]
    unk_id = tok_to_id["[UNK]"]
    seen_hashes: set[bytes] = set()
    stats = {"seen": 0, "leaked": 0, "dup": 0, "kept": 0}

    def encode(s: str) -> list[int] | None:
        ids = [bos_id]
        unk = 0
        for ch in s:
            tid = tok_to_id.get(ch, unk_id)
            if tid == unk_id:
                unk += 1
                # The engine collapses runs of unknown characters in preceding text
                if windows and ids[-1] == unk_id:
                    continue
            ids.append(tid)
        # Drop segments with too many unknown characters
        if unk > max(1, len(s) // 10):
            return None
        return ids

    for raw in raw_texts:
        for para in PARA_SPLIT_RE.split(raw):
            para = clean_line(para, keep_tai=keep_tai)
            if len(para) < min_len:
                continue
            # Skip PTT quote / header lines
            if para.startswith((":", "※", "--", "作者", "看板", "標題", "時間", "推 ", "噓 ", "→ ")):
                if para.startswith(("推 ", "噓 ", "→ ")) and ":" in para:
                    para = para.split(":", 1)[1].strip()
                else:
                    continue

            if windows:
                para = PTT_BODY_RE.sub("", para)
            # Emit either split clauses (matching single-clause IME preedit) or intact multi-clause text
            if rng.random() < clause_ratio:
                pieces = [(c, None) for c in CLAUSE_SPLIT_RE.split(para) if min_len <= len(c) <= max_len - 1]
            elif windows:
                pieces = context_windows(para, excluded, max_len - 1, rng)
            else:
                pieces = [(para[: max_len - 1], None)] if len(para) >= min_len else []

            for piece, pair in pieces:
                stats["seen"] += 1
                if not looks_clean_zhtw(piece):
                    continue
                # Strict leakage check: exact match or any clause substring matching excluded eval set
                if excluded.contains_leak(piece):
                    stats["leaked"] += 1
                    continue

                h = hashlib.blake2b(piece.encode("utf-8"), digest_size=8).digest()
                if h in seen_hashes:
                    stats["dup"] += 1
                    continue
                seen_hashes.add(h)

                ids = encode(piece)
                if ids is None:
                    continue
                stats["kept"] += 1
                # Deterministic ~1.17% validation split based on hash (3/256)
                is_val = h[0] < 3
                if pair is not None and pair_sink is not None and looks_clean_zhtw(pair[0]):
                    pair_sink(pair, is_val)
                yield ids, is_val

    print(
        f"[prepare_data] seen={stats['seen']:,} kept={stats['kept']:,} "
        f"leaked_filtered={stats['leaked']:,} dup_filtered={stats['dup']:,}",
        file=sys.stderr,
    )


def iter_local_files(paths: list[str]) -> Iterator[str]:
    for path in paths:
        print(f"[prepare_data] reading local text: {path}", file=sys.stderr)
        with open(path, encoding="utf-8", errors="ignore") as f:
            for line in f:
                yield line


def iter_hf_preset(preset: str, max_docs_per_src: int, hf_dir: str = "", wiki_max_docs: int = 0, part: tuple[int, int] = (0, 1)
) -> Iterator[str]:
    """Stream Traditional Chinese corpora from Hugging Face datasets."""
    from datasets import load_dataset

    # Each entry: (repo, config, split, text_fields)
    sources: list[tuple[str, str | None, str, list[str]]] = []
    if preset in ("ptt_dcard", "all"):
        sources.extend([
            ("yuhuanstudio/PTT-pretrain-zhtw", None, "train", ["text", "content"]),
            ("Riyuechang/PTT-Corpus-100K_Gossiping-1400-39400", None, "train", ["title", "content", "text", "push", "question", "answer"]),
            ("iddle/dcard_conversations", None, "train", ["text", "content", "post", "comment", "title", "instruction", "input", "output"]),
        ])
    if preset in ("wiki", "all"):
        sources.append(("wikimedia/wikipedia", "20231101.zh", "train", ["text"]))

    opencc_conv = None
    if preset in ("wiki", "all"):
        try:
            from opencc import OpenCC
            opencc_conv = OpenCC("s2twp")
        except Exception:
            print("[prepare_data] warning: opencc not installed; wiki text will rely on simplified filter", file=sys.stderr)

    for repo, cfg, split, fields in sources:
        print(f"[prepare_data] streaming HF dataset: {repo} ({cfg or 'default'})", file=sys.stderr)
        try:
            if hf_dir:  # already downloaded: <hf_dir>/<repo>/[<config>/]*.json|*.parquet
                root = os.path.join(hf_dir, repo, cfg or "")
                files = sorted(glob.glob(os.path.join(root, "*.parquet")))
                kind = "parquet" if files else "json"
                files = files or sorted(glob.glob(os.path.join(root, "*.json")))
                if not files:
                    raise FileNotFoundError(root)
                ds = load_dataset(kind, data_files={split: files}, split=split, streaming=True)
            else:
                ds = load_dataset(repo, cfg, split=split, streaming=True)
        except Exception as exc:
            print(f"[prepare_data] skipping {repo}: {exc}", file=sys.stderr)
            continue
        is_wiki = repo.startswith("wikimedia/")
        for idx, row in enumerate(ds):
            if idx >= (wiki_max_docs if is_wiki and wiki_max_docs else max_docs_per_src):
                break
            if idx % part[1] != part[0]:
                continue
            for key in fields:
                val = row.get(key)
                if isinstance(val, str) and val.strip():
                    yield opencc_conv.convert(val) if (is_wiki and opencc_conv) else val
                elif isinstance(val, list):
                    for item in val:
                        if isinstance(item, str) and item.strip():
                            yield item
                        elif isinstance(item, dict):
                            for sub in item.values():
                                if isinstance(sub, str) and sub.strip():
                                    yield sub


def write_shards(
    samples: Iterator[tuple[list[int], bool]],
    out_dir: str,
    max_chars: int,
) -> None:
    os.makedirs(out_dir, exist_ok=True)
    tr_bin = open(os.path.join(out_dir, "train.bin"), "wb")
    tr_idx = open(os.path.join(out_dir, "train.idx"), "wb")
    va_bin = open(os.path.join(out_dir, "val.bin"), "wb")
    va_idx = open(os.path.join(out_dir, "val.idx"), "wb")

    tr_off = 0
    va_off = 0
    tr_n = 0
    va_n = 0
    tr_idx.write(np.uint64(0).tobytes())
    va_idx.write(np.uint64(0).tobytes())

    try:
        for ids, is_val in samples:
            arr = np.asarray(ids, dtype="<u2")
            if is_val:
                va_bin.write(arr.tobytes())
                va_off += len(ids)
                va_idx.write(np.uint64(va_off).tobytes())
                va_n += 1
            else:
                tr_bin.write(arr.tobytes())
                tr_off += len(ids)
                tr_idx.write(np.uint64(tr_off).tobytes())
                tr_n += 1
                if tr_n % 100_000 == 0:
                    print(f"[prepare_data] train={tr_n:,} samples ({tr_off:,} tokens), val={va_n:,}", file=sys.stderr)
                if max_chars > 0 and tr_off >= max_chars:
                    break
    finally:
        tr_bin.close()
        tr_idx.close()
        va_bin.close()
        va_idx.close()

    print(
        f"Done -> {out_dir}\n"
        f"  train: {tr_n:,} samples, {tr_off:,} tokens ({tr_off * 2 / 1e6:.1f} MB)\n"
        f"  val  : {va_n:,} samples, {va_off:,} tokens ({va_off * 2 / 1e6:.1f} MB)",
        file=sys.stderr,
    )


def merge_shards(dirs: list[str], out_dir: str) -> None:
    os.makedirs(out_dir, exist_ok=True)
    for split in ("train", "val"):
        seen: set[int] = set()
        off = n = total = 0
        with open(os.path.join(out_dir, f"{split}.bin"), "wb") as fb, open(os.path.join(out_dir, f"{split}.idx"), "wb") as fi:
            fi.write(np.uint64(0).tobytes())
            for d in dirs:
                data = open(os.path.join(d, f"{split}.bin"), "rb").read()
                idx = np.fromfile(os.path.join(d, f"{split}.idx"), dtype="<u8").tolist()
                ends: list[int] = []
                kept: list[bytes] = []
                for s, e in zip(idx, idx[1:]):
                    total += 1
                    piece = data[2 * s : 2 * e]
                    h = hash(piece)
                    if h in seen:
                        continue
                    seen.add(h)
                    kept.append(piece)
                    off += e - s
                    ends.append(off)
                fb.write(b"".join(kept))
                fi.write(np.asarray(ends, dtype="<u8").tobytes())
                n += len(ends)
        ctx = [os.path.join(d, f"{split}_ctx.tsv") for d in dirs]
        if all(os.path.isfile(c) for c in ctx):
            with open(os.path.join(out_dir, f"{split}_ctx.tsv"), "wb") as f:
                for c in ctx:
                    f.write(open(c, "rb").read())
        print(f"[merge] {split}: {n:,} of {total:,} samples, {off:,} tokens -> {out_dir}", file=sys.stderr)


def main() -> None:
    p = argparse.ArgumentParser(description="Build leak-free binary token shards for student distillation.")
    p.add_argument("--vocab", required=True, help="Path to vocab.tsv from build_vocab.py")
    p.add_argument("--out", required=True, help="Output shard directory (e.g. data/distill/shards)")
    p.add_argument("--text", nargs="*", default=[], help="Local UTF-8 text corpus files")
    p.add_argument("--hf-preset", choices=["none", "ptt_dcard", "wiki", "all"], default="none",
                   help="Optional Hugging Face Traditional Chinese dataset preset")
    p.add_argument("--hf-dir", default="", help="Read the preset's datasets from this folder instead of downloading")
    p.add_argument("--hf-max-docs", type=int, default=200_000, help="Max documents per HF source")
    p.add_argument("--exclude", nargs="*", default=["data/forum/*.tsv", "data/regress/*.tsv", "data/context/*.tsv"],
                   help="TSV test files to strictly exclude (no train/test leakage)")
    p.add_argument("--min-len", type=int, default=4)
    p.add_argument("--max-len", type=int, default=64, help="Max token length incl. [BOS] (64 fits 4GB VRAM well)")
    p.add_argument("--clause-ratio", type=float, default=0.75,
                   help="Fraction of paragraphs split into standalone clauses (matching IME preedit)")
    p.add_argument("--max-chars", type=int, default=60_000_000, help="Stop after N train tokens (0 = unlimited)")
    p.add_argument("--windows", action="store_true",
                   help="Cut the non-clause paragraphs into consecutive multi-clause windows instead of keeping only "
                        "their start, and write (text before, clause) pairs to <out>/{train,val}_ctx.tsv")
    p.add_argument("--wiki-max-docs", type=int, default=0, help="Separate document limit for Wikipedia (0 = --hf-max-docs)")
    p.add_argument("--part", default="", help="i/n: only every n-th document, to run n processes; join with --merge")
    p.add_argument("--merge", nargs="*", default=[], help="Join these shard directories into --out (dropping repeated samples)")
    p.add_argument("--keep-tai", action="store_true", help="Do not normalize 臺 -> 台")
    p.add_argument("--seed", type=int, default=42)
    a = p.parse_args()

    if a.merge:
        merge_shards(a.merge, a.out)
        return
    part = tuple(int(x) for x in a.part.split("/")) if a.part else (0, 1)
    if not a.text and a.hf_preset == "none":
        p.error("Provide at least one of --text or --hf-preset")

    tok_to_id, _, _ = load_student_vocab(a.vocab)
    excluded = load_excluded_texts(a.exclude)
    print(f"[prepare_data] loaded {len(tok_to_id)} vocab tokens, {len(excluded):,} excluded eval sentences", file=sys.stderr)

    def stream_all() -> Iterator[str]:
        if a.text:
            yield from iter_local_files(a.text)
        if a.hf_preset != "none":
            yield from iter_hf_preset(a.hf_preset, a.hf_max_docs, a.hf_dir, a.wiki_max_docs, part)

    rng = random.Random(a.seed)
    os.makedirs(a.out, exist_ok=True)
    pair_files = None
    if a.windows:
        pair_files = [open(os.path.join(a.out, f"{s}_ctx.tsv"), "w", encoding="utf-8", newline="\n") for s in ("train", "val")]
    samples = extract_samples(
        stream_all(),
        tok_to_id=tok_to_id,
        excluded=excluded,
        min_len=a.min_len,
        max_len=a.max_len,
        clause_ratio=a.clause_ratio,
        keep_tai=a.keep_tai,
        rng=rng,
        windows=a.windows,
        pair_sink=(lambda pr, val: pair_files[val].write(f"{pr[0]}\t{pr[1]}\n")) if pair_files else None,
    )
    write_shards(samples, a.out, max_chars=a.max_chars)
    for f in pair_files or []:
        f.close()


if __name__ == "__main__":
    main()
