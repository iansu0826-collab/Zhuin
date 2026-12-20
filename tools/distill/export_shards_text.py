"""Export clean pure-Han clauses from leak-free Stage-1 shards for Stage-2 MRT mining.

Reads `<shard-dir>/{train,val}.{bin,idx}` + `vocab.tsv` (already strictly filtered against
`data/forum/*.tsv` and `data/regress/*.tsv` by `prepare_data.py`), decodes tokens back into
text, splits on punctuation, and writes shuffled pure-Han clauses (4–24 chars) to UTF-8 text
files ready for `cargo run --release -p zhuin-core --example mrt_dump`.

Usage:
    python tools/distill/export_shards_text.py \
        --vocab data/distill/vocab.tsv \
        --shards data/distill/shards \
        --out-train data/distill/mrt/train_clauses.txt \
        --out-val data/distill/mrt/val_clauses.txt \
        --max-train 600000 --max-val 15000
"""
from __future__ import annotations

import argparse
import os
import random
import re
import sys

import numpy as np

from build_vocab import load_student_vocab

HAN_RUN_RE = re.compile(r"[\u4e00-\u9fff]{4,24}")


def export_split(
    shard_dir: str,
    split: str,
    id_to_tok: list[str],
    out_path: str,
    max_clauses: int,
    seed: int,
    whole_only: bool = False,
) -> int:
    tokens = np.memmap(os.path.join(shard_dir, f"{split}.bin"), dtype="<u2", mode="r")
    offsets = np.memmap(os.path.join(shard_dir, f"{split}.idx"), dtype="<u8", mode="r")
    n = len(offsets) - 1
    if n <= 0:
        raise ValueError(f"Empty shard {split} in {shard_dir}")

    # Uniformly strided + shuffled traversal across all concatenated corpus sources (PTT/Dcard/Wiki)
    rng = random.Random(seed)
    indices = list(range(n))
    rng.shuffle(indices)

    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    written = 0
    seen: set[str] = set()
    with open(out_path, "w", encoding="utf-8", newline="\n") as f:
        for idx in indices:
            s = int(offsets[idx])
            e = int(offsets[idx + 1])
            # Skip position 0 ([BOS])
            ids = tokens[s + 1 : e]
            text = "".join(id_to_tok[int(t)] for t in ids if int(t) > 4 and not id_to_tok[int(t)].startswith("["))
            if whole_only and not HAN_RUN_RE.fullmatch(text):
                continue
            for m in HAN_RUN_RE.finditer(text):
                clause = m.group(0)
                if clause in seen:
                    continue
                seen.add(clause)
                f.write(clause + "\n")
                written += 1
                if max_clauses > 0 and written >= max_clauses:
                    print(f"[export_shards_text] {split}: wrote {written:,} clauses -> {out_path}", file=sys.stderr)
                    return written
    print(f"[export_shards_text] {split}: wrote {written:,} clauses -> {out_path}", file=sys.stderr)
    return written


def main() -> None:
    p = argparse.ArgumentParser(description="Export leak-free clauses from Stage-1 binary shards for MRT.")
    p.add_argument("--vocab", required=True, help="vocab.tsv")
    p.add_argument("--shards", required=True, help="Directory with train/val .{bin,idx}")
    p.add_argument("--out-train", required=True)
    p.add_argument("--out-val", required=True)
    p.add_argument("--max-train", type=int, default=600_000, help="Clauses to export for train MRT mining")
    p.add_argument("--max-val", type=int, default=15_000, help="Clauses to export for held-out val MRT")
    p.add_argument("--whole-only", action="store_true",
                   help="Only samples that are one pure-Han clause (shards built with --windows hold text without spaces)")
    p.add_argument("--seed", type=int, default=42)
    a = p.parse_args()

    _, id_to_tok, _ = load_student_vocab(a.vocab)
    export_split(a.shards, "train", id_to_tok, a.out_train, a.max_train, a.seed, a.whole_only)
    export_split(a.shards, "val", id_to_tok, a.out_val, a.max_val, a.seed + 1, a.whole_only)


if __name__ == "__main__":
    main()
