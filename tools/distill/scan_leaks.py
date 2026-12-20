"""Scan existing distillation / MRT training data for evaluation-set leakage.

Uses the same matcher as `prepare_data.py` (`ExcludedSet.contains_leak`: NFKC + 臺->台
normalization, and any gold sentence / clause of >= 4 characters occurring anywhere inside a
sample). Data produced before that matcher existed was filtered only by exact clause equality,
so this reports how much of it actually contains test sentences.

Usage:
    python tools/distill/scan_leaks.py --vocab data/distill/vocab.tsv \
        --shards data/distill/shards \
        --text data/distill/mrt/train_clauses.txt data/distill/mrt/val_clauses.txt \
        --report docs/LEAK_SCAN.md

Writes a Markdown report (counts per data source and per test file, plus examples) and exits
with status 0. Read-only: the data itself is never modified.
"""
from __future__ import annotations

import argparse
import collections
import glob
import os
import sys
import time

import numpy as np

from build_vocab import load_student_vocab
from prepare_data import ExcludedSet, leak_key, CLAUSE_SPLIT_RE, is_cjk


def label(path: str) -> str:
    """Path for the report: relative to the working directory when possible (not across drives)."""
    try:
        path = os.path.relpath(path)
    except ValueError:
        pass
    return path.replace("\\", "/")


def load_golds(patterns: list[str]) -> tuple[ExcludedSet, dict[str, set[str]]]:
    """The excluded set, plus for every normalized gold string the test files it comes from."""
    excluded = ExcludedSet()
    origin: dict[str, set[str]] = collections.defaultdict(set)
    for pat in patterns:
        for path in sorted(glob.glob(pat)):
            name = label(path)
            with open(path, encoding="utf-8") as f:
                for line in f:
                    if not line or line.startswith("#"):
                        continue
                    parts = line.rstrip("\r\n").split("\t")
                    if len(parts) < 2:
                        continue
                    for txt in (p.strip() for p in parts[1:]):
                        if len(txt) < 3 or not any(is_cjk(ch) for ch in txt):
                            continue
                        excluded.add(txt)
                        origin[leak_key(txt)].add(name)
                        for sub in CLAUSE_SPLIT_RE.split(leak_key(txt)):
                            if len(sub) >= 4:
                                excluded.add(sub)
                                origin[sub].add(name)
    return excluded, origin


def find_gold(excluded: ExcludedSet, piece: str) -> str | None:
    """The (longest) gold string found inside `piece`, or None."""
    k = leak_key(piece)
    if k in excluded.exact:
        return k
    best = None
    for i in range(len(k) - 3):
        golds = excluded.by_prefix.get(k[i:i + 4])
        if not golds:
            continue
        for g in golds:
            if k.startswith(g, i) and (best is None or len(g) > len(best)):
                best = g
    return best


class Stats:
    def __init__(self, name: str) -> None:
        self.name = name
        self.samples = 0
        self.leaked = 0
        self.by_file: collections.Counter[str] = collections.Counter()
        self.golds: collections.Counter[str] = collections.Counter()
        self.examples: list[tuple[str, str]] = []

    def add(self, piece: str, excluded: ExcludedSet, origin: dict[str, set[str]]) -> None:
        self.samples += 1
        if not excluded.contains_leak(piece):
            return
        self.leaked += 1
        g = find_gold(excluded, piece) or "?"
        self.golds[g] += 1
        for f in origin.get(g, {"?"}):
            self.by_file[f] += 1
        if len(self.examples) < 20:
            self.examples.append((g, piece[:80]))


def scan_shards(shard_dir: str, id_to_tok: list[str], excluded: ExcludedSet, origin, out: list[Stats]) -> None:
    for split in ("train", "val"):
        bin_path = os.path.join(shard_dir, f"{split}.bin")
        idx_path = os.path.join(shard_dir, f"{split}.idx")
        if not (os.path.isfile(bin_path) and os.path.isfile(idx_path)):
            print(f"[scan] skip {split}: {bin_path} / {idx_path} not found", file=sys.stderr)
            continue
        tokens = np.memmap(bin_path, dtype="<u2", mode="r")
        offsets = np.memmap(idx_path, dtype="<u8", mode="r")
        st = Stats(f"shards/{split}")
        n = len(offsets) - 1
        t0 = time.time()
        table = np.array(id_to_tok, dtype=object)
        for i in range(n):
            s, e = int(offsets[i]), int(offsets[i + 1])
            ids = tokens[s + 1:e]  # skip [BOS]
            piece = "".join(table[ids]) if len(ids) else ""
            st.add(piece, excluded, origin)
            if i and i % 500_000 == 0:
                print(f"[scan] {st.name}: {i:,}/{n:,} samples, {st.leaked:,} leaked ({time.time() - t0:.0f}s)", file=sys.stderr)
        out.append(st)


def scan_text(paths: list[str], excluded: ExcludedSet, origin, out: list[Stats]) -> None:
    for pat in paths:
        for path in sorted(glob.glob(pat)):
            st = Stats(label(path))
            with open(path, encoding="utf-8-sig", errors="replace") as f:
                for line in f:
                    line = line.rstrip("\r\n")
                    if line:
                        st.add(line, excluded, origin)
            out.append(st)


def write_report(path: str, stats: list[Stats], n_golds: int) -> None:
    lines = ["# 訓練資料洩漏掃描結果", "", f"排除集合：{n_golds:,} 個正規化金句／子句（`data/forum/*.tsv`、`data/regress/*.tsv`、`data/context/*.tsv`）。", ""]
    lines += ["| 資料 | 樣本數 | 含測試句 | 比例 |", "|---|---:|---:|---:|"]
    for st in stats:
        pct = 100.0 * st.leaked / st.samples if st.samples else 0.0
        lines.append(f"| `{st.name}` | {st.samples:,} | {st.leaked:,} | {pct:.4f}% |")
    lines.append("")
    for st in stats:
        if not st.leaked:
            continue
        lines += [f"## `{st.name}`", "", "依測試檔（一個樣本可能同時算入多個檔）：", ""]
        for f, c in st.by_file.most_common():
            lines.append(f"- `{f}`：{c:,}")
        lines += ["", f"不同的測試句／子句：{len(st.golds):,}；最常出現的：", ""]
        for g, c in st.golds.most_common(15):
            lines.append(f"- 「{g}」× {c:,}")
        lines += ["", "範例（測試句 → 訓練樣本）：", ""]
        for g, piece in st.examples:
            lines.append(f"- 「{g}」 → {piece}")
        lines.append("")
    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")


def main() -> None:
    p = argparse.ArgumentParser(description="Scan distillation / MRT data for evaluation-set leakage.")
    p.add_argument("--vocab", required=True, help="student vocab.tsv (needed for --shards)")
    p.add_argument("--shards", default=None, help="directory with train/val .bin/.idx shards")
    p.add_argument("--text", nargs="*", default=[], help="plain-text files (one sample per line), globs allowed")
    p.add_argument("--exclude", nargs="*", default=["data/forum/*.tsv", "data/regress/*.tsv", "data/context/*.tsv"])
    p.add_argument("--report", default="docs/LEAK_SCAN.md")
    a = p.parse_args()
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

    excluded, origin = load_golds(a.exclude)
    print(f"[scan] {len(excluded):,} excluded gold strings", file=sys.stderr)
    stats: list[Stats] = []
    if a.shards:
        _, id_to_tok, _ = load_student_vocab(a.vocab)
        scan_shards(a.shards, id_to_tok, excluded, origin, stats)
    scan_text(a.text, excluded, origin, stats)
    write_report(a.report, stats, len(excluded))
    for st in stats:
        pct = 100.0 * st.leaked / st.samples if st.samples else 0.0
        print(f"{st.name:40s} samples={st.samples:>12,} leaked={st.leaked:>10,} ({pct:.4f}%)")
    print(f"report: {a.report}")


if __name__ == "__main__":
    main()
