"""Compact Llama-style character-level Causal Transformer for Zhuin neural reranking.

Architecture choices optimized for pure-Rust mmap int8 CPU inference + RTX 3050 Ti training:
- Pre-norm RMSNorm, RoPE, SwiGLU MLP, tied token embedding / lm_head, no linear biases.
- Every hidden dimension is a multiple of 64 for AVX2 / NEON / Tensor Core alignment.
- Presets:
    * tiny   : 4L, d=256, 4H, ff=704  (~5.1M params,  ~5.2 MB int8)
    * base   : 6L, d=320, 5H, ff=896  (~10.0M params, ~10.1 MB int8)  [Recommended]
    * medium : 6L, d=384, 6H, ff=1024 (~13.5M params, ~13.6 MB int8)

Also implements per-channel symmetric int8 quantization and export/load for the compact
`.zlm` binary format (`ZLM1`) designed for zero-copy `mmap` loading in Rust.
"""
from __future__ import annotations

import dataclasses
import math
import struct
from typing import Any

import numpy as np

# ---------------------------------------------------------------------------
# Binary format (`ZLM1`) constants (64-byte header, 64-byte aligned tensors)
# ---------------------------------------------------------------------------
ZLM_MAGIC = b"ZLM1"
ZLM_HEADER_SIZE = 64
ZLM_ALIGN = 64

# Tensor layout order in ZLM1:
#   0. tok_emb      : int8 [vocab, d_model] + f32 scale [vocab]   (row-wise per-token)
#   For each layer l in 0..n_layer:
#     rms_attn      : f32 [d_model]
#     wq            : int8 [d_model, d_model] + f32 scale [d_model]
#     wk            : int8 [d_model, d_model] + f32 scale [d_model]
#     wv            : int8 [d_model, d_model] + f32 scale [d_model]
#     wo            : int8 [d_model, d_model] + f32 scale [d_model]
#     rms_ffn       : f32 [d_model]
#     w_gate        : int8 [d_ff, d_model]    + f32 scale [d_ff]
#     w_up          : int8 [d_ff, d_model]    + f32 scale [d_ff]
#     w_down        : int8 [d_model, d_ff]    + f32 scale [d_model]
#   Final:
#     rms_final     : f32 [d_model]
#   Note: lm_head is weight-tied to tok_emb (row-wise int8 + scale).


@dataclasses.dataclass
class StudentConfig:
    vocab_size: int = 7424
    n_layer: int = 6
    d_model: int = 320
    n_head: int = 5
    d_ff: int = 896
    max_seq_len: int = 128
    rope_theta: float = 10000.0
    rms_eps: float = 1e-6
    pad_id: int = 0
    bos_id: int = 1
    unk_id: int = 2

    @property
    def head_dim(self) -> int:
        assert self.d_model % self.n_head == 0
        return self.d_model // self.n_head

    @classmethod
    def preset(cls, name: str, vocab_size: int = 7424, max_seq_len: int = 128) -> "StudentConfig":
        presets = {
            "tiny": dict(n_layer=4, d_model=256, n_head=4, d_ff=704),
            "base": dict(n_layer=6, d_model=320, n_head=5, d_ff=896),
            "medium": dict(n_layer=6, d_model=384, n_head=6, d_ff=1024),
            # ~30 MB int8: the largest size within p95 30 ms / worst key 50 ms on a Ryzen 7 3700X
            "s30": dict(n_layer=8, d_model=512, n_head=8, d_ff=1408),
        }
        if name not in presets:
            raise ValueError(f"Unknown preset {name!r}; choose from {list(presets)}")
        return cls(vocab_size=vocab_size, max_seq_len=max_seq_len, **presets[name])

    def param_count(self) -> int:
        emb = self.vocab_size * self.d_model
        per_layer = (
            4 * self.d_model * self.d_model  # wq, wk, wv, wo
            + 3 * self.d_model * self.d_ff   # w_gate, w_up, w_down
            + 2 * self.d_model               # rms_attn, rms_ffn
        )
        return emb + self.n_layer * per_layer + self.d_model


# ---------------------------------------------------------------------------
# Per-row symmetric int8 quantization helpers (NumPy, framework-independent)
# ---------------------------------------------------------------------------

def quantize_rowwise_int8(w: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """Quantize 2D float32 weight [out, in] to symmetric int8 + float32 scale [out]."""
    w = np.asarray(w, dtype=np.float32)
    assert w.ndim == 2
    max_abs = np.max(np.abs(w), axis=1)
    scale = np.where(max_abs > 0.0, max_abs / 127.0, 1.0).astype(np.float32)
    q = np.clip(np.round(w / scale[:, None]), -127, 127).astype(np.int8)
    return q, scale


def _write_aligned(buf: bytearray, data: bytes) -> None:
    rem = len(buf) % ZLM_ALIGN
    if rem:
        buf.extend(b"\x00" * (ZLM_ALIGN - rem))
    buf.extend(data)


def _read_aligned(mv: memoryview, offset: int, nbytes: int) -> tuple[memoryview, int]:
    rem = offset % ZLM_ALIGN
    if rem:
        offset += ZLM_ALIGN - rem
    return mv[offset : offset + nbytes], offset + nbytes


def export_zlm_from_arrays(cfg: StudentConfig, tensors: dict[str, np.ndarray], out_path: str) -> int:
    """Serialize quantized model arrays to a `.zlm` file. Returns file size in bytes."""
    buf = bytearray()
    header = struct.pack(
        "<4sIIIIIIIIffI",
        ZLM_MAGIC,
        1,  # format version
        cfg.vocab_size,
        cfg.n_layer,
        cfg.d_model,
        cfg.n_head,
        cfg.d_ff,
        cfg.max_seq_len,
        cfg.pad_id,
        cfg.rope_theta,
        cfg.rms_eps,
        (cfg.bos_id & 0xFFFF) | ((cfg.unk_id & 0xFFFF) << 16),
    )
    assert len(header) <= ZLM_HEADER_SIZE
    buf.extend(header)
    buf.extend(b"\x00" * (ZLM_HEADER_SIZE - len(header)))

    def put_q2d(name: str) -> None:
        q, s = quantize_rowwise_int8(tensors[name])
        _write_aligned(buf, q.tobytes())
        _write_aligned(buf, s.astype("<f4").tobytes())

    def put_f32(name: str) -> None:
        arr = np.asarray(tensors[name], dtype="<f4")
        _write_aligned(buf, arr.tobytes())

    put_q2d("tok_emb.weight")
    for i in range(cfg.n_layer):
        p = f"layers.{i}"
        put_f32(f"{p}.rms_attn.weight")
        put_q2d(f"{p}.attn.wq.weight")
        put_q2d(f"{p}.attn.wk.weight")
        put_q2d(f"{p}.attn.wv.weight")
        put_q2d(f"{p}.attn.wo.weight")
        put_f32(f"{p}.rms_ffn.weight")
        put_q2d(f"{p}.ffn.w_gate.weight")
        put_q2d(f"{p}.ffn.w_up.weight")
        put_q2d(f"{p}.ffn.w_down.weight")
    put_f32("rms_final.weight")

    with open(out_path, "wb") as f:
        f.write(buf)
    return len(buf)


class NumpyZlmModel:
    """Pure-NumPy reference reader & scorer for `.zlm` int8 models.

    Verifies exact numerical parity between PyTorch training and the future pure-Rust
    mmap int8 inference engine (including dequantization, RMSNorm, RoPE, and SwiGLU).
    """

    def __init__(self, path: str) -> None:
        with open(path, "rb") as f:
            raw = f.read()
        mv = memoryview(raw)
        magic, ver, vocab, n_layer, d_model, n_head, d_ff, max_seq, pad_id, rope_theta, rms_eps, ids = struct.unpack_from(
            "<4sIIIIIIIIffI", mv, 0
        )
        if magic != ZLM_MAGIC or ver != 1:
            raise ValueError(f"Unsupported ZLM header: magic={magic!r}, ver={ver}")
        self.cfg = StudentConfig(
            vocab_size=vocab,
            n_layer=n_layer,
            d_model=d_model,
            n_head=n_head,
            d_ff=d_ff,
            max_seq_len=max_seq,
            rope_theta=rope_theta,
            rms_eps=rms_eps,
            pad_id=pad_id,
            bos_id=ids & 0xFFFF,
            unk_id=(ids >> 16) & 0xFFFF,
        )
        off = ZLM_HEADER_SIZE

        def take_q2d(rows: int, cols: int) -> tuple[np.ndarray, np.ndarray]:
            nonlocal off
            qb, off = _read_aligned(mv, off, rows * cols)
            sb, off = _read_aligned(mv, off, rows * 4)
            q = np.frombuffer(qb, dtype=np.int8).reshape(rows, cols)
            s = np.frombuffer(sb, dtype="<f4").reshape(rows)
            return q, s

        def take_f32(n: int) -> np.ndarray:
            nonlocal off
            fb, off = _read_aligned(mv, off, n * 4)
            return np.frombuffer(fb, dtype="<f4").copy()

        self.tok_emb = take_q2d(vocab, d_model)
        self.layers: list[dict[str, Any]] = []
        for _ in range(n_layer):
            layer = {
                "rms_attn": take_f32(d_model),
                "wq": take_q2d(d_model, d_model),
                "wk": take_q2d(d_model, d_model),
                "wv": take_q2d(d_model, d_model),
                "wo": take_q2d(d_model, d_model),
                "rms_ffn": take_f32(d_model),
                "w_gate": take_q2d(d_ff, d_model),
                "w_up": take_q2d(d_ff, d_model),
                "w_down": take_q2d(d_model, d_ff),
            }
            self.layers.append(layer)
        self.rms_final = take_f32(d_model)

        # Precompute RoPE cos/sin
        hd = self.cfg.head_dim
        inv_freq = 1.0 / (self.cfg.rope_theta ** (np.arange(0, hd, 2, dtype=np.float32) / hd))
        pos = np.arange(self.cfg.max_seq_len, dtype=np.float32)
        freqs = np.outer(pos, inv_freq)
        self.cos = np.cos(freqs)
        self.sin = np.sin(freqs)

    @staticmethod
    def _qlinear(x: np.ndarray, qs: tuple[np.ndarray, np.ndarray]) -> np.ndarray:
        q, s = qs
        # Dequantize row-wise: equivalent to int8 dot product * row_scale
        return (x @ q.astype(np.float32).T) * s

    def _rmsnorm(self, x: np.ndarray, w: np.ndarray) -> np.ndarray:
        rms = np.sqrt(np.mean(x * x, axis=-1, keepdims=True) + self.cfg.rms_eps)
        return (x / rms) * w

    def _apply_rope(self, x: np.ndarray) -> np.ndarray:
        # x: [T, H, hd]
        t = x.shape[0]
        c = self.cos[:t, None, :]
        s = self.sin[:t, None, :]
        x1 = x[..., 0::2]
        x2 = x[..., 1::2]
        out = np.empty_like(x)
        out[..., 0::2] = x1 * c - x2 * s
        out[..., 1::2] = x1 * s + x2 * c
        return out

    def score_ids(self, ids: list[int]) -> float:
        """Compute total natural-log probability sum_{t=1..L-1} log P(ids[t] | ids[:t])."""
        t = len(ids)
        if t < 2:
            return 0.0
        q_emb, s_emb = self.tok_emb
        idx = np.asarray(ids, dtype=np.int64)
        x = q_emb[idx].astype(np.float32) * s_emb[idx, None]  # [T, D]
        h_cnt = self.cfg.n_head
        hd = self.cfg.head_dim
        scale = 1.0 / math.sqrt(hd)
        causal = np.triu(np.full((t, t), -1e9, dtype=np.float32), k=1)

        for ly in self.layers:
            xn = self._rmsnorm(x, ly["rms_attn"])
            q = self._apply_rope(self._qlinear(xn, ly["wq"]).reshape(t, h_cnt, hd))
            k = self._apply_rope(self._qlinear(xn, ly["wk"]).reshape(t, h_cnt, hd))
            v = self._qlinear(xn, ly["wv"]).reshape(t, h_cnt, hd)
            # [H, T, hd]
            qt = q.transpose(1, 0, 2)
            kt = k.transpose(1, 0, 2)
            vt = v.transpose(1, 0, 2)
            att = (qt @ kt.transpose(0, 2, 1)) * scale + causal[None, :, :]
            att -= np.max(att, axis=-1, keepdims=True)
            att = np.exp(att)
            att /= np.sum(att, axis=-1, keepdims=True)
            ctx = (att @ vt).transpose(1, 0, 2).reshape(t, self.cfg.d_model)
            x = x + self._qlinear(ctx, ly["wo"])

            xn = self._rmsnorm(x, ly["rms_ffn"])
            gate = self._qlinear(xn, ly["w_gate"])
            gate = gate / (1.0 + np.exp(-gate))  # SiLU
            up = self._qlinear(xn, ly["w_up"])
            x = x + self._qlinear(gate * up, ly["w_down"])

        x = self._rmsnorm(x[:-1], self.rms_final)  # [T-1, D]
        logits = self._qlinear(x, self.tok_emb)    # [T-1, V]
        # log_softmax at target positions ids[1:]
        m = np.max(logits, axis=-1, keepdims=True)
        lse = m[:, 0] + np.log(np.sum(np.exp(logits - m), axis=-1))
        targets = idx[1:]
        target_logits = logits[np.arange(t - 1), targets]
        return float(np.sum(target_logits - lse))


# ---------------------------------------------------------------------------
# PyTorch Student Model (imported lazily so NumPy tools work without PyTorch)
# ---------------------------------------------------------------------------

def build_torch_model(cfg: StudentConfig):
    import torch
    import torch.nn as nn
    import torch.nn.functional as F

    class RMSNorm(nn.Module):
        def __init__(self, dim: int, eps: float) -> None:
            super().__init__()
            self.eps = eps
            self.weight = nn.Parameter(torch.ones(dim))

        def forward(self, x: torch.Tensor) -> torch.Tensor:
            orig_dtype = x.dtype
            xf = x.float()
            norm = xf * torch.rsqrt(xf.pow(2).mean(-1, keepdim=True) + self.eps)
            return (norm * self.weight.float()).to(orig_dtype)

    def apply_rope(x: torch.Tensor, cos: torch.Tensor, sin: torch.Tensor) -> torch.Tensor:
        # x: [B, H, T, hd], cos/sin: [1, 1, T, hd/2]
        x1 = x[..., 0::2]
        x2 = x[..., 1::2]
        out = torch.empty_like(x)
        out[..., 0::2] = x1 * cos - x2 * sin
        out[..., 1::2] = x1 * sin + x2 * cos
        return out

    class CausalSelfAttention(nn.Module):
        def __init__(self, c: StudentConfig) -> None:
            super().__init__()
            self.n_head = c.n_head
            self.head_dim = c.head_dim
            self.wq = nn.Linear(c.d_model, c.d_model, bias=False)
            self.wk = nn.Linear(c.d_model, c.d_model, bias=False)
            self.wv = nn.Linear(c.d_model, c.d_model, bias=False)
            self.wo = nn.Linear(c.d_model, c.d_model, bias=False)

        def forward(self, x: torch.Tensor, cos: torch.Tensor, sin: torch.Tensor) -> torch.Tensor:
            b, t, d = x.shape
            q = self.wq(x).view(b, t, self.n_head, self.head_dim).transpose(1, 2)
            k = self.wk(x).view(b, t, self.n_head, self.head_dim).transpose(1, 2)
            v = self.wv(x).view(b, t, self.n_head, self.head_dim).transpose(1, 2)
            q = apply_rope(q, cos, sin)
            k = apply_rope(k, cos, sin)
            y = F.scaled_dot_product_attention(q, k, v, is_causal=True)
            return self.wo(y.transpose(1, 2).contiguous().view(b, t, d))

    class SwiGLU(nn.Module):
        def __init__(self, c: StudentConfig) -> None:
            super().__init__()
            self.w_gate = nn.Linear(c.d_model, c.d_ff, bias=False)
            self.w_up = nn.Linear(c.d_model, c.d_ff, bias=False)
            self.w_down = nn.Linear(c.d_ff, c.d_model, bias=False)

        def forward(self, x: torch.Tensor) -> torch.Tensor:
            return self.w_down(F.silu(self.w_gate(x)) * self.w_up(x))

    class Block(nn.Module):
        def __init__(self, c: StudentConfig) -> None:
            super().__init__()
            self.rms_attn = RMSNorm(c.d_model, c.rms_eps)
            self.attn = CausalSelfAttention(c)
            self.rms_ffn = RMSNorm(c.d_model, c.rms_eps)
            self.ffn = SwiGLU(c)

        def forward(self, x: torch.Tensor, cos: torch.Tensor, sin: torch.Tensor) -> torch.Tensor:
            x = x + self.attn(self.rms_attn(x), cos, sin)
            x = x + self.ffn(self.rms_ffn(x))
            return x

    class ZhuinStudentLM(nn.Module):
        def __init__(self, c: StudentConfig) -> None:
            super().__init__()
            self.cfg = c
            self.tok_emb = nn.Embedding(c.vocab_size, c.d_model)
            self.layers = nn.ModuleList([Block(c) for _ in range(c.n_layer)])
            self.rms_final = RMSNorm(c.d_model, c.rms_eps)

            inv_freq = 1.0 / (c.rope_theta ** (torch.arange(0, c.head_dim, 2).float() / c.head_dim))
            pos = torch.arange(c.max_seq_len).float()
            freqs = torch.outer(pos, inv_freq)
            self.register_buffer("rope_cos", freqs.cos()[None, None, :, :], persistent=False)
            self.register_buffer("rope_sin", freqs.sin()[None, None, :, :], persistent=False)

            self.apply(self._init_weights)
            # Scaled init on residual output projections (GPT-2 / Llama convention)
            resid_std = 0.02 / math.sqrt(2.0 * c.n_layer)
            for ly in self.layers:
                nn.init.normal_(ly.attn.wo.weight, mean=0.0, std=resid_std)
                nn.init.normal_(ly.ffn.w_down.weight, mean=0.0, std=resid_std)

        @staticmethod
        def _init_weights(m: nn.Module) -> None:
            if isinstance(m, (nn.Linear, nn.Embedding)):
                nn.init.normal_(m.weight, mean=0.0, std=0.02)

        def forward(self, input_ids: torch.Tensor) -> torch.Tensor:
            b, t = input_ids.shape
            x = self.tok_emb(input_ids)
            cos = self.rope_cos[:, :, :t, :].to(x.dtype)
            sin = self.rope_sin[:, :, :t, :].to(x.dtype)
            for ly in self.layers:
                x = ly(x, cos, sin)
            x = self.rms_final(x)
            return F.linear(x, self.tok_emb.weight)

        @torch.no_grad()
        def score_batch(self, input_ids: torch.Tensor, mask: torch.Tensor) -> torch.Tensor:
            """Return sum of log P(token | prefix) for positions 1.., excluding masked pads."""
            logits = self.forward(input_ids)[:, :-1, :].float()
            lp = F.log_softmax(logits, dim=-1).gather(2, input_ids[:, 1:, None]).squeeze(-1)
            return (lp * mask[:, 1:].float()).sum(dim=1)

        def export_zlm(self, out_path: str) -> int:
            tensors = {k: v.detach().cpu().float().numpy() for k, v in self.state_dict().items()}
            return export_zlm_from_arrays(self.cfg, tensors, out_path)

    return ZhuinStudentLM(cfg)
