"""Stage-2 Discriminative Minimum Risk Training (MRT) for Zhuin `ZLM1` reranker.

Zero external LLMs required (100% Taiwan-competition compliant): uses real Traditional Chinese
gold sentences paired with Zhuin's own n-gram Top-K homophone confusions from `examples/mrt_dump`.

Objective per candidate group {c_1, ..., c_K}:
    S_theta(c_k) = s_ngram(c_k) + w * log P_theta(c_k)
    q_theta(k)   = softmax_k(beta * S_theta(c_k))
    risk(c_k)    = wrong_runs(gold, c_k) + char_risk * wrong_chars(gold, c_k)
    L_MRT        = sum_k q_theta(k) * risk(c_k)
    L_total      = L_MRT + kl_anchor * KL(P_stage1(gold) || P_theta(gold)) + ce_weight * CE(gold)

Directly minimizes expected manual candidate selections (`selections / 100 chars`) while a
lightweight KL trust-region anchor to the frozen Stage-1 checkpoint prevents forgetting and
preserves log-prob calibration at `w = 0.55`.

Fits comfortably in < 600 MB VRAM on an RTX 3050 Ti (4 GB).

Usage:
    python tools/distill/train_mrt.py \\
        --vocab data/distill/vocab.tsv \\
        --init runs/student-base/best.pt \\
        --train data/distill/mrt/mrt_train.tsv \\
        --val data/distill/mrt/mrt_val.tsv \\
        --out runs/student-mrt
"""
from __future__ import annotations

import argparse
import collections
import dataclasses
import math
import os
import random
import sys
import time

import numpy as np
import torch
import torch.nn.functional as F

from build_vocab import load_student_vocab
from model import StudentConfig, build_torch_model


@dataclasses.dataclass
class MrtGroup:
    ids: list[list[int]]     # [K][L] encoded candidate token IDs ([BOS, ...])
    ngram: list[float]       # [K] n-gram scores from model.bin
    runs: list[int]          # [K] exact wrong_runs (selections)
    wchars: list[int]        # [K] wrong character counts
    gold_idx: int            # index of exact gold candidate (runs == 0)
    gold_len: int            # character count of gold sentence
    start: int = 1           # position of the first candidate token (after [BOS] and the text before)
    teacher: list[float] | None = None  # [K] large-LM log P(candidate | text before), when scored
    tscore: list[float] | None = None   # [K] teacher ranking score: ngram + w_T * teacher


# (file name without extension, group id) -> {candidate: large-LM log-prob}, from --teacher-scores
TEACHER: dict[tuple[str, str], dict[str, float]] = {}


def load_teacher_scores(paths: list[str]) -> None:
    for path in paths:
        with open(path, encoding="utf-8") as f:
            for line in f:
                tag, gid, cand, lp = line.rstrip("\r\n").split("\t")
                TEACHER.setdefault((tag, gid), {})[cand] = float(lp)


def tune_teacher_weight(groups: list["MrtGroup"]) -> tuple[float, float, float]:
    """The w_T in ngram + w_T * teacher with the fewest selections per 100 characters on these
    (training) groups; returns (w_T, its sel/100, n-gram alone sel/100)."""
    scored = [g for g in groups if g.teacher is not None]
    chars = max(1, sum(g.gold_len for g in scored))
    def sel(w: float) -> float:
        tot = 0
        for g in scored:
            k = max(range(len(g.ids)), key=lambda j: g.ngram[j] + w * g.teacher[j])
            tot += g.runs[k]
        return 100.0 * tot / chars
    best = min((sel(w / 20), w / 20) for w in range(0, 61))
    return best[1], best[0], sel(0.0)


def encode_clause(text: str, tok_to_id: dict[str, int], bos_id: int, unk_id: int, max_len: int) -> list[int]:
    ids = [bos_id]
    for ch in text.replace("臺", "台"):
        if len(ids) >= max_len:
            break
        ids.append(tok_to_id.get(ch, unk_id))
    return ids


def encode_before(text: str, tok_to_id: dict[str, int], unk_id: int) -> list[int]:
    """Preceding text as the engine encodes it: no whitespace, runs of unknown characters collapsed."""
    ids: list[int] = []
    for ch in text.replace("臺", "台"):
        if ch.isspace():
            continue
        t = tok_to_id.get(ch, unk_id)
        if t == unk_id and ids and ids[-1] == unk_id:
            continue
        ids.append(t)
    return ids


def load_mrt_groups(
    path: str,
    tok_to_id: dict[str, int],
    bos_id: int,
    unk_id: int,
    max_len: int,
    nbest_cap: int,
    max_groups: int = 0,
) -> list[MrtGroup]:
    raw: collections.OrderedDict[str, list[tuple[str, float, int, int]]] = collections.OrderedDict()
    before: dict[str, str] = {}
    with open(path, encoding="utf-8-sig") as f:
        for line in f:
            line = line.rstrip("\r\n")
            if not line:
                continue
            gid, cand, sc_s, runs_s, wc_s, *ctx = line.split("\t")
            if ctx and ctx[0]:
                before[gid] = ctx[0]
            raw.setdefault(gid, []).append((cand, float(sc_s), int(runs_s), int(wc_s)))

    tag = os.path.splitext(os.path.basename(path))[0]
    groups: list[MrtGroup] = []
    for gid, rows in raw.items():
        gold_pos = next((i for i, r in enumerate(rows) if r[2] == 0), None)
        if gold_pos is None:
            continue
        # Keep top `nbest_cap` while ensuring gold is always included
        sub = rows[:nbest_cap]
        if gold_pos >= nbest_cap:
            sub = sub[:-1] + [rows[gold_pos]]
        g_idx = next(i for i, r in enumerate(sub) if r[2] == 0)
        if len(sub) < 2:
            continue
        tmap = TEACHER.get((tag, gid))
        teacher = [tmap[r[0]] for r in sub] if tmap and all(r[0] in tmap for r in sub) else None
        pre = encode_before(before.get(gid, ""), tok_to_id, unk_id)
        ids = [[bos_id] + pre + encode_clause(r[0], tok_to_id, bos_id, unk_id, max_len - len(pre))[1:] for r in sub]
        groups.append(
            MrtGroup(
                ids=ids,
                ngram=[r[1] for r in sub],
                runs=[r[2] for r in sub],
                wchars=[r[3] for r in sub],
                gold_idx=g_idx,
                gold_len=len(sub[g_idx][0]),
                start=1 + len(pre),
                teacher=teacher,
            )
        )
        if max_groups > 0 and len(groups) >= max_groups:
            break
    return groups


def load_mrt_files(paths: list[str], *args) -> tuple[list[MrtGroup], list[tuple[str, int]]]:
    """Groups of several files (each numbers its groups from 0), and the number of groups per file."""
    groups: list[MrtGroup] = []
    sizes: list[tuple[str, int]] = []
    for path in paths:
        part = load_mrt_groups(path, *args)
        groups.extend(part)
        sizes.append((os.path.splitext(os.path.basename(path))[0], len(part)))
    return groups, sizes


def per_file(groups: list[MrtGroup], sizes: list[tuple[str, int]], picked: list[int]) -> str:
    """Selections per 100 characters for each validation file."""
    out, at = [], 0
    for name, n in sizes:
        chars = sum(g.gold_len for g in groups[at : at + n])
        out.append(f"{name} {100.0 * sum(picked[at : at + n]) / max(1, chars):.2f}")
        at += n
    return " | ".join(out)


def pack_groups(batch: list[MrtGroup], pad_id: int, device: torch.device):
    """Flatten all candidates across `batch` into one padded tensor."""
    flat_ids: list[list[int]] = []
    group_sizes: list[int] = []
    gold_flat_indices: list[int] = []
    offset = 0
    for g in batch:
        flat_ids.extend(g.ids)
        group_sizes.append(len(g.ids))
        gold_flat_indices.append(offset + g.gold_idx)
        offset += len(g.ids)

    max_l = max(len(x) for x in flat_ids)
    max_l = ((max_l + 7) // 8) * 8
    ids = torch.full((len(flat_ids), max_l), pad_id, dtype=torch.long)
    mask = torch.zeros((len(flat_ids), max_l), dtype=torch.bool)
    starts = [g.start for g in batch for _ in g.ids]
    for i, seq in enumerate(flat_ids):
        l = len(seq)
        ids[i, :l] = torch.tensor(seq, dtype=torch.long)
        mask[i, starts[i] : l] = True  # only candidate characters are scored, not the text before
    return (
        ids.to(device, non_blocking=True),
        mask.to(device, non_blocking=True),
        group_sizes,
        torch.tensor(gold_flat_indices, dtype=torch.long, device=device),
    )


def compute_mrt_step(
    student,
    ref_model,
    batch: list[MrtGroup],
    pad_id: int,
    device: torch.device,
    amp_dtype: torch.dtype | None,
    w: float,
    beta: float,
    char_risk: float,
    kl_anchor: float,
    ce_weight: float,
    teacher_weight: float = 0.0,
    teacher_beta: float = 1.0,
) -> tuple[torch.Tensor, float, float, float, float]:
    ids, mask, sizes, gold_flat_idx = pack_groups(batch, pad_id, device)

    with torch.amp.autocast("cuda", dtype=amp_dtype, enabled=amp_dtype is not None):
        logits = student(ids)[:, :-1, :]  # [N_cands, L-1, V]

    logits_f = logits.float()
    targets = ids[:, 1:]
    valid = mask[:, 1:]
    logp_all = F.log_softmax(logits_f, dim=-1)
    tok_lp = logp_all.gather(2, targets.unsqueeze(-1)).squeeze(-1)
    seq_lp = (tok_lp * valid.float()).sum(dim=1)  # [N_cands]

    # 1. Minimum Risk Training loss over each group's candidate list ([G, K], short groups padded)
    kmax = max(sizes)
    ng = torch.zeros((len(batch), kmax))
    risk = torch.zeros((len(batch), kmax))
    present = torch.zeros((len(batch), kmax), dtype=torch.bool)
    for i, g in enumerate(batch):
        k = sizes[i]
        ng[i, :k] = torch.tensor(g.ngram)
        risk[i, :k] = torch.tensor([r + char_risk * wc for r, wc in zip(g.runs, g.wchars)])
        present[i, :k] = True
    present = present.to(device)
    s_lm = torch.zeros((len(batch), kmax), device=device).masked_scatter(present, seq_lp)
    comb = ((ng.to(device) + w * s_lm) * beta).masked_fill(~present, float("-inf"))
    mrt_loss = (F.softmax(comb, dim=1) * risk.to(device)).sum() / len(batch)

    # 2. Gold CE regularizer (reuses already-computed token log-probs)
    gold_valid = valid.index_select(0, gold_flat_idx)
    gold_tok_lp = tok_lp.index_select(0, gold_flat_idx)
    n_gold_tok = gold_valid.float().sum().clamp_min(1.0)
    ce_loss = -(gold_tok_lp * gold_valid.float()).sum() / n_gold_tok

    # 3. Trust-region KL anchor to frozen Stage-1 checkpoint (on gold sentences only -> tiny VRAM)
    kl_loss = torch.zeros((), device=device, dtype=torch.float32)
    if ref_model is not None and kl_anchor > 0.0:
        gold_ids = ids.index_select(0, gold_flat_idx)
        with torch.no_grad():
            ref_logits = ref_model(gold_ids)[:, :-1, :].float()
            ref_prob = F.softmax(ref_logits, dim=-1)
        s_gold_logp = logp_all.index_select(0, gold_flat_idx)
        # Token-wise KL averaged over valid gold tokens
        kl_tok = (ref_prob * (torch.log(ref_prob.clamp_min(1e-12)) - s_gold_logp)).sum(dim=-1)
        kl_loss = (kl_tok * gold_valid.float()).sum() / n_gold_tok

    # 4. Ranking distillation from a large LM: KL(p_T || q) over each scored group's candidates,
    #    p_T = softmax(teacher_beta * (ngram + w_T * teacher)), q = this step's MRT distribution.
    t_loss = torch.zeros((), device=device, dtype=torch.float32)
    rows = [i for i, g in enumerate(batch) if g.tscore is not None]
    if teacher_weight > 0.0 and rows:
        ts = torch.full((len(batch), kmax), float("-inf"))
        for i in rows:
            ts[i, : sizes[i]] = torch.tensor(batch[i].tscore)
        idx = torch.tensor(rows, device=device)
        p_t = F.softmax(ts.to(device).index_select(0, idx) * teacher_beta, dim=1)
        log_q = F.log_softmax(comb.index_select(0, idx), dim=1)
        pres = present.index_select(0, idx)
        kl = (p_t * (torch.log(p_t.clamp_min(1e-12)) - log_q)).masked_fill(~pres, 0.0).sum(dim=1)
        t_loss = kl.sum() / len(batch)

    total = mrt_loss + kl_anchor * kl_loss + ce_weight * ce_loss + teacher_weight * t_loss
    return total, mrt_loss.item(), kl_loss.item(), ce_loss.item(), t_loss.item()


@torch.no_grad()
def evaluate_mrt(
    student,
    groups: list[MrtGroup],
    pad_id: int,
    device: torch.device,
    amp_dtype: torch.dtype | None,
    w: float,
    batch_groups: int = 32,
    picked: list[int] | None = None,
) -> tuple[float, float, float]:
    """Return (selections_per_100_chars, top1_sentence_acc_pct, mean_gold_ce). `picked` receives the
    selections of each group."""
    student.eval()
    sel = 0
    chars = 0
    top1 = 0
    ce_sum = 0.0
    tok_sum = 0

    for start in range(0, len(groups), batch_groups):
        batch = groups[start : start + batch_groups]
        ids, mask, sizes, gold_flat_idx = pack_groups(batch, pad_id, device)
        with torch.amp.autocast("cuda", dtype=amp_dtype, enabled=amp_dtype is not None):
            logits = student(ids)[:, :-1, :]
        logits_f = logits.float()
        targets = ids[:, 1:]
        valid = mask[:, 1:]
        tok_lp = F.log_softmax(logits_f, dim=-1).gather(2, targets.unsqueeze(-1)).squeeze(-1)
        seq_lp = (tok_lp * valid.float()).sum(dim=1).cpu().tolist()

        # Gold CE
        gv = valid.index_select(0, gold_flat_idx).float()
        glp = tok_lp.index_select(0, gold_flat_idx)
        ce_sum += float(-(glp * gv).sum().item())
        tok_sum += int(gv.sum().item())

        off = 0
        for g, k in zip(batch, sizes):
            scores = [g.ngram[j] + w * seq_lp[off + j] for j in range(k)]
            best_j = max(range(k), key=lambda j: scores[j])
            sel += g.runs[best_j]
            if picked is not None:
                picked.append(g.runs[best_j])
            chars += g.gold_len
            top1 += int(g.runs[best_j] == 0)
            off += k

    student.train()
    return 100.0 * sel / max(1, chars), 100.0 * top1 / max(1, len(groups)), ce_sum / max(1, tok_sum)


def ngram_baseline(groups: list[MrtGroup]) -> tuple[float, float]:
    sel = sum(g.runs[0] for g in groups)
    chars = sum(g.gold_len for g in groups)
    top1 = sum(int(g.runs[0] == 0) for g in groups)
    return 100.0 * sel / max(1, chars), 100.0 * top1 / max(1, len(groups))


def cosine_lr(step: int, total: int, warmup: int, max_lr: float, min_lr: float) -> float:
    if step < warmup:
        return max_lr * (step + 1) / max(1, warmup)
    if step >= total:
        return min_lr
    ratio = (step - warmup) / max(1, total - warmup)
    return min_lr + 0.5 * (max_lr - min_lr) * (1.0 + math.cos(math.pi * ratio))


def main() -> None:
    p = argparse.ArgumentParser(description="Stage-2 MRT discriminative fine-tuning for Zhuin ZLM1.")
    p.add_argument("--vocab", required=True, help="vocab.tsv")
    p.add_argument("--init", required=True, help="Stage-1 PyTorch checkpoint (e.g. runs/student-base/best.pt)")
    p.add_argument("--train", required=True, nargs="+", help="mrt_train.tsv file(s) from examples/mrt_dump")
    p.add_argument("--val", required=True, nargs="+", help="mrt_val.tsv file(s); each is also reported separately")
    p.add_argument("--train-toneless", nargs="*", default=[], help="Optional toneless mrt_train_toneless.tsv for joint MRT")
    p.add_argument("--val-toneless", nargs="*", default=[], help="Optional toneless mrt_val_toneless.tsv for joint validation")
    p.add_argument("--toneless-weight", type=float, default=0.5, help="Joint val score weight for toneless sel/100")
    p.add_argument("--max-toned-regress", type=float, default=0.05, help="Guardrail: max allowed toned val sel/100 regression")
    p.add_argument("--out", required=True, help="Output directory for Stage-2 best.pt & best.zlm")
    p.add_argument("--weight", type=float, default=0.55, help="Runtime rerank weight w (matches ZLM_DEFAULT_WEIGHT)")
    p.add_argument("--beta", type=float, default=1.0, help="MRT softmax inverse temperature")
    p.add_argument("--char-risk", type=float, default=0.15, help="Tie-break weight on wrong_chars next to wrong_runs")
    p.add_argument("--kl-anchor", type=float, default=0.05, help="KL trust-region weight to frozen Stage-1 model")
    p.add_argument("--ce-weight", type=float, default=0.02, help="Small gold CE regularizer weight")
    p.add_argument("--nbest-cap", type=int, default=8, help="Max candidates per group (8 fits 4GB VRAM easily)")
    p.add_argument("--batch-groups", type=int, default=8, help="Micro-batch candidate groups")
    p.add_argument("--grad-accum", type=int, default=8, help="Gradient accumulation steps (effective batch=64 groups)")
    p.add_argument("--epochs", type=int, default=3)
    p.add_argument("--max-steps", type=int, default=0, help="Optional hard cap on optimizer steps (0 = full epochs)")
    p.add_argument("--lr", type=float, default=1.5e-4)
    p.add_argument("--min-lr", type=float, default=1.0e-5)
    p.add_argument("--warmup", type=int, default=200)
    p.add_argument("--weight-decay", type=float, default=0.01)
    p.add_argument("--amp", choices=["fp16", "bf16", "none"], default="fp16")
    p.add_argument("--eval-every", type=int, default=300)
    p.add_argument("--log-every", type=int, default=50)
    p.add_argument("--seed", type=int, default=42)
    p.add_argument("--teacher-scores", nargs="*", default=[],
                   help="TSV file<TAB>gid<TAB>cand<TAB>logprob from a large LM (scratch breeze_pack.py)")
    p.add_argument("--teacher-weight", type=float, default=0.0, help="Weight of the ranking-distillation KL")
    p.add_argument("--teacher-beta", type=float, default=1.0, help="Inverse temperature of the teacher ranking")
    a = p.parse_args()

    random.seed(a.seed)
    np.random.seed(a.seed)
    torch.manual_seed(a.seed)

    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    amp_dtype = None
    if device.type == "cuda":
        torch.backends.cuda.matmul.allow_tf32 = True
        torch.backends.cudnn.allow_tf32 = True
        amp_dtype = {"fp16": torch.float16, "bf16": torch.bfloat16, "none": None}[a.amp]

    tok_to_id, _, _ = load_student_vocab(a.vocab)
    ckpt = torch.load(a.init, map_location="cpu", weights_only=False)
    cfg = StudentConfig(**ckpt["config"])
    student = build_torch_model(cfg)
    student.load_state_dict(ckpt["model"])
    student = student.to(device)

    ref_model = None
    if a.kl_anchor > 0.0:
        ref_dtype = torch.float16 if device.type == "cuda" else torch.float32
        ref_model = build_torch_model(cfg)
        ref_model.load_state_dict(ckpt["model"])
        ref_model = ref_model.to(device=device, dtype=ref_dtype).eval()
        for param in ref_model.parameters():
            param.requires_grad_(False)

    if a.teacher_scores:
        load_teacher_scores(a.teacher_scores)
        print(f"[teacher] {len(TEACHER):,} scored groups from {a.teacher_scores}", file=sys.stderr)
    print(f"[mrt] loading groups from {a.train} & {a.val}...", file=sys.stderr)
    train_groups, _ = load_mrt_files(a.train, tok_to_id, cfg.bos_id, cfg.unk_id, cfg.max_seq_len, a.nbest_cap)
    tune_sets = [("toned", list(train_groups))]  # a copy: train_groups grows below
    val_groups, val_sizes = load_mrt_files(a.val, tok_to_id, cfg.bos_id, cfg.unk_id, cfg.max_seq_len, a.nbest_cap)
    val_tl_groups: list[MrtGroup] = []
    val_tl_sizes: list[tuple[str, int]] = []
    if a.train_toneless:
        tl_train, _ = load_mrt_files(a.train_toneless, tok_to_id, cfg.bos_id, cfg.unk_id, cfg.max_seq_len, a.nbest_cap)
        print(f"[mrt] + toneless train={len(tl_train):,} groups from {a.train_toneless}", file=sys.stderr)
        tune_sets.append(("toneless", tl_train))
        train_groups.extend(tl_train)
    if a.val_toneless:
        val_tl_groups, val_tl_sizes = load_mrt_files(a.val_toneless, tok_to_id, cfg.bos_id, cfg.unk_id, cfg.max_seq_len, a.nbest_cap)
        print(f"[mrt] + toneless val={len(val_tl_groups):,} groups from {a.val_toneless}", file=sys.stderr)
    print(f"[mrt] total train={len(train_groups):,} groups, val={len(val_groups):,} groups on {device}", file=sys.stderr)
    if TEACHER:
        for name, gs in tune_sets:
            n = sum(g.teacher is not None for g in gs)
            if n == 0:
                continue
            w_t, s_t, s_ng = tune_teacher_weight(gs)
            for g in gs:
                if g.teacher is not None:
                    g.tscore = [x + w_t * y for x, y in zip(g.ngram, g.teacher)]
            print(f"[teacher] {name}: {n:,} scored train groups; n-gram {s_ng:.2f} -> n-gram + {w_t:.2f} x teacher {s_t:.2f} sel/100", flush=True)

    ng_sel, ng_top1 = ngram_baseline(val_groups)
    init_sel, init_top1, init_ce = evaluate_mrt(student, val_groups, cfg.pad_id, device, amp_dtype, a.weight, picked=(picked := []))
    report = per_file(val_groups, val_sizes, picked)
    init_tl_sel = 0.0
    if val_tl_groups:
        ng_tl_sel, ng_tl_top1 = ngram_baseline(val_tl_groups)
        init_tl_sel, init_tl_top1, _ = evaluate_mrt(student, val_tl_groups, cfg.pad_id, device, amp_dtype, a.weight, picked=(picked := []))
        report += " | " + per_file(val_tl_groups, val_tl_sizes, picked)
        print(
            f"[val baseline] toned: n-gram {ng_sel:.2f} -> init {init_sel:.2f} (top1 {init_top1:.2f}%) | "
            f"toneless: n-gram {ng_tl_sel:.2f} (top1 {ng_tl_top1:.2f}%) -> init {init_tl_sel:.2f} (top1 {init_tl_top1:.2f}%)",
            flush=True,
        )
    else:
        print(
            f"[val baseline] n-gram: sel/100={ng_sel:.2f} (top1 {ng_top1:.2f}%) | "
            f"Stage-1 init (w={a.weight}): sel/100={init_sel:.2f} (top1 {init_top1:.2f}%, gold_ce={init_ce:.4f})",
            flush=True,
        )

    print(f"[val files] init: {report}", flush=True)

    steps_per_epoch = max(1, len(train_groups) // (a.batch_groups * a.grad_accum))
    total_steps = a.max_steps if a.max_steps > 0 else steps_per_epoch * a.epochs
    print(f"[mrt] steps_per_epoch={steps_per_epoch}, total_steps={total_steps}", file=sys.stderr)

    decay = [param for _, param in student.named_parameters() if param.ndim >= 2]
    nodecay = [param for _, param in student.named_parameters() if param.ndim < 2]
    opt = torch.optim.AdamW(
        [{"params": decay, "weight_decay": a.weight_decay}, {"params": nodecay, "weight_decay": 0.0}],
        lr=a.lr,
        betas=(0.9, 0.95),
        fused=(device.type == "cuda"),
    )
    scaler = torch.amp.GradScaler("cuda", enabled=(device.type == "cuda" and a.amp == "fp16"))

    os.makedirs(a.out, exist_ok=True)
    best_pt = os.path.join(a.out, "best.pt")
    best_zlm = os.path.join(a.out, "best.zlm")
    latest_pt = os.path.join(a.out, "latest.pt")

    best_val_score = (1.0 - a.toneless_weight) * init_sel + a.toneless_weight * init_tl_sel if val_tl_groups else init_sel
    step = 0
    order = list(range(len(train_groups)))
    cursor = 0
    t0 = time.time()
    mrt_acc = kl_acc = ce_acc = t_acc = 0.0
    log_n = 0

    def arrange() -> None:
        """Shuffle, then put groups of similar length in the same micro-batch (less padding)."""
        random.shuffle(order)
        pool = a.batch_groups * 64
        batches = []
        for p in range(0, len(order), pool):
            part = sorted(order[p : p + pool], key=lambda i: len(train_groups[i].ids[0]))
            batches += [part[i : i + a.batch_groups] for i in range(0, len(part), a.batch_groups)]
        random.shuffle(batches)
        batches.sort(key=lambda b: len(b) < a.batch_groups)  # a short last batch goes to the end
        order[:] = [i for b in batches for i in b]

    arrange()

    def next_microbatch() -> list[MrtGroup]:
        nonlocal cursor
        if cursor + a.batch_groups > len(order):
            arrange()
            cursor = 0
        idxs = order[cursor : cursor + a.batch_groups]
        cursor += a.batch_groups
        return [train_groups[i] for i in idxs]

    student.train()
    while step < total_steps:
        lr = cosine_lr(step, total_steps, a.warmup, a.lr, a.min_lr)
        for pg in opt.param_groups:
            pg["lr"] = lr

        opt.zero_grad(set_to_none=True)
        s_mrt = s_kl = s_ce = s_t = 0.0
        for _ in range(a.grad_accum):
            mb = next_microbatch()
            loss, vm, vk, vc, vt = compute_mrt_step(
                student,
                ref_model,
                mb,
                cfg.pad_id,
                device,
                amp_dtype,
                a.weight,
                a.beta,
                a.char_risk,
                a.kl_anchor,
                a.ce_weight,
                a.teacher_weight,
                a.teacher_beta,
            )
            scaler.scale(loss / a.grad_accum).backward()
            s_t += vt / a.grad_accum
            s_mrt += vm / a.grad_accum
            s_kl += vk / a.grad_accum
            s_ce += vc / a.grad_accum

        scaler.unscale_(opt)
        torch.nn.utils.clip_grad_norm_(student.parameters(), 1.0)
        scaler.step(opt)
        scaler.update()

        step += 1
        mrt_acc += s_mrt
        kl_acc += s_kl
        ce_acc += s_ce
        t_acc += s_t
        log_n += 1

        if step % a.log_every == 0 or step == 1:
            dt = max(1e-6, time.time() - t0)
            vram = torch.cuda.max_memory_allocated() / 1e6 if device.type == "cuda" else 0.0
            print(
                f"step {step:5d}/{total_steps} | lr {lr:.2e} | mrt {mrt_acc / log_n:.4f} | "
                f"kl_ref {kl_acc / log_n:.4f} | ce {ce_acc / log_n:.4f} | teacher {t_acc / log_n:.4f} | {dt:.1f}s | peak VRAM {vram:.0f} MB",
                flush=True,
            )
            mrt_acc = kl_acc = ce_acc = t_acc = 0.0
            log_n = 0
            t0 = time.time()

        if step % a.eval_every == 0 or step == total_steps:
            val_sel, val_top1, val_ce = evaluate_mrt(student, val_groups, cfg.pad_id, device, amp_dtype, a.weight, picked=(picked := []))
            report = per_file(val_groups, val_sizes, picked)
            val_tl_sel = val_tl_top1 = 0.0
            if val_tl_groups:
                val_tl_sel, val_tl_top1, _ = evaluate_mrt(student, val_tl_groups, cfg.pad_id, device, amp_dtype, a.weight, picked=(picked := []))
                report += " | " + per_file(val_tl_groups, val_tl_sizes, picked)
                val_score = (1.0 - a.toneless_weight) * val_sel + a.toneless_weight * val_tl_sel
                toned_ok = val_sel <= init_sel + a.max_toned_regress
            else:
                val_score = val_sel
                toned_ok = True
            payload = {
                "config": cfg.__dict__,
                "model": student.state_dict(),
                "step": step,
                "val_sel": val_sel,
                "val_tl_sel": val_tl_sel,
            }
            torch.save(payload, latest_pt)
            tag = ""
            if val_score < best_val_score and toned_ok:
                best_val_score = val_score
                torch.save(payload, best_pt)
                nbytes = student.export_zlm(best_zlm)
                tag = f"  *NEW BEST* (exported {best_zlm}, {nbytes / 1e6:.2f} MB)"
            if val_tl_groups:
                print(
                    f"[eval] step {step:5d} | toned {val_sel:.2f} (init {init_sel:.2f}, top1 {val_top1:.2f}%) | "
                    f"toneless {val_tl_sel:.2f} (init {init_tl_sel:.2f}, top1 {val_tl_top1:.2f}%) | "
                    f"joint {val_score:.2f} | ce {val_ce:.4f}{tag}",
                    flush=True,
                )
            else:
                print(
                    f"[eval] step {step:5d} | val sel/100 {val_sel:.2f} (init {init_sel:.2f}) | "
                    f"top1 {val_top1:.2f}% | gold_ce {val_ce:.4f}{tag}",
                    flush=True,
                )
            print(f"[val files] {report}", flush=True)


if __name__ == "__main__":
    main()
