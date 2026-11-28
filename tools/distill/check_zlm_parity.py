"""Compare `.zlm` sentence log-probabilities of the NumPy int8 reference (`model.NumpyZlmModel`)
with the Rust `ZlmScorer` (output of `examples/zlm_score`, `text<TAB>score` per line).

Usage:
    ZHUIN_ZLM_FAST_INT8=0 cargo run --release -p zhuin-core --example zlm_score -- <rerank dir> texts.txt > rust.tsv
    python tools/distill/check_zlm_parity.py --zlm <rerank dir>/rerank.zlm --vocab <rerank dir>/vocab.tsv --rust rust.tsv

Exits with status 1 when any sentence differs by more than --tol (default 1e-3 nats). Compare
against the exact path (ZHUIN_ZLM_FAST_INT8=0): the default fast i8 x i8 path quantizes
activations too and differs from the reference by up to ~0.6 nats per sentence by design.
"""
from __future__ import annotations

import argparse
import sys

from build_vocab import load_student_vocab
from eval_student import encode_text
from model import NumpyZlmModel


def main() -> None:
    p = argparse.ArgumentParser(description="NumPy vs Rust ZLM1 score parity check.")
    p.add_argument("--zlm", required=True)
    p.add_argument("--vocab", required=True)
    p.add_argument("--rust", required=True, help="zlm_score output (text<TAB>score)")
    p.add_argument("--tol", type=float, default=1e-3)
    a = p.parse_args()
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")  # Ext-B / emoji on a CP950 console

    tok_to_id, _, _ = load_student_vocab(a.vocab)
    model = NumpyZlmModel(a.zlm)
    cfg = model.cfg
    rows = []
    with open(a.rust, encoding="utf-8-sig") as f:
        for line in f:
            text, _, score = line.rstrip("\r\n").rpartition("\t")
            if text:
                rows.append((text, float(score)))
    worst = (0.0, "")
    diffs = []
    for text, rust in rows:
        ref = model.score_ids(encode_text(text, tok_to_id, cfg.bos_id, cfg.unk_id))
        d = abs(ref - rust)
        diffs.append(d)
        if d > worst[0]:
            worst = (d, f"{text}: numpy {ref:.6f} rust {rust:.6f}")
    n = len(diffs)
    bad = sum(d > a.tol for d in diffs)
    print(f"sentences: {n}  mean |diff| {sum(diffs) / max(n, 1):.2e}  max |diff| {worst[0]:.2e}  over tol {a.tol}: {bad}")
    if worst[1]:
        print(f"worst: {worst[1]}")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
