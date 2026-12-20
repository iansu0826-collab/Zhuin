"""Extra Stage-2 (MRT) inputs for chat typing, next to the clauses of `export_shards_text.py`:

short      2-3 character utterances (好喔, 在嗎), which the shards (4+ characters) do not hold. Taken
           from the raw forum data, only where they stand alone between sentence breaks, and repeated
           about sqrt(count) times: between homophones the more common one must stay the default.
           Dump them with `--min-len 2 --easy-keep 1` (dropping easy ones would undo the weighting).
unrelated  clauses after text of another document, half of it without closing punctuation and half of
           it cut to one clause, like the previous message of a chat: context that should not matter.

Writes {train,val}_short.txt and {train,val}_unrelated.txt ([text before<TAB>]clause) for `mrt_dump`.
A quarter of the short ones also get unrelated text before them.

Usage:
    python tools/distill/make_mrt_extra.py --hf-dir data/distill/hf --mrt-dir data/distill/mrt-v3
"""
from __future__ import annotations

import argparse
import collections
import glob
import hashlib
import json
import math
import os
import random
import re
import sys
from typing import Iterator

from prepare_data import CANTONESE_CHARS, CLAUSE_SPLIT_RE, PTT_BODY_RE, SIMPLIFIED_HINT, URL_RE, leak_key, load_excluded_texts

SOURCES = ("yuhuanstudio/PTT-pretrain-zhtw", "Riyuechang/PTT-Corpus-100K_Gossiping-1400-39400", "iddle/dcard_conversations")
FIELDS = {"text", "question", "answer", "instruction", "output"}
# Alone between sentence breaks: not a list item (、), a quotation, or a part of a longer sentence (，).
SHORT_RE = re.compile(r"(?:^|(?<=[。！？!?~～…\s]))([\u4e00-\u9fff]{2,3})(?=[。！？!?~～…\s]|$)")
BAD_CHARS = CANTONESE_CHARS | SIMPLIFIED_HINT
HEADERS = ("作者", "看板", "標題", "時間", ":", "※", "--")


def iter_texts(hf_dir: str) -> Iterator[str]:
    """String fields of the pretty-printed JSON files (one field per line), without loading them whole."""
    for repo in SOURCES:
        files = sorted(glob.glob(os.path.join(hf_dir, repo, "*.json")))
        if not files:
            raise FileNotFoundError(os.path.join(hf_dir, repo))
        for path in files:
            n = 0
            with open(path, encoding="utf-8") as f:
                for line in f:
                    line = line.strip().rstrip(",")
                    if not line.startswith('"'):
                        continue
                    try:
                        (key, val), = json.loads("{" + line + "}").items()
                    except ValueError:
                        continue
                    if key in FIELDS and isinstance(val, str):
                        n += 1
                        yield val
            print(f"[extra] {n:,} texts from {path}", file=sys.stderr)


def count_short(texts: Iterator[str]) -> collections.Counter[str]:
    counts: collections.Counter[str] = collections.Counter()
    for text in texts:
        for para in text.splitlines():
            para = PTT_BODY_RE.sub("", para.strip())
            if not para or para.startswith(HEADERS):
                continue
            counts.update(SHORT_RE.findall(URL_RE.sub(" ", para).replace("臺", "台")))
    return counts


def is_val(text: str) -> bool:
    return hashlib.blake2b(text.encode("utf-8"), digest_size=1).digest()[0] < 13  # ~5%


def read_golds(path: str) -> set[str]:
    with open(path, encoding="utf-8") as f:
        return {p[1] for p in (line.split("\t") for line in f) if p[3] == "0"}


def read_befores(path: str) -> list[str]:
    with open(path, encoding="utf-8") as f:
        return [line.split("\t")[0] for line in f]


def unrelated_before(befores: list[str], rng: random.Random) -> str:
    """Text of another document, as a previous message or a paragraph."""
    while True:
        text = rng.choice(befores)
        clauses = [c for c in CLAUSE_SPLIT_RE.split(text) if c]
        if not clauses:
            continue
        if rng.random() < 0.5:
            end = re.search(r"[^\u4e00-\u9fffA-Za-z0-9]*$", text).group(0)
            text = clauses[-1] + end
        if rng.random() < 0.5:
            text = re.sub(r"[^\u4e00-\u9fffA-Za-z0-9]+$", "", text)
        if text:
            return text


def main() -> None:
    p = argparse.ArgumentParser(description="Short utterances and unrelated-context clauses for MRT mining.")
    p.add_argument("--hf-dir", required=True, help="folder with the downloaded forum datasets")
    p.add_argument("--mrt-dir", required=True, help="folder with {train,val}_clauses.{txt,tsv} and {train,val}_ctx.txt")
    p.add_argument("--exclude", nargs="*", default=["data/forum/*.tsv", "data/regress/*.tsv", "data/context/*.tsv"])
    p.add_argument("--min-count", type=int, default=10, help="times an utterance must occur")
    p.add_argument("--max-repeat", type=int, default=30)
    p.add_argument("--max-unrelated", type=int, default=200_000, help="train clauses with unrelated text before")
    p.add_argument("--seed", type=int, default=42)
    a = p.parse_args()
    rng = random.Random(a.seed)

    excluded = load_excluded_texts(a.exclude)
    if not len(excluded):
        p.error("no eval sentences found to exclude (run from the repository root)")
    befores = {s: read_befores(os.path.join(a.mrt_dir, f"{s}_ctx.txt")) for s in ("train", "val")}

    def with_before(clause: str, split: str) -> str | None:
        before = unrelated_before(befores[split], rng)
        return None if excluded.contains_leak(before + clause) else f"{before}\t{clause}"

    def write(name: str, lines: list[str]) -> None:
        path = os.path.join(a.mrt_dir, name)
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.writelines(line + "\n" for line in lines)
        print(f"[extra] {len(lines):,} lines -> {path}", file=sys.stderr)

    counts = count_short(iter_texts(a.hf_dir))
    kept = {t: n for t, n in counts.items() if n >= a.min_count and leak_key(t) not in excluded and not BAD_CHARS & set(t)}
    print(f"[extra] short utterances: {len(counts):,} different, {len(kept):,} kept", file=sys.stderr)
    for split in ("train", "val"):
        lines: list[str] = []
        for t, n in kept.items():
            if is_val(t) == (split == "val"):
                for _ in range(min(a.max_repeat, round(math.sqrt(n)))):
                    lines.append((with_before(t, split) if rng.random() < 0.25 else None) or t)
        rng.shuffle(lines)
        write(f"{split}_short.txt", lines)

    for split in ("train", "val"):
        used = read_golds(os.path.join(a.mrt_dir, f"{split}_clauses.tsv"))
        with open(os.path.join(a.mrt_dir, f"{split}_clauses.txt"), encoding="utf-8") as f:
            clauses = [c for c in (line.strip() for line in f) if c not in used]
        rng.shuffle(clauses)
        lines = [x for x in (with_before(c, split) for c in clauses[: a.max_unrelated]) if x]
        write(f"{split}_unrelated.txt", lines)


if __name__ == "__main__":
    main()
