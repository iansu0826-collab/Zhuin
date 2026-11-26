"""Evaluate a distilled student LM (`.pt` PyTorch or `.zlm` int8) on Zhuin n-best dumps.

Computes exact selections / 100 chars and top-1 sentence accuracy (matching `zhuin eval`)
across multiple n-best cutoffs (e.g. 5, 10, 20) and rerank weights `w`, comparing directly
against the n-gram baseline (w=0) and GPT2-base reference numbers.

Usage:
    # 1. Dump n-best once with Zhuin's Rust engine:
    #    cargo run --release -p zhuin-core --example nbest_dump -- <model-dir> data/forum/ptt.tsv 20 > nbest/ptt.tsv
    #
    # 2. Evaluate PyTorch checkpoint (fast on GPU):
    python tools/distill/eval_student.py --vocab data/distill/vocab.tsv --ckpt runs/student-base/best.pt nbest/ptt.tsv nbest/gossip.tsv nbest/dcard.tsv
    #
    # 3. Evaluate quantized int8 `.zlm` (pure NumPy, checks quantization drop):
    python tools/distill/eval_student.py --vocab data/distill/vocab.tsv --zlm runs/student-base/best.zlm nbest/ptt.tsv nbest/gossip.tsv nbest/dcard.tsv
"""
from __future__ import annotations

import argparse
import collections
import os
import sys
import time

from build_vocab import load_student_vocab
from model import NumpyZlmModel, StudentConfig, build_torch_model


def load_nbest(path: str) -> collections.OrderedDict[str, tuple[str, list[tuple[str, float]]]]:
    groups: collections.OrderedDict[str, tuple[str, list[tuple[str, float]]]] = collections.OrderedDict()
    with open(path, encoding="utf-8-sig") as f:
        for line in f:
            line = line.rstrip("\r\n")
            if not line:
                continue
            idx, gold, cand, score = line.split("\t")
            groups.setdefault(idx, (gold, []))[1].append((cand, float(score)))
    return groups


def encode_text(text: str, tok_to_id: dict[str, int], bos_id: int, unk_id: int) -> list[int]:
    ids = [bos_id]
    for ch in text.replace("臺", "台"):
        ids.append(tok_to_id.get(ch, unk_id))
    return ids


def score_candidates_torch(
    ckpt_path: str,
    texts: list[str],
    tok_to_id: dict[str, int],
    batch_size: int,
    force_cpu: bool,
) -> dict[str, float]:
    import torch

    dev = torch.device("cuda" if torch.cuda.is_available() and not force_cpu else "cpu")
    ckpt = torch.load(ckpt_path, map_location="cpu", weights_only=False)
    cfg = StudentConfig(**ckpt["config"])
    model = build_torch_model(cfg)
    model.load_state_dict(ckpt["model"])
    model = model.to(dev).eval()

    uniq = sorted(set(texts), key=len)
    scores: dict[str, float] = {}
    t0 = time.time()
    for start in range(0, len(uniq), batch_size):
        batch = uniq[start : start + batch_size]
        rows = [encode_text(s, tok_to_id, cfg.bos_id, cfg.unk_id) for s in batch]
        max_l = max(len(r) for r in rows)
        ids = torch.full((len(rows), max_l), cfg.pad_id, dtype=torch.long, device=dev)
        mask = torch.zeros((len(rows), max_l), dtype=torch.bool, device=dev)
        for i, r in enumerate(rows):
            l = len(r)
            ids[i, :l] = torch.tensor(r, dtype=torch.long, device=dev)
            mask[i, :l] = True
        with torch.no_grad():
            lp = model.score_batch(ids, mask).cpu().tolist()
        for s, v in zip(batch, lp):
            scores[s] = float(v)
    dt = time.time() - t0
    print(f"[torch] scored {len(uniq):,} unique candidates in {dt:.2f}s on {dev}", file=sys.stderr)
    return scores


def score_candidates_zlm(zlm_path: str, texts: list[str], tok_to_id: dict[str, int]) -> dict[str, float]:
    model = NumpyZlmModel(zlm_path)
    cfg = model.cfg
    uniq = sorted(set(texts), key=len)
    scores: dict[str, float] = {}
    t0 = time.time()
    for i, s in enumerate(uniq, 1):
        ids = encode_text(s, tok_to_id, cfg.bos_id, cfg.unk_id)
        scores[s] = model.score_ids(ids)
        if i % 5000 == 0:
            print(f"[zlm-int8] {i:,}/{len(uniq):,} ({time.time() - t0:.1f}s)", file=sys.stderr)
    dt = time.time() - t0
    print(f"[zlm-int8] scored {len(uniq):,} unique candidates in {dt:.2f}s (NumPy reference)", file=sys.stderr)
    return scores


def eval_groups(groups, lm: dict[str, float], w: float, nbest: int) -> tuple[float, float]:
    sel = chars = top1 = 0
    for gold, cs in groups.values():
        sub = cs[:nbest]
        best = max(sub, key=lambda c: c[1] + w * lm[c[0]])[0]
        chars += len(gold)
        top1 += int(best == gold)
        if len(best) != len(gold):
            sel += 1
            continue
        in_run = False
        for g, o in zip(gold, best):
            if g != o:
                if not in_run:
                    sel += 1
                in_run = True
            else:
                in_run = False
    return 100.0 * sel / chars, 100.0 * top1 / len(groups)


def main() -> None:
    p = argparse.ArgumentParser(description="Evaluate distilled student LM on nbest_dump files.")
    p.add_argument("files", nargs="+", help="n-best TSV files from examples/nbest_dump")
    p.add_argument("--vocab", required=True, help="vocab.tsv from build_vocab.py")
    src = p.add_mutually_exclusive_group(required=True)
    src.add_argument("--ckpt", help="PyTorch checkpoint (.pt)")
    src.add_argument("--zlm", help="Quantized int8 model (.zlm)")
    p.add_argument("--nbests", default="5,10,20", help="Comma-separated n-best cutoffs (e.g. 5,10,20)")
    p.add_argument("--weights", default="0.0,0.2,0.3,0.4,0.5,0.6,0.8,1.0",
                   help="Comma-separated neural rerank weights")
    p.add_argument("--batch", type=int, default=128)
    p.add_argument("--cpu", action="store_true")
    a = p.parse_args()

    nbests = [int(x) for x in a.nbests.split(",") if x.strip()]
    weights = [float(x) for x in a.weights.split(",") if x.strip()]

    tok_to_id, _, _ = load_student_vocab(a.vocab)
    max_n = max(nbests)

    datasets = []
    all_texts: list[str] = []
    for path in a.files:
        groups = load_nbest(path)
        datasets.append((os.path.basename(path), groups))
        for _, cs in groups.values():
            for cand, _ in cs[:max_n]:
                all_texts.append(cand)

    if a.ckpt:
        lm = score_candidates_torch(a.ckpt, all_texts, tok_to_id, a.batch, a.cpu)
    else:
        lm = score_candidates_zlm(a.zlm, all_texts, tok_to_id)

    for nbest in nbests:
        print(f"\n=== Rerank Top-{nbest} (selections / 100 chars, top-1 sentence acc) ===")
        header = "w      " + "  ".join(f"{name:>22}" for name, _ in datasets)
        print(header)
        print("-" * len(header))
        for w in weights:
            row = [eval_groups(g, lm, w, nbest) for _, g in datasets]
            print(f"{w:<6.2f} " + "  ".join(f"{s:>12.2f} {t:>8.2f}%" for s, t in row))


if __name__ == "__main__":
    main()
