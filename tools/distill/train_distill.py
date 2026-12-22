"""Stage-1 online KL distillation trainer engineered for RTX 3050 Ti (4 GB VRAM).

Distills `ckiplab/gpt2-base-chinese` (102M, FP16 no_grad) into a compact 6-layer
character-level Llama-style student (~10M params, ~10 MB int8 `.zlm`).

Memory optimizations for 4 GB VRAM:
- Online teacher runs in FP16 with `torch.no_grad()` (~220 MB weights).
- Chunked token-level KL + CE loss (chunks of 512 valid tokens -> ~15 MB peak logit VRAM).
- Dynamic per-batch padding + gradient accumulation (effective batch 128).
- Automatic checkpointing (`latest.pt`, `best.pt`, `best.zlm`) with `--resume` support.

Usage (RTX 3050 Ti 4 GB):
    python tools/distill/train_distill.py \\
        --vocab data/distill/vocab.tsv \\
        --data data/distill/shards \\
        --out runs/student-base \\
        --preset base \\
        --steps 15000 \\
        --batch-size 16 --grad-accum 8 \\
        --amp fp16
"""
from __future__ import annotations

import argparse
import math
import os
import sys
import time

import numpy as np
import torch
import torch.nn.functional as F
from torch.utils.data import DataLoader, Dataset, Subset

from build_vocab import load_student_vocab
from model import StudentConfig, build_torch_model


class ShardDataset(Dataset):
    """Zero-RAM-bloat memory-mapped dataset of variable-length uint16 token sequences.

    Opens memmaps lazily inside worker processes so Windows `spawn` DataLoader can pickle it.
    """

    def __init__(self, shard_dir: str, split: str, max_len: int) -> None:
        self.bin_path = os.path.join(shard_dir, f"{split}.bin")
        self.idx_path = os.path.join(shard_dir, f"{split}.idx")
        self.max_len = max_len
        self.tokens: np.memmap | None = None
        self.offsets: np.memmap | None = None
        # Read sample count from idx file size without holding an open memmap handle
        self.n = (os.path.getsize(self.idx_path) // 8) - 1

    def _ensure_open(self) -> None:
        if self.tokens is None:
            self.tokens = np.memmap(self.bin_path, dtype="<u2", mode="r")
            self.offsets = np.memmap(self.idx_path, dtype="<u8", mode="r")

    def __len__(self) -> int:
        return self.n

    def __getitem__(self, idx: int) -> np.ndarray:
        self._ensure_open()
        assert self.tokens is not None and self.offsets is not None
        s = int(self.offsets[idx])
        e = int(self.offsets[idx + 1])
        return np.array(self.tokens[s : min(e, s + self.max_len)], dtype=np.int64)


class LengthBucketSampler:
    """Endless micro-batches of samples of similar length, each at most `budget` padded tokens.

    Samples are short clauses and long windows; mixing them wastes most of a batch on padding.
    """

    def __init__(self, ds: ShardDataset, budget: int, seed: int, pool: int = 1 << 16) -> None:
        offsets = np.fromfile(ds.idx_path, dtype="<u8")
        self.lengths = np.minimum(np.diff(offsets), ds.max_len).astype(np.int32)
        self.budget = budget
        self.seed = seed
        self.pool = pool

    def __iter__(self):
        rng = np.random.default_rng(self.seed)
        while True:
            order = rng.permutation(len(self.lengths))
            for p in range(0, len(order), self.pool):
                part = order[p : p + self.pool]
                part = part[np.argsort(self.lengths[part], kind="stable")]
                widths = (self.lengths[part] + 7) // 8 * 8
                batches = []
                end = len(part)
                while end > 0:  # longest first, so the last sample fixes the padded width
                    n = min(end, max(1, self.budget // int(widths[end - 1])))
                    batches.append(part[end - n : end])
                    end -= n
                for i in rng.permutation(len(batches)):
                    yield batches[i].tolist()


class PadCollate:
    """Top-level picklable collate_fn for Windows `spawn` DataLoader."""

    def __init__(self, pad_id: int) -> None:
        self.pad_id = pad_id

    def __call__(self, batch: list[np.ndarray]) -> tuple[torch.Tensor, torch.Tensor]:
        max_l = max(len(x) for x in batch)
        # Round up to multiple of 8 for Tensor Core efficiency
        max_l = ((max_l + 7) // 8) * 8
        ids = torch.full((len(batch), max_l), self.pad_id, dtype=torch.long)
        mask = torch.zeros((len(batch), max_l), dtype=torch.bool)
        for i, arr in enumerate(batch):
            l = len(arr)
            ids[i, :l] = torch.from_numpy(arr)
            mask[i, :l] = True
        return ids, mask


def load_teacher(model_name: str, device: torch.device, dtype: torch.dtype):
    import huggingface_hub
    from transformers import GPT2Config, GPT2LMHeadModel

    print(f"[teacher] loading {model_name} ({dtype})...", file=sys.stderr)
    cfg = GPT2Config.from_pretrained(model_name)
    teacher = GPT2LMHeadModel(cfg)
    # `model_name` may be a local folder holding config.json + pytorch_model.bin
    if os.path.isdir(model_name):
        weights = os.path.join(model_name, "pytorch_model.bin")
    else:
        weights = huggingface_hub.hf_hub_download(model_name, "pytorch_model.bin")
    teacher.load_state_dict(torch.load(weights, map_location="cpu", weights_only=True), strict=False)
    teacher.tie_weights()
    teacher = teacher.to(device=device, dtype=dtype).eval()
    for p in teacher.parameters():
        p.requires_grad_(False)
    return teacher


def chunked_distill_loss(
    student_logits: torch.Tensor,
    teacher_logits: torch.Tensor | None,
    targets: torch.Tensor,
    valid_mask: torch.Tensor,
    s2t: torch.Tensor,
    valid_vocab_mask: torch.Tensor,
    alpha: float,
    temperature: float,
    chunk_tokens: int = 512,
) -> tuple[torch.Tensor, float, float]:
    """Compute alpha * T^2 * KL + (1 - alpha) * CE in token chunks to keep VRAM < 1.5 GB."""
    # Flatten only active next-token positions: [N_valid, V_s]
    flat_mask = valid_mask.reshape(-1)
    idx = flat_mask.nonzero(as_tuple=False).squeeze(-1)
    n_tok = idx.numel()
    if n_tok == 0:
        zero = student_logits.sum() * 0.0
        return zero, 0.0, 0.0

    s_flat = student_logits.reshape(-1, student_logits.size(-1)).index_select(0, idx)
    y_flat = targets.reshape(-1).index_select(0, idx)
    t_flat = (
        teacher_logits.reshape(-1, teacher_logits.size(-1)).index_select(0, idx)
        if (teacher_logits is not None and alpha > 0.0)
        else None
    )

    total_loss = torch.zeros((), device=student_logits.device, dtype=torch.float32)
    ce_sum = 0.0
    kl_sum = 0.0
    inv_t = 1.0 / temperature
    t2 = temperature * temperature
    neg_inf = torch.tensor(-1e4, device=student_logits.device, dtype=torch.float32)

    for start in range(0, n_tok, chunk_tokens):
        end = min(start + chunk_tokens, n_tok)
        weight = (end - start) / n_tok
        s_c = s_flat[start:end].float()
        y_c = y_flat[start:end]

        # Do NOT mask student logits: CE & teacher t_prob=0 naturally push [PAD]/[RSV*] down,
        # so runtime inference needs no vocab mask.
        ce = F.cross_entropy(s_c, y_c)
        ce_sum += ce.item() * weight

        if t_flat is not None:
            with torch.no_grad():
                t_sub = t_flat[start:end].index_select(-1, s2t).float()
                t_sub = torch.where(valid_vocab_mask, t_sub, neg_inf)
                t_prob = F.softmax(t_sub * inv_t, dim=-1)
            s_logp = F.log_softmax(s_c * inv_t, dim=-1)
            kl = F.kl_div(s_logp, t_prob, reduction="batchmean") * t2
            kl_sum += kl.item() * weight
            chunk_loss = (1.0 - alpha) * ce + alpha * kl
        else:
            chunk_loss = ce

        total_loss = total_loss + chunk_loss * weight

    return total_loss, ce_sum, kl_sum


@torch.no_grad()
def evaluate_val(
    student,
    val_loader: DataLoader,
    valid_vocab_mask: torch.Tensor,
    device: torch.device,
    amp_dtype: torch.dtype | None,
    max_batches: int = 100,
) -> float:
    student.eval()
    neg_inf = torch.tensor(-1e4, device=device, dtype=torch.float32)
    loss_sum = 0.0
    tok_sum = 0
    for bi, (ids, mask) in enumerate(val_loader):
        if bi >= max_batches:
            break
        ids = ids.to(device, non_blocking=True)
        mask = mask.to(device, non_blocking=True)
        with torch.amp.autocast("cuda", dtype=amp_dtype, enabled=amp_dtype is not None):
            logits = student(ids)[:, :-1, :]
        targets = ids[:, 1:]
        valid = mask[:, 1:]
        flat = valid.reshape(-1).nonzero(as_tuple=False).squeeze(-1)
        if flat.numel() == 0:
            continue
        s_c = logits.reshape(-1, logits.size(-1)).index_select(0, flat).float()
        y_c = targets.reshape(-1).index_select(0, flat)
        loss_sum += F.cross_entropy(s_c, y_c, reduction="sum").item()
        tok_sum += flat.numel()
    student.train()
    return loss_sum / max(1, tok_sum)


def cosine_lr(step: int, total: int, warmup: int, max_lr: float, min_lr: float) -> float:
    if step < warmup:
        return max_lr * (step + 1) / max(1, warmup)
    if step >= total:
        return min_lr
    ratio = (step - warmup) / max(1, total - warmup)
    return min_lr + 0.5 * (max_lr - min_lr) * (1.0 + math.cos(math.pi * ratio))


def main() -> None:
    p = argparse.ArgumentParser(description="Stage-1 KL distillation for Zhuin student LM (4GB VRAM friendly).")
    p.add_argument("--vocab", required=True, help="vocab.tsv from build_vocab.py")
    p.add_argument("--data", required=True, help="Shard directory from prepare_data.py")
    p.add_argument("--out", required=True, help="Run output directory for checkpoints & .zlm")
    p.add_argument("--preset", choices=["tiny", "base", "medium", "s30"], default="base")
    p.add_argument("--teacher", default="ckiplab/gpt2-base-chinese")
    p.add_argument("--alpha", type=float, default=0.7, help="KL distillation weight (0.0 = pure CE, no teacher)")
    p.add_argument("--temperature", type=float, default=2.0, help="Distillation softmax temperature")
    p.add_argument("--max-len", type=int, default=64)
    p.add_argument("--batch-size", type=int, default=16, help="Micro-batch size (16 fits 4GB VRAM with headroom)")
    p.add_argument("--bucket-tokens", type=int, default=0,
                   help="Micro-batches of similar-length samples holding at most N padded tokens (0 = --batch-size random samples)")
    p.add_argument("--grad-accum", type=int, default=8, help="Gradient accumulation steps")
    p.add_argument("--steps", type=int, default=15000, help="Optimizer steps")
    p.add_argument("--warmup", type=int, default=500)
    p.add_argument("--lr", type=float, default=1.2e-3)
    p.add_argument("--min-lr", type=float, default=1.0e-4)
    p.add_argument("--weight-decay", type=float, default=0.05)
    p.add_argument("--amp", choices=["fp16", "bf16", "none"], default="fp16")
    p.add_argument("--eval-every", type=int, default=500)
    p.add_argument("--log-every", type=int, default=50)
    p.add_argument("--workers", type=int, default=2)
    p.add_argument("--resume", action="store_true", help="Resume from <out>/latest.pt if present")
    p.add_argument("--seed", type=int, default=42)
    a = p.parse_args()

    torch.manual_seed(a.seed)
    np.random.seed(a.seed)
    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    amp_dtype = None
    if device.type == "cuda":
        torch.backends.cuda.matmul.allow_tf32 = True
        torch.backends.cudnn.allow_tf32 = True
        if a.amp == "fp16":
            amp_dtype = torch.float16
        elif a.amp == "bf16":
            amp_dtype = torch.bfloat16

    tok_to_id, id_to_tok, s2t_list = load_student_vocab(a.vocab)
    cfg = StudentConfig.preset(a.preset, vocab_size=len(id_to_tok), max_seq_len=max(128, a.max_len))
    print(
        f"[student] preset={a.preset} vocab={cfg.vocab_size} layers={cfg.n_layer} "
        f"d={cfg.d_model} heads={cfg.n_head} ff={cfg.d_ff} params={cfg.param_count():,} "
        f"(~{cfg.param_count() / 1e6:.2f} MB int8) on {device}",
        file=sys.stderr,
    )

    student = build_torch_model(cfg).to(device)
    s2t = torch.tensor(s2t_list, dtype=torch.long, device=device)
    # Valid prediction targets: exclude [PAD] (0) and padded [RSV*] slots
    valid_vocab_mask = torch.tensor(
        [i != cfg.pad_id and not tok.startswith("[RSV") for i, tok in enumerate(id_to_tok)],
        dtype=torch.bool,
        device=device,
    )

    teacher = None
    if a.alpha > 0.0:
        t_dtype = torch.float16 if device.type == "cuda" else torch.float32
        teacher = load_teacher(a.teacher, device, t_dtype)
        # Guard against teacher vocab size slightly smaller than s2t max
        t_vocab = teacher.config.vocab_size
        s2t = s2t.clamp(0, t_vocab - 1)

    train_ds = ShardDataset(a.data, "train", a.max_len)
    val_ds = ShardDataset(a.data, "val", a.max_len)
    # Uniformly strided validation subset across all concatenated corpus sources
    val_cap = max(1, a.batch_size * 2 * 100)
    if len(val_ds) > val_cap:
        stride = len(val_ds) // val_cap
        val_eval_ds: Dataset = Subset(val_ds, list(range(0, len(val_ds), stride))[:val_cap])
    else:
        val_eval_ds = val_ds
    collate = PadCollate(cfg.pad_id)
    start_step = 0
    if a.resume and os.path.isfile(os.path.join(a.out, "latest.pt")):
        start_step = int(torch.load(os.path.join(a.out, "latest.pt"), map_location="cpu", weights_only=False)["step"])
    batching: dict = (
        {"batch_sampler": LengthBucketSampler(train_ds, a.bucket_tokens, a.seed + start_step)}
        if a.bucket_tokens > 0
        else {"batch_size": a.batch_size, "shuffle": True, "drop_last": True}
    )
    train_loader = DataLoader(
        train_ds,
        **batching,
        num_workers=a.workers,
        pin_memory=(device.type == "cuda"),
        persistent_workers=(a.workers > 0),
        collate_fn=collate,
    )
    val_loader = DataLoader(
        val_eval_ds,
        batch_size=a.batch_size * 2,
        shuffle=False,
        num_workers=0,
        collate_fn=collate,
    )
    print(f"[data] train={len(train_ds):,} samples, val={len(val_ds):,} samples", file=sys.stderr)

    # AdamW with weight decay only on 2D+ tensors (standard Transformer practice)
    decay_params = [p for n, p in student.named_parameters() if p.ndim >= 2]
    nodecay_params = [p for n, p in student.named_parameters() if p.ndim < 2]
    opt = torch.optim.AdamW(
        [{"params": decay_params, "weight_decay": a.weight_decay}, {"params": nodecay_params, "weight_decay": 0.0}],
        lr=a.lr,
        betas=(0.9, 0.95),
        fused=(device.type == "cuda"),
    )
    scaler = torch.amp.GradScaler("cuda", enabled=(device.type == "cuda" and a.amp == "fp16"))

    os.makedirs(a.out, exist_ok=True)
    latest_path = os.path.join(a.out, "latest.pt")
    best_path = os.path.join(a.out, "best.pt")
    best_zlm = os.path.join(a.out, "best.zlm")

    step = 0
    best_val = float("inf")
    if a.resume and os.path.isfile(latest_path):
        ckpt = torch.load(latest_path, map_location=device, weights_only=False)
        student.load_state_dict(ckpt["model"])
        opt.load_state_dict(ckpt["opt"])
        if "scaler" in ckpt:
            scaler.load_state_dict(ckpt["scaler"])
        step = int(ckpt["step"])
        best_val = float(ckpt.get("best_val", float("inf")))
        print(f"[resume] resumed from step {step} (best_val={best_val:.4f})", file=sys.stderr)

    def save_ckpt(path: str) -> None:
        torch.save(
            {
                "config": cfg.__dict__,
                "model": student.state_dict(),
                "opt": opt.state_dict(),
                "scaler": scaler.state_dict(),
                "step": step,
                "best_val": best_val,
            },
            path,
        )

    student.train()
    data_iter = iter(train_loader)
    t0 = time.time()
    tokens_seen = 0
    ce_acc = 0.0
    kl_acc = 0.0
    log_steps = 0

    while step < a.steps:
        lr = cosine_lr(step, a.steps, a.warmup, a.lr, a.min_lr)
        for pg in opt.param_groups:
            pg["lr"] = lr

        opt.zero_grad(set_to_none=True)
        step_ce = 0.0
        step_kl = 0.0

        for _ in range(a.grad_accum):
            try:
                ids, mask = next(data_iter)
            except StopIteration:
                data_iter = iter(train_loader)
                ids, mask = next(data_iter)

            ids = ids.to(device, non_blocking=True)
            mask = mask.to(device, non_blocking=True)
            targets = ids[:, 1:]
            valid = mask[:, 1:]
            tokens_seen += int(valid.sum().item())

            t_logits = None
            if teacher is not None:
                with torch.no_grad():
                    t_ids = s2t[ids]
                    t_logits = teacher(input_ids=t_ids, attention_mask=mask.long(), use_cache=False).logits[:, :-1, :]

            with torch.amp.autocast("cuda", dtype=amp_dtype, enabled=amp_dtype is not None):
                s_logits = student(ids)[:, :-1, :]

            loss, ce_v, kl_v = chunked_distill_loss(
                s_logits, t_logits, targets, valid, s2t, valid_vocab_mask, a.alpha, a.temperature
            )
            scaler.scale(loss / a.grad_accum).backward()
            step_ce += ce_v / a.grad_accum
            step_kl += kl_v / a.grad_accum

        scaler.unscale_(opt)
        torch.nn.utils.clip_grad_norm_(student.parameters(), 1.0)
        scaler.step(opt)
        scaler.update()

        step += 1
        ce_acc += step_ce
        kl_acc += step_kl
        log_steps += 1

        if step % a.log_every == 0 or step == 1:
            dt = max(1e-6, time.time() - t0)
            vram = torch.cuda.max_memory_allocated() / 1e6 if device.type == "cuda" else 0.0
            print(
                f"step {step:6d}/{a.steps} | lr {lr:.2e} | ce {ce_acc / log_steps:.4f} | "
                f"kl {kl_acc / log_steps:.4f} | {tokens_seen / dt:,.0f} tok/s | peak VRAM {vram:.0f} MB",
                flush=True,
            )
            ce_acc = kl_acc = 0.0
            log_steps = 0
            tokens_seen = 0
            t0 = time.time()

        if step % a.eval_every == 0 or step == a.steps:
            val_ce = evaluate_val(student, val_loader, valid_vocab_mask, device, amp_dtype)
            ppl = math.exp(min(20.0, val_ce))
            save_ckpt(latest_path)
            tag = ""
            if val_ce < best_val:
                best_val = val_ce
                save_ckpt(best_path)
                nbytes = student.export_zlm(best_zlm)
                tag = f"  *NEW BEST* (exported {best_zlm}, {nbytes / 1e6:.2f} MB)"
            print(f"[eval] step {step:6d} | val_ce {val_ce:.4f} | val_ppl {ppl:.2f}{tag}", flush=True)


if __name__ == "__main__":
    main()
