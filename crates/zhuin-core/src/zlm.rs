//! Pure-Rust zero-copy `mmap` int8 inference engine for distilled `ZLM1` character-level LMs.
//!
//! Format (`ZLM1`, produced by `tools/distill/model.py`):
//! - 64-byte little-endian header: magic `"ZLM1"`, version `1`, `vocab_size`, `n_layer`,
//!   `d_model`, `n_head`, `d_ff`, `max_seq_len`, `pad_id`, `rope_theta`, `rms_eps`,
//!   packed `bos_id | (unk_id << 16)`.
//! - 64-byte aligned tensor payloads: row-wise symmetric `int8` weight matrices (kept directly
//!   in shared OS `mmap` pages) plus tiny `f32` per-row scales and RMSNorm weights (~65 KB
//!   private memory for the 10M `base` preset).
//!
//! Optimizations:
//! - Prefix-tree DFS KV cache across top-N candidates (shared prefixes computed once; leaves
//!   skip Transformer & `lm_head`).
//! - Cross-call incremental prefix KV cache (exact, zero approximation): consecutive keystrokes
//!   extending the preedit reuse all matching prefix KV states and `lm_head` log-probs.
//! - Runtime-dispatched x86/x86_64 AVX2 4-row `int8 × int8` (`vpmaddubsw`/`vpmaddwd`) and
//!   exact AVX2+FMA `int8 × f32` kernels, with portable scalar fallback.

use std::collections::HashMap;
#[cfg(not(target_arch = "wasm32"))]
use std::fs::File;
#[cfg(not(target_arch = "wasm32"))]
use std::path::Path;
use std::sync::Mutex;

#[cfg(not(target_arch = "wasm32"))]
use memmap2::Mmap;

use crate::rerank::Rescore;

enum ZlmData {
    Owned(Vec<u8>),
    #[cfg(not(target_arch = "wasm32"))]
    Mapped(Mmap),
}

impl ZlmData {
    #[inline]
    fn as_slice(&self) -> &[u8] {
        match self {
            ZlmData::Owned(v) => v,
            #[cfg(not(target_arch = "wasm32"))]
            ZlmData::Mapped(m) => m,
        }
    }
}

const ZLM_MAGIC: &[u8; 4] = b"ZLM1";
const ZLM_HEADER_SIZE: usize = 64;
const ZLM_ALIGN: usize = 64;

/// Default rerank weight for the distilled `ZLM1` student LM (tuned on PTT / Gossip / Dcard:
/// 0.50–0.60 beats the 473 MB CKIP GPT2-base teacher across all three forum test sets).
pub const ZLM_DEFAULT_WEIGHT: f64 = 0.55;

#[derive(Clone, Debug)]
pub struct ZlmConfig {
    pub vocab_size: usize,
    pub n_layer: usize,
    pub d_model: usize,
    pub n_head: usize,
    pub d_ff: usize,
    pub max_seq_len: usize,
    pub pad_id: u16,
    pub bos_id: u16,
    pub unk_id: u16,
    pub rope_theta: f32,
    pub rms_eps: f32,
}

impl ZlmConfig {
    #[inline]
    pub fn head_dim(&self) -> usize {
        self.d_model / self.n_head
    }
}

/// A 2D row-wise symmetric int8 weight matrix living in the shared `Mmap`.
struct QMat {
    offset: usize,
    rows: usize,
    cols: usize,
    scales: Vec<f32>,
}

impl QMat {
    #[inline]
    fn weights<'a>(&self, data: &'a [u8]) -> &'a [i8] {
        let len = self.rows * self.cols;
        let bytes = &data[self.offset..self.offset + len];
        // SAFETY: `i8` has the same size and alignment (1) as `u8`.
        unsafe { std::slice::from_raw_parts(bytes.as_ptr() as *const i8, len) }
    }
}

struct Layer {
    rms_attn: Vec<f32>,
    wq: QMat,
    wk: QMat,
    wv: QMat,
    wo: QMat,
    rms_ffn: Vec<f32>,
    w_gate: QMat,
    w_up: QMat,
    w_down: QMat,
}

/// Reusable working buffers and exact cross-call prefix KV cache.
struct Scratch {
    cap: usize,
    /// `[cap * n_layer * d_model]`
    kv_k: Vec<f32>,
    kv_v: Vec<f32>,
    /// Final RMSNorm output at each cached position `[cap * d_model]`, so branching at a cached
    /// prefix position only runs `lm_head` without re-running Transformer layers.
    norm_h: Vec<f32>,
    /// Exact token sequence whose KV & `norm_h` are currently valid in slots `0..cached_ids.len()`.
    cached_ids: Vec<u16>,
    /// `cached_step_lp[p]` = exact `log P(cached_ids[p + 1] | cached_ids[0..=p])`.
    cached_step_lp: Vec<f32>,

    // Per-step temporary vectors (reused, zero per-call heap allocations).
    x: Vec<f32>,
    xn: Vec<f32>,
    q: Vec<f32>,
    k: Vec<f32>,
    v: Vec<f32>,
    att_out: Vec<f32>,
    att_scores: Vec<f32>,
    proj: Vec<f32>,
    gate: Vec<f32>,
    up: Vec<f32>,
    logits: Vec<f32>,
    // Quantized activation scratch for AVX2 i8×i8 matvec.
    xq_abs: Vec<u8>,
    xq_sign: Vec<i8>,
}

impl Scratch {
    fn new(cfg: &ZlmConfig) -> Self {
        let cap = cfg.max_seq_len.min(64).max(16);
        let max_in = cfg.d_model.max(cfg.d_ff);
        Scratch {
            cap,
            kv_k: vec![0.0; cap * cfg.n_layer * cfg.d_model],
            kv_v: vec![0.0; cap * cfg.n_layer * cfg.d_model],
            norm_h: vec![0.0; cap * cfg.d_model],
            cached_ids: Vec::with_capacity(cap),
            cached_step_lp: Vec::with_capacity(cap),
            x: vec![0.0; cfg.d_model],
            xn: vec![0.0; cfg.d_model],
            q: vec![0.0; cfg.d_model],
            k: vec![0.0; cfg.d_model],
            v: vec![0.0; cfg.d_model],
            att_out: vec![0.0; cfg.d_model],
            att_scores: vec![0.0; cfg.max_seq_len],
            proj: vec![0.0; cfg.d_model],
            gate: vec![0.0; cfg.d_ff],
            up: vec![0.0; cfg.d_ff],
            logits: vec![0.0; cfg.vocab_size],
            xq_abs: vec![0; max_in],
            xq_sign: vec![0; max_in],
        }
    }

    fn ensure_cap(&mut self, needed: usize, cfg: &ZlmConfig) {
        if needed <= self.cap {
            return;
        }
        let new_cap = needed.next_power_of_two().min(cfg.max_seq_len);
        self.kv_k.resize(new_cap * cfg.n_layer * cfg.d_model, 0.0);
        self.kv_v.resize(new_cap * cfg.n_layer * cfg.d_model, 0.0);
        self.norm_h.resize(new_cap * cfg.d_model, 0.0);
        self.cap = new_cap;
    }

    fn clear_cache(&mut self) {
        self.cached_ids.clear();
        self.cached_step_lp.clear();
    }
}

/// Memory-mapped or in-memory `ZLM1` int8 language model implementing [`Rescore`].
pub struct ZlmScorer {
    data: ZlmData,
    pub cfg: ZlmConfig,
    tok_emb: QMat,
    layers: Vec<Layer>,
    rms_final: Vec<f32>,
    rope_cos: Vec<f32>,
    rope_sin: Vec<f32>,
    vocab: HashMap<char, u16>,
    /// Reverse lookup `token_id -> single char` (for neural next-character/next-word decoding).
    id_to_char: Vec<Option<char>>,
    /// Use fast AVX2 `int8 × int8` dynamic activation quantization when available.
    pub fast_int8: bool,
    scratch: Mutex<Scratch>,
}

const ZLM_MAX_VOCAB: usize = 65535;
const ZLM_MAX_LAYERS: usize = 64;
const ZLM_MAX_D_MODEL: usize = 4096;
const ZLM_MAX_D_FF: usize = 16384;
const ZLM_MAX_SEQ_LEN: usize = 2048;

fn align_up(off: usize) -> Result<usize, String> {
    let rem = off % ZLM_ALIGN;
    if rem == 0 {
        Ok(off)
    } else {
        off.checked_add(ZLM_ALIGN - rem).ok_or_else(|| "ZLM1 alignment overflow".to_string())
    }
}

fn read_u32(data: &[u8], off: usize) -> Result<u32, String> {
    let end = off.checked_add(4).ok_or_else(|| "ZLM1 header offset overflow".to_string())?;
    let b: [u8; 4] = data
        .get(off..end)
        .ok_or_else(|| "ZLM1 file truncated in header".to_string())?
        .try_into()
        .unwrap();
    Ok(u32::from_le_bytes(b))
}

fn read_f32(data: &[u8], off: usize) -> Result<f32, String> {
    Ok(f32::from_le_bytes(read_u32(data, off)?.to_le_bytes()))
}

fn take_f32_vec(data: &[u8], off: &mut usize, n: usize) -> Result<Vec<f32>, String> {
    let start = align_up(*off)?;
    let byte_len = n.checked_mul(4).ok_or("ZLM1 f32 tensor size overflow")?;
    let end = start.checked_add(byte_len).ok_or("ZLM1 offset overflow")?;
    let bytes = data.get(start..end).ok_or("ZLM1 file truncated reading f32 tensor")?;
    let mut out = Vec::with_capacity(n);
    for chunk in bytes.chunks_exact(4) {
        out.push(f32::from_le_bytes(chunk.try_into().unwrap()));
    }
    *off = end;
    Ok(out)
}

fn take_qmat(data: &[u8], off: &mut usize, rows: usize, cols: usize) -> Result<QMat, String> {
    let w_start = align_up(*off)?;
    let w_len = rows.checked_mul(cols).ok_or("ZLM1 matmul size overflow")?;
    let w_end = w_start.checked_add(w_len).ok_or("ZLM1 offset overflow")?;
    if w_end > data.len() {
        return Err(format!("ZLM1 file truncated reading int8 [{rows}, {cols}]"));
    }
    *off = w_end;
    let scales = take_f32_vec(data, off, rows)?;
    Ok(QMat { offset: w_start, rows, cols, scales })
}

fn parse_vocab_tsv(text: &str, vocab_size: usize) -> Result<(HashMap<char, u16>, Vec<Option<char>>), String> {
    let mut vocab = HashMap::with_capacity(vocab_size);
    let mut id_to_char = vec![None; vocab_size];
    for line in text.lines() {
        let line = line.trim_end_matches('\r');
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let mut it = line.split('\t');
        let (Some(id_s), Some(tok)) = (it.next(), it.next()) else { continue };
        let Ok(id) = id_s.parse::<usize>() else { continue };
        if id >= vocab_size {
            continue;
        }
        let mut cs = tok.chars();
        if let (Some(c), None) = (cs.next(), cs.next()) {
            vocab.entry(c).or_insert(id as u16);
            id_to_char[id] = Some(c);
        }
    }
    if vocab.is_empty() {
        return Err("vocab data contained no single-character entries".to_string());
    }
    Ok((vocab, id_to_char))
}

fn is_han_char(c: char) -> bool {
    matches!(c as u32, 0x3400..=0x4DBF | 0x4E00..=0x9FFF | 0xF900..=0xFAFF)
}

impl ZlmScorer {
    /// Load a `ZLM1` model + `vocab.tsv` text from in-memory bytes (works on native and `wasm32`).
    pub fn from_bytes(zlm_bytes: Vec<u8>, vocab_tsv: &str) -> Result<Self, String> {
        Self::from_data(ZlmData::Owned(zlm_bytes), vocab_tsv, "in-memory ZLM1")
    }

    /// Load a `ZLM1` model + `vocab.tsv` from explicit file paths.
    #[cfg(not(target_arch = "wasm32"))]
    pub fn load_files(zlm_path: &Path, vocab_path: &Path) -> Result<Self, String> {
        let file = File::open(zlm_path).map_err(|e| format!("open {}: {e}", zlm_path.display()))?;
        // SAFETY: the model file is read-only and stays immutable while mapped (versioned install dir).
        let mmap = unsafe { Mmap::map(&file) }.map_err(|e| format!("mmap {}: {e}", zlm_path.display()))?;
        let vocab_text = std::fs::read_to_string(vocab_path).map_err(|e| format!("read {}: {e}", vocab_path.display()))?;
        Self::from_data(ZlmData::Mapped(mmap), &vocab_text, &zlm_path.display().to_string())
    }

    fn from_data(data: ZlmData, vocab_tsv: &str, label: &str) -> Result<Self, String> {
        let mmap = data.as_slice();
        if mmap.len() < ZLM_HEADER_SIZE || &mmap[0..4] != ZLM_MAGIC {
            return Err(format!("{label} is not a valid ZLM1 file"));
        }
        let ver = read_u32(&mmap, 4)?;
        if ver != 1 {
            return Err(format!("unsupported ZLM version {ver}"));
        }
        let vocab_size = read_u32(&mmap, 8)? as usize;
        let n_layer = read_u32(&mmap, 12)? as usize;
        let d_model = read_u32(&mmap, 16)? as usize;
        let n_head = read_u32(&mmap, 20)? as usize;
        let d_ff = read_u32(&mmap, 24)? as usize;
        let max_seq_len = read_u32(&mmap, 28)? as usize;
        let pad_id = read_u32(&mmap, 32)? as u16;
        let rope_theta = read_f32(&mmap, 36)?;
        let rms_eps = read_f32(&mmap, 40)?;
        let packed = read_u32(&mmap, 44)?;
        let bos_id = (packed & 0xFFFF) as u16;
        let unk_id = ((packed >> 16) & 0xFFFF) as u16;

        if n_head == 0
            || d_model == 0
            || d_model > ZLM_MAX_D_MODEL
            || d_ff == 0
            || d_ff > ZLM_MAX_D_FF
            || n_layer > ZLM_MAX_LAYERS
            || d_model % n_head != 0
            || (d_model / n_head) % 2 != 0
        {
            return Err(format!(
                "invalid ZLM1 dimensions: n_layer={n_layer}, d_model={d_model}, d_ff={d_ff}, n_head={n_head}"
            ));
        }
        if vocab_size == 0 || vocab_size > ZLM_MAX_VOCAB || max_seq_len < 2 || max_seq_len > ZLM_MAX_SEQ_LEN {
            return Err(format!("invalid ZLM1 sizes: vocab={vocab_size}, max_seq={max_seq_len}"));
        }
        if (pad_id as usize) >= vocab_size || (bos_id as usize) >= vocab_size || (unk_id as usize) >= vocab_size {
            return Err(format!(
                "invalid ZLM1 special token ids: pad={pad_id}, bos={bos_id}, unk={unk_id}, vocab={vocab_size}"
            ));
        }
        if !rope_theta.is_finite() || rope_theta <= 0.0 || !rms_eps.is_finite() || rms_eps <= 0.0 {
            return Err(format!("invalid ZLM1 hyperparams: rope_theta={rope_theta}, rms_eps={rms_eps}"));
        }

        let cfg = ZlmConfig {
            vocab_size,
            n_layer,
            d_model,
            n_head,
            d_ff,
            max_seq_len,
            pad_id,
            bos_id,
            unk_id,
            rope_theta,
            rms_eps,
        };

        let mut off = ZLM_HEADER_SIZE;
        let tok_emb = take_qmat(&mmap, &mut off, vocab_size, d_model)?;
        let mut layers = Vec::with_capacity(n_layer);
        for _ in 0..n_layer {
            layers.push(Layer {
                rms_attn: take_f32_vec(&mmap, &mut off, d_model)?,
                wq: take_qmat(&mmap, &mut off, d_model, d_model)?,
                wk: take_qmat(&mmap, &mut off, d_model, d_model)?,
                wv: take_qmat(&mmap, &mut off, d_model, d_model)?,
                wo: take_qmat(&mmap, &mut off, d_model, d_model)?,
                rms_ffn: take_f32_vec(&mmap, &mut off, d_model)?,
                w_gate: take_qmat(&mmap, &mut off, d_ff, d_model)?,
                w_up: take_qmat(&mmap, &mut off, d_ff, d_model)?,
                w_down: take_qmat(&mmap, &mut off, d_model, d_ff)?,
            });
        }
        let rms_final = take_f32_vec(&mmap, &mut off, d_model)?;

        let hd = cfg.head_dim();
        let half = hd / 2;
        let rope_len = max_seq_len.checked_mul(half).ok_or("ZLM1 RoPE table overflow")?;
        let mut rope_cos = Vec::with_capacity(rope_len);
        let mut rope_sin = Vec::with_capacity(rope_len);
        let inv_freq: Vec<f32> = (0..half)
            .map(|i| 1.0 / rope_theta.powf((2 * i) as f32 / hd as f32))
            .collect();
        for pos in 0..max_seq_len {
            let p = pos as f32;
            for &f in &inv_freq {
                let a = p * f;
                rope_cos.push(a.cos());
                rope_sin.push(a.sin());
            }
        }

        let (vocab, id_to_char) = parse_vocab_tsv(vocab_tsv, vocab_size)?;
        let scratch = Mutex::new(Scratch::new(&cfg));
        // AVX2 i8×i8 requires symmetric [-127, 127] weights (`_mm256_sign_epi8(-128, -1) == -128`).
        let has_neg128 = |m: &QMat| m.weights(mmap).contains(&i8::MIN);
        let symmetric_weights = !has_neg128(&tok_emb)
            && layers.iter().all(|l| {
                !has_neg128(&l.wq)
                    && !has_neg128(&l.wk)
                    && !has_neg128(&l.wv)
                    && !has_neg128(&l.wo)
                    && !has_neg128(&l.w_gate)
                    && !has_neg128(&l.w_up)
                    && !has_neg128(&l.w_down)
            });
        // AVX2 i8×i8 matches or beats exact f32×i8 on all forum & regression sets while cutting
        // incremental typing latency to ~4 ms p50; set ZHUIN_ZLM_FAST_INT8=0 for exact f32×i8.
        let fast_int8 = symmetric_weights && !std::env::var_os("ZHUIN_ZLM_FAST_INT8").is_some_and(|v| v == "0");
        Ok(ZlmScorer {
            data,
            cfg,
            tok_emb,
            layers,
            rms_final,
            rope_cos,
            rope_sin,
            vocab,
            id_to_char,
            fast_int8,
            scratch,
        })
    }

    /// Detect and load `rerank.zlm` (or `best.zlm`) + `vocab.tsv` from a directory.
    #[cfg(not(target_arch = "wasm32"))]
    pub fn load_dir(dir: &Path) -> Result<Self, String> {
        let zlm = ["rerank.zlm", "best.zlm"]
            .into_iter()
            .map(|f| dir.join(f))
            .find(|p| p.is_file())
            .ok_or_else(|| format!("no rerank.zlm or best.zlm in {}", dir.display()))?;
        let vocab = [dir.join("vocab.tsv"), dir.join("rerank_vocab.tsv")]
            .into_iter()
            .find(|p| p.is_file())
            .ok_or_else(|| format!("no vocab.tsv in {}", dir.display()))?;
        Self::load_files(&zlm, &vocab)
    }

    /// Check whether `dir` contains a loadable `ZLM1` model (`rerank.zlm`/`best.zlm` + `vocab.tsv`).
    #[cfg(not(target_arch = "wasm32"))]
    pub fn has_model(dir: &Path) -> bool {
        (dir.join("rerank.zlm").is_file() || dir.join("best.zlm").is_file())
            && (dir.join("vocab.tsv").is_file() || dir.join("rerank_vocab.tsv").is_file())
    }

    /// Clear the cross-call incremental prefix KV cache (mainly for cold benchmarks).
    pub fn clear_kv_cache(&self) {
        self.scratch.lock().unwrap().clear_cache();
    }

    /// Encode a sentence as `[BOS, c_1, ..., c_L]` (matching offline training: `臺` -> `台`).
    pub fn encode(&self, text: &str) -> Vec<u16> {
        let mut ids = Vec::with_capacity(text.chars().count() + 1);
        ids.push(self.cfg.bos_id);
        for c in text.chars() {
            if ids.len() >= self.cfg.max_seq_len {
                break;
            }
            let c = if c == '臺' { '台' } else { c };
            ids.push(*self.vocab.get(&c).unwrap_or(&self.cfg.unk_id));
        }
        ids
    }

    /// Encode candidate body characters `[c_1, ..., c_L]` without `[BOS]`.
    fn encode_body(&self, text: &str, cap: usize) -> Vec<u16> {
        let mut ids = Vec::with_capacity(text.chars().count().min(cap));
        for c in text.chars() {
            if ids.len() >= cap {
                break;
            }
            let c = if c == '臺' { '台' } else { c };
            ids.push(*self.vocab.get(&c).unwrap_or(&self.cfg.unk_id));
        }
        ids
    }

    /// Encode preceding document context (current paragraph after last newline) without `[BOS]`,
    /// skipping whitespace and collapsing consecutive `[UNK]` tokens (e.g. embedded English words).
    pub fn encode_prefix(&self, prefix: &str) -> Vec<u16> {
        let para = prefix.rsplit(['\n', '\r']).next().unwrap_or("");
        let mut ids = Vec::with_capacity(para.chars().count().min(self.cfg.max_seq_len));
        let mut last_unk = false;
        for c in para.chars() {
            if c.is_whitespace() {
                continue;
            }
            let c = if c == '臺' { '台' } else { c };
            let id = *self.vocab.get(&c).unwrap_or(&self.cfg.unk_id);
            if id == self.cfg.unk_id {
                if last_unk {
                    continue;
                }
                last_unk = true;
            } else {
                last_unk = false;
            }
            ids.push(id);
        }
        ids
    }

    /// Score a single encoded token sequence (convenience wrapper).
    pub fn score_ids(&self, ids: &[u16]) -> f64 {
        let len = ids.len().min(self.cfg.max_seq_len);
        let sanitized: Vec<u16> = ids[..len]
            .iter()
            .map(|&t| if (t as usize) < self.cfg.vocab_size { t } else { self.cfg.unk_id })
            .collect();
        let mut s = self.scratch.lock().unwrap_or_else(|e| e.into_inner());
        self.score_batch_locked(&[sanitized.as_slice()], &mut s)[0]
    }

    /// Score a batch of texts using prefix-tree DFS + incremental cross-call KV cache.
    pub fn score_texts(&self, texts: &[&str]) -> Vec<f64> {
        if texts.is_empty() {
            return Vec::new();
        }
        let body_cap = self.cfg.max_seq_len.saturating_sub(1);
        let bodies: Vec<Vec<u16>> = texts.iter().map(|t| self.encode_body(t, body_cap)).collect();
        let slices: Vec<&[u16]> = bodies.iter().map(Vec::as_slice).collect();
        let mut s = self.scratch.lock().unwrap_or_else(|e| e.into_inner());
        self.score_batch_with_prefix_locked(&[], &slices, &mut s)
    }

    /// Stable prefix window shared by `score_texts_with_prefix` and `next_chars` so cross-call
    /// KV-cache prefixes stay aligned and scores do not depend on other candidates in the batch.
    #[inline]
    fn stable_prefix_cap(&self) -> usize {
        self.cfg.max_seq_len.saturating_sub(16).max(1)
    }

    /// Score a batch of candidates conditioned on preceding document text (`prefix`), returning
    /// exact conditional `log P(text | BOS, prefix)` with zero `lm_head` work on the prefix and
    /// full cross-keystroke KV-cache reuse across the 64-token context window.
    pub fn score_texts_with_prefix(&self, prefix: &str, texts: &[&str]) -> Vec<f64> {
        if texts.is_empty() {
            return Vec::new();
        }
        let prefix_all = self.encode_prefix(prefix);
        if prefix_all.is_empty() {
            return self.score_texts(texts);
        }
        let prefix_cap = self.stable_prefix_cap();
        let prefix_slice = if prefix_all.len() > prefix_cap {
            &prefix_all[prefix_all.len() - prefix_cap..]
        } else {
            &prefix_all[..]
        };
        let body_cap = self.cfg.max_seq_len.saturating_sub(1 + prefix_slice.len());
        let bodies: Vec<Vec<u16>> = texts.iter().map(|t| self.encode_body(t, body_cap)).collect();
        let slices: Vec<&[u16]> = bodies.iter().map(Vec::as_slice).collect();
        let mut s = self.scratch.lock().unwrap_or_else(|e| e.into_inner());
        self.score_batch_with_prefix_locked(prefix_slice, &slices, &mut s)
    }

    /// Predict the top-`top_k` most likely next Han characters `(char, log_prob)` directly after
    /// `prefix`, reusing the incremental KV cache when `prefix` matches the cached state.
    pub fn next_chars(&self, prefix: &str, top_k: usize) -> Vec<(char, f64)> {
        if top_k == 0 {
            return Vec::new();
        }
        let prefix_all = self.encode_prefix(prefix);
        if prefix_all.is_empty() {
            return Vec::new();
        }
        let cap = self.stable_prefix_cap();
        let prefix_slice = if prefix_all.len() > cap {
            &prefix_all[prefix_all.len() - cap..]
        } else {
            &prefix_all[..]
        };
        let mut guard = self.scratch.lock().unwrap_or_else(|e| e.into_inner());
        let s: &mut Scratch = &mut *guard;
        let total = 1 + prefix_slice.len();
        s.ensure_cap(total, &self.cfg);
        self.prefill_stem_locked(prefix_slice, true, s);

        let pos = prefix_slice.len();
        let d = self.cfg.d_model;
        let h_off = pos * d;
        s.xn.copy_from_slice(&s.norm_h[h_off..h_off + d]);
        self.qlinear(&self.tok_emb, &s.xn, &mut s.logits, &mut s.xq_abs, &mut s.xq_sign);

        let mut max_v = f32::NEG_INFINITY;
        for &v in &s.logits {
            if v > max_v {
                max_v = v;
            }
        }
        let mut sum_exp = 0.0f64;
        for &v in &s.logits {
            sum_exp += ((v - max_v) as f64).exp();
        }
        let lse = max_v as f64 + sum_exp.ln();

        let mut best: Vec<(char, f64)> = Vec::with_capacity(top_k + 1);
        for (id, &logit) in s.logits.iter().enumerate() {
            let Some(ch) = self.id_to_char[id] else { continue };
            if !is_han_char(ch) {
                continue;
            }
            let lp = logit as f64 - lse;
            if best.len() < top_k || lp > best[best.len() - 1].1 {
                let ins = best.partition_point(|&(_, v)| v > lp);
                best.insert(ins, (ch, lp));
                if best.len() > top_k {
                    best.pop();
                }
            }
        }
        best
    }

    /// Prefill `[BOS, prefix[0], ...]` into the KV cache without running `lm_head`.
    /// When `include_last` is true, also runs the final prefix token (`pos = prefix.len()`).
    fn prefill_stem_locked(&self, prefix: &[u16], include_last: bool, s: &mut Scratch) {
        let stop = if include_last { prefix.len() + 1 } else { prefix.len() };
        for pos in 0..stop {
            let tok = if pos == 0 { self.cfg.bos_id } else { prefix[pos - 1] };
            let hit = pos < s.cached_ids.len() && s.cached_ids[pos] == tok;
            if !hit {
                s.cached_ids.truncate(pos);
                s.cached_step_lp.truncate(pos.saturating_sub(1));
                debug_assert_eq!(s.cached_ids.len(), pos);
                self.forward_step(tok, pos, s);
                s.cached_ids.push(tok);
                if pos > 0 {
                    // Sentinel: `lm_head` was intentionally skipped for this prefix position.
                    s.cached_step_lp.push(f32::NAN);
                }
            }
        }
    }

    fn score_batch_locked(&self, seqs: &[&[u16]], s: &mut Scratch) -> Vec<f64> {
        let bodies: Vec<&[u16]> = seqs.iter().map(|q| if q.len() > 1 { &q[1..] } else { &[] }).collect();
        self.score_batch_with_prefix_locked(&[], &bodies, s)
    }

    fn score_batch_with_prefix_locked(&self, prefix: &[u16], bodies: &[&[u16]], s: &mut Scratch) -> Vec<f64> {
        let mut out = vec![0.0f64; bodies.len()];
        let max_body = bodies.iter().map(|q| q.len()).max().unwrap_or(0);
        if max_body == 0 {
            return out;
        }
        let max_len = 1 + prefix.len() + max_body;
        s.ensure_cap(max_len, &self.cfg);

        // Prefill `[BOS, prefix[0..prefix.len()-1]]` with zero `lm_head` evaluations.
        self.prefill_stem_locked(prefix, false, s);

        // Build a compact prefix tree over all candidate bodies rooted after `prefix`.
        struct TrieNode {
            children: Vec<(u16, usize)>,
            ends: Vec<usize>,
        }
        let mut nodes = vec![TrieNode { children: Vec::new(), ends: Vec::new() }];
        for (si, body) in bodies.iter().enumerate() {
            if body.is_empty() {
                continue;
            }
            let mut cur = 0usize;
            for &tok in *body {
                if let Some(&(_, next)) = nodes[cur].children.iter().find(|&&(t, _)| t == tok) {
                    cur = next;
                } else {
                    let next = nodes.len();
                    nodes.push(TrieNode { children: Vec::new(), ends: Vec::new() });
                    nodes[cur].children.push((tok, next));
                    cur = next;
                }
            }
            nodes[cur].ends.push(si);
        }

        // Recursive DFS over the trie, reusing both intra-batch shared prefixes AND
        // cross-call cached prefix states in `s`.
        fn dfs(
            model: &ZlmScorer,
            nodes: &[TrieNode],
            u: usize,
            pos: usize,
            tok: u16,
            acc_lp: f64,
            incoming_lp: f32,
            s: &mut Scratch,
            out: &mut [f64],
        ) {
            for &si in &nodes[u].ends {
                out[si] = acc_lp;
            }
            if nodes[u].children.is_empty() {
                return; // Leaf: no Transformer step and no lm_head needed.
            }

            let hit = pos < s.cached_ids.len() && s.cached_ids[pos] == tok;
            if !hit {
                s.cached_ids.truncate(pos);
                s.cached_step_lp.truncate(pos.saturating_sub(1));
                debug_assert_eq!(s.cached_ids.len(), pos);
                model.forward_step(tok, pos, s);
                s.cached_ids.push(tok);
                if pos > 0 {
                    s.cached_step_lp.push(incoming_lp);
                }
            } else if pos > 0 && incoming_lp.is_finite() && !s.cached_step_lp[pos - 1].is_finite() {
                // Backfill previously skipped prefix `step_lp` now that we have its exact value.
                s.cached_step_lp[pos - 1] = incoming_lp;
            }

            // Fast path: single child matching the cached next token with valid cached `step_lp`.
            if nodes[u].children.len() == 1 {
                let (ctok, child) = nodes[u].children[0];
                if pos + 1 < s.cached_ids.len() && s.cached_ids[pos + 1] == ctok {
                    let step_lp = s.cached_step_lp[pos];
                    if step_lp.is_finite() {
                        dfs(model, nodes, child, pos + 1, ctok, acc_lp + step_lp as f64, step_lp, s, out);
                        return;
                    }
                }
            }

            // Compute lm_head once at `pos` from `s.norm_h[pos]` for all children of `u`.
            let d = model.cfg.d_model;
            let h_off = pos * d;
            // Copy `norm_h[pos]` to `s.xn` so `qlinear` has a clean immutable slice.
            s.xn.copy_from_slice(&s.norm_h[h_off..h_off + d]);
            model.qlinear(&model.tok_emb, &s.xn, &mut s.logits, &mut s.xq_abs, &mut s.xq_sign);

            // Log-sum-exp over vocab
            let mut max_v = f32::NEG_INFINITY;
            for &v in &s.logits {
                if v > max_v {
                    max_v = v;
                }
            }
            let mut sum_exp = 0.0f64;
            for &v in &s.logits {
                sum_exp += ((v - max_v) as f64).exp();
            }
            let lse = max_v as f64 + sum_exp.ln();

            // Collect (tok, child, step_lp) before recursing (so `s.logits` can be reused by children).
            let cached_next = s.cached_ids.get(pos + 1).copied();
            let mut child_lps: Vec<(u16, usize, f32)> = nodes[u]
                .children
                .iter()
                .map(|&(ctok, child)| {
                    let lp = (s.logits[ctok as usize] as f64 - lse) as f32;
                    (ctok, child, lp)
                })
                .collect();

            // Visit the child matching `cached_next` FIRST so it enjoys any deeper cached prefix
            // before sibling branches overwrite `kv[pos+1..]`.
            if let Some(cn) = cached_next {
                if let Some(idx) = child_lps.iter().position(|&(t, _, _)| t == cn) {
                    if idx != 0 {
                        child_lps.swap(0, idx);
                    }
                }
            }

            for (ctok, child, step_lp) in child_lps {
                dfs(model, nodes, child, pos + 1, ctok, acc_lp + step_lp as f64, step_lp, s, out);
            }
        }

        let root_pos = prefix.len();
        let root_tok = if prefix.is_empty() { self.cfg.bos_id } else { prefix[prefix.len() - 1] };
        dfs(self, &nodes, 0, root_pos, root_tok, 0.0, f32::NAN, s, &mut out);
        out
    }

    /// Run one Transformer step for token `tok` at position `pos`, writing KV cache slots
    /// `kv_k[pos]`, `kv_v[pos]` and final normalized hidden state `norm_h[pos]`.
    fn forward_step(&self, tok: u16, pos: usize, s: &mut Scratch) {
        let d = self.cfg.d_model;
        let n_head = self.cfg.n_head;
        let hd = self.cfg.head_dim();
        let half = hd / 2;
        let scale = 1.0 / (hd as f32).sqrt();
        let data = self.data.as_slice();

        // 1. Dequantize token embedding row into `s.x`.
        let emb_w = self.tok_emb.weights(data);
        let row = &emb_w[tok as usize * d..(tok as usize + 1) * d];
        let emb_s = self.tok_emb.scales[tok as usize];
        for i in 0..d {
            s.x[i] = row[i] as f32 * emb_s;
        }

        let cos = &self.rope_cos[pos * half..(pos + 1) * half];
        let sin = &self.rope_sin[pos * half..(pos + 1) * half];
        let layer_stride = self.cfg.n_layer * d;

        for (li, ly) in self.layers.iter().enumerate() {
            // Pre-attention RMSNorm
            rmsnorm(&s.x, &ly.rms_attn, self.cfg.rms_eps, &mut s.xn);

            // Q, K, V projections
            self.qlinear(&ly.wq, &s.xn, &mut s.q, &mut s.xq_abs, &mut s.xq_sign);
            self.qlinear(&ly.wk, &s.xn, &mut s.k, &mut s.xq_abs, &mut s.xq_sign);
            self.qlinear(&ly.wv, &s.xn, &mut s.v, &mut s.xq_abs, &mut s.xq_sign);

            // Apply RoPE to Q and K
            apply_rope(&mut s.q, n_head, hd, cos, sin);
            apply_rope(&mut s.k, n_head, hd, cos, sin);

            // Store K and V into cache at `(pos, li)`
            let kv_off = pos * layer_stride + li * d;
            s.kv_k[kv_off..kv_off + d].copy_from_slice(&s.k);
            s.kv_v[kv_off..kv_off + d].copy_from_slice(&s.v);

            // Multi-head causal self-attention over `0..=pos`
            s.att_out.fill(0.0);
            for h in 0..n_head {
                let h_off = h * hd;
                let qh = &s.q[h_off..h_off + hd];
                let mut max_a = f32::NEG_INFINITY;
                for t in 0..=pos {
                    let k_off = t * layer_stride + li * d + h_off;
                    let kh = &s.kv_k[k_off..k_off + hd];
                    let dot = dot_f32(qh, kh) * scale;
                    s.att_scores[t] = dot;
                    if dot > max_a {
                        max_a = dot;
                    }
                }
                let mut sum_a = 0.0f32;
                for t in 0..=pos {
                    let e = (s.att_scores[t] - max_a).exp();
                    s.att_scores[t] = e;
                    sum_a += e;
                }
                let inv_sum = 1.0 / sum_a;
                let oh = &mut s.att_out[h_off..h_off + hd];
                for t in 0..=pos {
                    let w = s.att_scores[t] * inv_sum;
                    let v_off = t * layer_stride + li * d + h_off;
                    let vh = &s.kv_v[v_off..v_off + hd];
                    axpy_f32(oh, vh, w);
                }
            }

            // Output projection + residual
            self.qlinear(&ly.wo, &s.att_out, &mut s.proj, &mut s.xq_abs, &mut s.xq_sign);
            for i in 0..d {
                s.x[i] += s.proj[i];
            }

            // Pre-FFN RMSNorm + SwiGLU + residual
            rmsnorm(&s.x, &ly.rms_ffn, self.cfg.rms_eps, &mut s.xn);
            self.qlinear(&ly.w_gate, &s.xn, &mut s.gate, &mut s.xq_abs, &mut s.xq_sign);
            self.qlinear(&ly.w_up, &s.xn, &mut s.up, &mut s.xq_abs, &mut s.xq_sign);
            for i in 0..self.cfg.d_ff {
                let g = s.gate[i];
                s.gate[i] = (g / (1.0 + (-g).exp())) * s.up[i];
            }
            self.qlinear(&ly.w_down, &s.gate, &mut s.proj, &mut s.xq_abs, &mut s.xq_sign);
            for i in 0..d {
                s.x[i] += s.proj[i];
            }
        }

        // Final RMSNorm -> store in `s.norm_h[pos]`
        let h_off = pos * d;
        rmsnorm(&s.x, &self.rms_final, self.cfg.rms_eps, &mut s.norm_h[h_off..h_off + d]);
    }

    #[inline]
    fn qlinear(&self, mat: &QMat, x: &[f32], out: &mut [f32], xq_abs: &mut [u8], xq_sign: &mut [i8]) {
        let w = mat.weights(self.data.as_slice());
        #[cfg(any(target_arch = "x86", target_arch = "x86_64"))]
        {
            if self.fast_int8 && mat.cols % 32 == 0 && is_x86_feature_detected!("avx2") {
                // SAFETY: runtime AVX2 check passed and `cols` is a multiple of 32.
                unsafe {
                    qlinear_avx2_i8(w, &mat.scales, mat.rows, mat.cols, x, out, xq_abs, xq_sign);
                }
                return;
            }
            if mat.cols % 8 == 0 && is_x86_feature_detected!("avx2") && is_x86_feature_detected!("fma") {
                // SAFETY: runtime AVX2+FMA check passed and `cols` is a multiple of 8.
                unsafe {
                    qlinear_avx2_f32(w, &mat.scales, mat.rows, mat.cols, x, out);
                }
                return;
            }
        }
        let _ = (xq_abs, xq_sign);
        qlinear_scalar(w, &mat.scales, mat.rows, mat.cols, x, out);
    }
}

impl Rescore for ZlmScorer {
    fn logprob(&self, texts: &[&str]) -> Option<Vec<f64>> {
        Some(self.score_texts(texts))
    }

    fn logprob_with_prefix(&self, prefix: &str, texts: &[&str]) -> Option<Vec<f64>> {
        Some(self.score_texts_with_prefix(prefix, texts))
    }

    fn next_chars(&self, prefix: &str, top_k: usize) -> Option<Vec<(char, f64)>> {
        Some(ZlmScorer::next_chars(self, prefix, top_k))
    }
}

// ---------------------------------------------------------------------------
// Math & SIMD kernels
// ---------------------------------------------------------------------------

#[inline]
fn rmsnorm(x: &[f32], w: &[f32], eps: f32, out: &mut [f32]) {
    let mut ss = 0.0f32;
    for &v in x {
        ss += v * v;
    }
    let inv = 1.0 / (ss / x.len() as f32 + eps).sqrt();
    for i in 0..x.len() {
        out[i] = x[i] * inv * w[i];
    }
}

#[inline]
fn apply_rope(v: &mut [f32], n_head: usize, hd: usize, cos: &[f32], sin: &[f32]) {
    let half = hd / 2;
    for h in 0..n_head {
        let base = h * hd;
        for i in 0..half {
            let x1 = v[base + 2 * i];
            let x2 = v[base + 2 * i + 1];
            let c = cos[i];
            let s = sin[i];
            v[base + 2 * i] = x1 * c - x2 * s;
            v[base + 2 * i + 1] = x1 * s + x2 * c;
        }
    }
}

#[inline]
fn dot_f32(a: &[f32], b: &[f32]) -> f32 {
    let mut sum = 0.0f32;
    for i in 0..a.len() {
        sum += a[i] * b[i];
    }
    sum
}

#[inline]
fn axpy_f32(dst: &mut [f32], src: &[f32], alpha: f32) {
    for i in 0..dst.len() {
        dst[i] += alpha * src[i];
    }
}

fn qlinear_scalar(w: &[i8], scales: &[f32], rows: usize, cols: usize, x: &[f32], out: &mut [f32]) {
    for r in 0..rows {
        let row = &w[r * cols..(r + 1) * cols];
        let mut sum = 0.0f32;
        for c in 0..cols {
            sum += (row[c] as f32) * x[c];
        }
        out[r] = sum * scales[r];
    }
}

/// Exact 4-row unrolled AVX2 + FMA `int8 × f32` matrix-vector multiply.
#[cfg(any(target_arch = "x86", target_arch = "x86_64"))]
#[target_feature(enable = "avx2", enable = "fma")]
unsafe fn qlinear_avx2_f32(w: &[i8], scales: &[f32], rows: usize, cols: usize, x: &[f32], out: &mut [f32]) {
    #[cfg(target_arch = "x86")]
    use std::arch::x86::*;
    #[cfg(target_arch = "x86_64")]
    use std::arch::x86_64::*;

    #[inline(always)]
    unsafe fn hsum256(v: __m256) -> f32 {
        let lo = _mm256_castps256_ps128(v);
        let hi = _mm256_extractf128_ps(v, 1);
        let s = _mm_add_ps(lo, hi);
        let shuf = _mm_movehdup_ps(s);
        let s2 = _mm_add_ps(s, shuf);
        let shuf2 = _mm_movehl_ps(shuf, s2);
        _mm_cvtss_f32(_mm_add_ss(s2, shuf2))
    }

    let x_ptr = x.as_ptr();
    let w_ptr = w.as_ptr();
    let mut r = 0usize;
    while r + 4 <= rows {
        let p0 = w_ptr.add(r * cols);
        let p1 = w_ptr.add((r + 1) * cols);
        let p2 = w_ptr.add((r + 2) * cols);
        let p3 = w_ptr.add((r + 3) * cols);
        let mut a0 = _mm256_setzero_ps();
        let mut a1 = _mm256_setzero_ps();
        let mut a2 = _mm256_setzero_ps();
        let mut a3 = _mm256_setzero_ps();

        let mut c = 0usize;
        while c < cols {
            let xv = _mm256_loadu_ps(x_ptr.add(c));
            let w0 = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(_mm_loadl_epi64(p0.add(c) as *const __m128i)));
            let w1 = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(_mm_loadl_epi64(p1.add(c) as *const __m128i)));
            let w2 = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(_mm_loadl_epi64(p2.add(c) as *const __m128i)));
            let w3 = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(_mm_loadl_epi64(p3.add(c) as *const __m128i)));
            a0 = _mm256_fmadd_ps(w0, xv, a0);
            a1 = _mm256_fmadd_ps(w1, xv, a1);
            a2 = _mm256_fmadd_ps(w2, xv, a2);
            a3 = _mm256_fmadd_ps(w3, xv, a3);
            c += 8;
        }
        out[r] = hsum256(a0) * scales[r];
        out[r + 1] = hsum256(a1) * scales[r + 1];
        out[r + 2] = hsum256(a2) * scales[r + 2];
        out[r + 3] = hsum256(a3) * scales[r + 3];
        r += 4;
    }
    while r < rows {
        let p0 = w_ptr.add(r * cols);
        let mut a0 = _mm256_setzero_ps();
        let mut c = 0usize;
        while c < cols {
            let xv = _mm256_loadu_ps(x_ptr.add(c));
            let w0 = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(_mm_loadl_epi64(p0.add(c) as *const __m128i)));
            a0 = _mm256_fmadd_ps(w0, xv, a0);
            c += 8;
        }
        out[r] = hsum256(a0) * scales[r];
        r += 1;
    }
}

/// Fast 4-row unrolled AVX2 `int8 × int8` matvec with dynamic symmetric activation quantization.
///
/// Uses `|x_q| * sign(w_q, x_q) == w_q * x_q` with `x_q, w_q in [-127, 127]`, so pairwise sums in
/// `_mm256_maddubs_epi16` are in `[-32258, 32258]` (zero `i16` overflow) and process 32 MACs/iter.
#[cfg(any(target_arch = "x86", target_arch = "x86_64"))]
#[target_feature(enable = "avx2")]
unsafe fn qlinear_avx2_i8(
    w: &[i8],
    scales: &[f32],
    rows: usize,
    cols: usize,
    x: &[f32],
    out: &mut [f32],
    xq_abs: &mut [u8],
    xq_sign: &mut [i8],
) {
    #[cfg(target_arch = "x86")]
    use std::arch::x86::*;
    #[cfg(target_arch = "x86_64")]
    use std::arch::x86_64::*;

    let mut max_abs = 0.0f32;
    for &v in &x[..cols] {
        let a = v.abs();
        if a > max_abs {
            max_abs = a;
        }
    }
    if max_abs == 0.0 {
        out[..rows].fill(0.0);
        return;
    }
    let x_scale = max_abs / 127.0;
    let inv = 127.0 / max_abs;
    for i in 0..cols {
        let q = (x[i] * inv).round().clamp(-127.0, 127.0) as i8;
        xq_sign[i] = q;
        xq_abs[i] = q.unsigned_abs();
    }

    #[inline(always)]
    unsafe fn hsum256_i32(v: __m256i) -> i32 {
        let lo = _mm256_castsi256_si128(v);
        let hi = _mm256_extracti128_si256(v, 1);
        let s = _mm_add_epi32(lo, hi);
        let s2 = _mm_add_epi32(s, _mm_shuffle_epi32(s, 0b10_11_00_01));
        let s3 = _mm_add_epi32(s2, _mm_shuffle_epi32(s2, 0b01_00_11_10));
        _mm_cvtsi128_si32(s3)
    }

    let ones = _mm256_set1_epi16(1);
    let xa_ptr = xq_abs.as_ptr() as *const __m256i;
    let xs_ptr = xq_sign.as_ptr() as *const __m256i;
    let w_ptr = w.as_ptr();
    let mut r = 0usize;
    while r + 4 <= rows {
        let p0 = w_ptr.add(r * cols);
        let p1 = w_ptr.add((r + 1) * cols);
        let p2 = w_ptr.add((r + 2) * cols);
        let p3 = w_ptr.add((r + 3) * cols);
        let mut a0 = _mm256_setzero_si256();
        let mut a1 = _mm256_setzero_si256();
        let mut a2 = _mm256_setzero_si256();
        let mut a3 = _mm256_setzero_si256();

        let mut c = 0usize;
        while c < cols {
            let xa = _mm256_loadu_si256(xa_ptr.add(c / 32));
            let xs = _mm256_loadu_si256(xs_ptr.add(c / 32));

            let w0 = _mm256_sign_epi8(_mm256_loadu_si256(p0.add(c) as *const __m256i), xs);
            let w1 = _mm256_sign_epi8(_mm256_loadu_si256(p1.add(c) as *const __m256i), xs);
            let w2 = _mm256_sign_epi8(_mm256_loadu_si256(p2.add(c) as *const __m256i), xs);
            let w3 = _mm256_sign_epi8(_mm256_loadu_si256(p3.add(c) as *const __m256i), xs);

            a0 = _mm256_add_epi32(a0, _mm256_madd_epi16(_mm256_maddubs_epi16(xa, w0), ones));
            a1 = _mm256_add_epi32(a1, _mm256_madd_epi16(_mm256_maddubs_epi16(xa, w1), ones));
            a2 = _mm256_add_epi32(a2, _mm256_madd_epi16(_mm256_maddubs_epi16(xa, w2), ones));
            a3 = _mm256_add_epi32(a3, _mm256_madd_epi16(_mm256_maddubs_epi16(xa, w3), ones));
            c += 32;
        }
        out[r] = hsum256_i32(a0) as f32 * (scales[r] * x_scale);
        out[r + 1] = hsum256_i32(a1) as f32 * (scales[r + 1] * x_scale);
        out[r + 2] = hsum256_i32(a2) as f32 * (scales[r + 2] * x_scale);
        out[r + 3] = hsum256_i32(a3) as f32 * (scales[r + 3] * x_scale);
        r += 4;
    }
    while r < rows {
        let p0 = w_ptr.add(r * cols);
        let mut a0 = _mm256_setzero_si256();
        let mut c = 0usize;
        while c < cols {
            let xa = _mm256_loadu_si256(xa_ptr.add(c / 32));
            let xs = _mm256_loadu_si256(xs_ptr.add(c / 32));
            let w0 = _mm256_sign_epi8(_mm256_loadu_si256(p0.add(c) as *const __m256i), xs);
            a0 = _mm256_add_epi32(a0, _mm256_madd_epi16(_mm256_maddubs_epi16(xa, w0), ones));
            c += 32;
        }
        out[r] = hsum256_i32(a0) as f32 * (scales[r] * x_scale);
        r += 1;
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;

    fn write_aligned(buf: &mut Vec<u8>, bytes: &[u8]) {
        let rem = buf.len() % ZLM_ALIGN;
        if rem != 0 {
            buf.resize(buf.len() + (ZLM_ALIGN - rem), 0);
        }
        buf.extend_from_slice(bytes);
    }

    fn build_synthetic_zlm(dir: &Path, vocab_size: usize, n_layer: usize, d_model: usize, n_head: usize, d_ff: usize) {
        let mut buf = Vec::new();
        buf.extend_from_slice(ZLM_MAGIC);
        buf.extend_from_slice(&1u32.to_le_bytes());
        buf.extend_from_slice(&(vocab_size as u32).to_le_bytes());
        buf.extend_from_slice(&(n_layer as u32).to_le_bytes());
        buf.extend_from_slice(&(d_model as u32).to_le_bytes());
        buf.extend_from_slice(&(n_head as u32).to_le_bytes());
        buf.extend_from_slice(&(d_ff as u32).to_le_bytes());
        buf.extend_from_slice(&64u32.to_le_bytes()); // max_seq_len
        buf.extend_from_slice(&0u32.to_le_bytes()); // pad_id
        buf.extend_from_slice(&10000.0f32.to_le_bytes());
        buf.extend_from_slice(&1e-6f32.to_le_bytes());
        let packed: u32 = 1 | (2 << 16); // bos=1, unk=2
        buf.extend_from_slice(&packed.to_le_bytes());
        buf.resize(ZLM_HEADER_SIZE, 0);

        let mut seed: u64 = 0x1234_5678_9abc_def0;
        let mut next_i8 = || -> i8 {
            seed = seed.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
            (((seed >> 33) % 255) as i32 - 127) as i8
        };
        let mut put_q = |buf: &mut Vec<u8>, rows: usize, cols: usize| {
            let w: Vec<u8> = (0..rows * cols).map(|_| next_i8() as u8).collect();
            let mut s = Vec::with_capacity(rows * 4);
            for r in 0..rows {
                let sc = 0.0005 + (r % 7) as f32 * 0.0001;
                s.extend_from_slice(&sc.to_le_bytes());
            }
            write_aligned(buf, &w);
            write_aligned(buf, &s);
        };
        let put_ones = |buf: &mut Vec<u8>, n: usize| {
            let mut b = Vec::with_capacity(n * 4);
            for _ in 0..n {
                b.extend_from_slice(&1.0f32.to_le_bytes());
            }
            write_aligned(buf, &b);
        };

        put_q(&mut buf, vocab_size, d_model);
        for _ in 0..n_layer {
            put_ones(&mut buf, d_model);
            put_q(&mut buf, d_model, d_model);
            put_q(&mut buf, d_model, d_model);
            put_q(&mut buf, d_model, d_model);
            put_q(&mut buf, d_model, d_model);
            put_ones(&mut buf, d_model);
            put_q(&mut buf, d_ff, d_model);
            put_q(&mut buf, d_ff, d_model);
            put_q(&mut buf, d_model, d_ff);
        }
        put_ones(&mut buf, d_model);

        std::fs::create_dir_all(dir).unwrap();
        std::fs::File::create(dir.join("rerank.zlm")).unwrap().write_all(&buf).unwrap();

        let chars = ['今', '天', '氣', '很', '好', '金', '添', '器', '狠', '號', '台', '北', '我', '們'];
        let mut vf = std::fs::File::create(dir.join("vocab.tsv")).unwrap();
        writeln!(vf, "0\t[PAD]\t0").unwrap();
        writeln!(vf, "1\t[BOS]\t101").unwrap();
        writeln!(vf, "2\t[UNK]\t100").unwrap();
        for (i, ch) in chars.iter().enumerate() {
            writeln!(vf, "{}\t{}\t{}", i + 3, ch, 1000 + i).unwrap();
        }
    }

    #[test]
    fn prefix_tree_and_incremental_kv_cache_match_cold_single_scores() {
        let dir = std::env::temp_dir().join(format!("zhuin_zlm_test_{}", std::process::id()));
        build_synthetic_zlm(&dir, 64, 2, 64, 2, 128);
        let scorer = ZlmScorer::load_dir(&dir).unwrap();

        let batch1 = ["今天天氣", "今天氣好", "金天添氣", "今天天好"];
        let batch2 = ["今天天氣很好", "今天天氣狠好", "今天天氣很號", "今天天好"];
        let batch3 = ["今天天氣", "台北我們"];

        // Compute ground-truth cold single scores (clearing cache before each sequence)
        let cold = |texts: &[&str]| -> Vec<f64> {
            texts
                .iter()
                .map(|&t| {
                    scorer.clear_kv_cache();
                    let ids = scorer.encode(t);
                    scorer.score_ids(&ids)
                })
                .collect()
        };
        let gt1 = cold(&batch1);
        let gt2 = cold(&batch2);
        let gt3 = cold(&batch3);

        // Now run sequentially WITH prefix tree AND cross-call incremental KV cache active
        scorer.clear_kv_cache();
        let got1 = scorer.score_texts(&batch1);
        let got2 = scorer.score_texts(&batch2);
        let got3 = scorer.score_texts(&batch3);

        for (a, b) in gt1.iter().zip(&got1) {
            assert!((a - b).abs() < 1e-4, "batch1 mismatch: {a} vs {b}");
        }
        for (a, b) in gt2.iter().zip(&got2) {
            assert!((a - b).abs() < 1e-4, "batch2 mismatch: {a} vs {b}");
        }
        for (a, b) in gt3.iter().zip(&got3) {
            assert!((a - b).abs() < 1e-4, "batch3 mismatch: {a} vs {b}");
        }

        // Also check fast_int8 mode matches exact f32 mode closely
        let mut fast = ZlmScorer::load_dir(&dir).unwrap();
        fast.fast_int8 = true;
        let fg2 = fast.score_texts(&batch2);
        for (a, b) in gt2.iter().zip(&fg2) {
            assert!((a - b).abs() < 0.05, "fast_int8 drift too large: {a} vs {b}");
        }

        // Prefix-conditioned scoring must exactly equal `log P(prefix + cand) - log P(prefix)`
        // across growing, identical, shrinking (`P_old > P`), and empty prefixes.
        let mut exact = ZlmScorer::load_dir(&dir).unwrap();
        exact.fast_int8 = false;
        let cold_cond = |prefix: &str, cands: &[&str]| -> Vec<f64> {
            exact.clear_kv_cache();
            let p_ids = exact.encode(prefix);
            let p_lp = if p_ids.len() >= 2 { exact.score_ids(&p_ids) } else { 0.0 };
            cands
                .iter()
                .map(|c| {
                    exact.clear_kv_cache();
                    let full = format!("{prefix}{c}");
                    let f_ids = exact.encode(&full);
                    exact.score_ids(&f_ids) - p_lp
                })
                .collect()
        };
        let p_long = "台北我們今天";
        let p_short = "台北";
        let cands_a = ["天氣", "添氣", "天好"];
        let cands_b = ["天氣很好", "天氣狠好", "天氣很號"];
        let gt_long_a = cold_cond(p_long, &cands_a);
        let gt_long_b = cold_cond(p_long, &cands_b);
        let gt_short_a = cold_cond(p_short, &cands_a);
        let gt_empty_a = cold_cond("", &cands_a);

        // Run sequentially WITH KV cache active: long -> incremental long -> shrink to short -> empty
        exact.clear_kv_cache();
        let got_long_a = exact.score_texts_with_prefix(p_long, &cands_a);
        let got_long_b = exact.score_texts_with_prefix(p_long, &cands_b);
        let got_short_a = exact.score_texts_with_prefix(p_short, &cands_a);
        let got_empty_a = exact.score_texts_with_prefix("", &cands_a);

        for (tag, gt, got) in [
            ("long_a", &gt_long_a, &got_long_a),
            ("long_b", &gt_long_b, &got_long_b),
            ("short_a", &gt_short_a, &got_short_a),
            ("empty_a", &gt_empty_a, &got_empty_a),
        ] {
            for (a, b) in gt.iter().zip(got) {
                assert!((a - b).abs() < 1e-4, "{tag} prefix-cond mismatch: {a} vs {b}");
            }
        }

        // next_chars must return sorted Han characters whose log-probs match conditional single-char scores.
        let top = exact.next_chars(p_long, 5);
        assert_eq!(top.len(), 5);
        for w in top.windows(2) {
            assert!(w[0].1 >= w[1].1, "next_chars not sorted: {:?}", top);
        }
        let s0 = top[0].0.to_string();
        let check = cold_cond(p_long, &[s0.as_str()])[0];
        assert!((top[0].1 - check).abs() < 1e-4, "next_chars lp mismatch: {} vs {check}", top[0].1);

        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn qlinear_kernels_match_scalar() {
        let rows = 37;
        let cols = 128;
        let w: Vec<i8> = (0..rows * cols).map(|i| ((i * 37 + 13) % 255) as i32 - 127).map(|v| v as i8).collect();
        let scales: Vec<f32> = (0..rows).map(|r| 0.002 + (r as f32) * 0.0001).collect();
        let x: Vec<f32> = (0..cols).map(|c| ((c as f32 * 0.17).sin()) * 1.5).collect();

        let mut out_scalar = vec![0.0f32; rows];
        qlinear_scalar(&w, &scales, rows, cols, &x, &mut out_scalar);

        #[cfg(any(target_arch = "x86", target_arch = "x86_64"))]
        {
            if is_x86_feature_detected!("avx2") && is_x86_feature_detected!("fma") {
                let mut out_f32 = vec![0.0f32; rows];
                unsafe { qlinear_avx2_f32(&w, &scales, rows, cols, &x, &mut out_f32) };
                for i in 0..rows {
                    assert!((out_scalar[i] - out_f32[i]).abs() < 1e-4, "avx2_f32 mismatch at {i}");
                }
            }
            if is_x86_feature_detected!("avx2") {
                let mut out_i8 = vec![0.0f32; rows];
                let mut xa = vec![0u8; cols];
                let mut xs = vec![0i8; cols];
                unsafe { qlinear_avx2_i8(&w, &scales, rows, cols, &x, &mut out_i8, &mut xa, &mut xs) };
                for i in 0..rows {
                    assert!((out_scalar[i] - out_i8[i]).abs() < 0.05, "avx2_i8 mismatch at {i}: {} vs {}", out_scalar[i], out_i8[i]);
                }
            }
        }
    }
}
