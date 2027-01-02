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

/// Time and step counters for profiling (`--features zlm-profile`); compiled out otherwise.
#[cfg(feature = "zlm-profile")]
pub mod prof {
    use std::sync::atomic::{AtomicU64, Ordering::Relaxed};
    /// calls, candidates, prefill steps, candidate steps, lm_head rows, total ns, prefill ns,
    /// candidate-step ns, lm_head ns, attention ns, batched depth levels, matrix-product ns
    pub static C: [AtomicU64; 12] = [const { AtomicU64::new(0) }; 12];
    pub fn add(i: usize, v: u64) {
        C[i].fetch_add(v, Relaxed);
    }
    pub fn take() -> [u64; 12] {
        std::array::from_fn(|i| C[i].swap(0, Relaxed))
    }
}
macro_rules! prof_time {
    ($i:expr, $e:expr) => {{
        #[cfg(feature = "zlm-profile")]
        let t0 = std::time::Instant::now();
        let r = $e;
        #[cfg(feature = "zlm-profile")]
        prof::add($i, t0.elapsed().as_nanos() as u64);
        r
    }};
}
macro_rules! prof_add {
    ($i:expr, $v:expr) => {
        #[cfg(feature = "zlm-profile")]
        prof::add($i, $v as u64);
    };
}

/// Small fixed thread pool for splitting one matrix-vector product's rows across cores.
///
/// Every row is computed by the same kernel with the same quantized input whichever thread runs
/// it, so results are bit-identical to the single-threaded path. Workers spin briefly between
/// jobs (a keystroke issues hundreds back to back) and then sleep on a condition variable, so an
/// idle input method costs no CPU. The pool is joined when the scorer is dropped.
#[cfg(not(target_arch = "wasm32"))]
mod pool {
    use std::cell::UnsafeCell;
    use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering::*};
    use std::sync::{Arc, Condvar, Mutex};
    use std::thread::JoinHandle;
    use std::time::{Duration, Instant};

    type Job = *const (dyn Fn(usize) + Sync + 'static);

    struct Shared {
        gen: AtomicU64,
        done: AtomicUsize,
        stop: AtomicBool,
        sleepers: AtomicUsize,
        job: UnsafeCell<Option<Job>>,
        lock: Mutex<()>,
        cv: Condvar,
    }
    // SAFETY: `job` is written only by the dispatcher before `gen` is bumped (SeqCst) and read by
    // workers only after they observe the new `gen`; the dispatcher waits for every worker to
    // finish before writing it again.
    unsafe impl Sync for Shared {}
    unsafe impl Send for Shared {}

    /// How long an idle worker spins before sleeping.
    const SPIN: Duration = Duration::from_micros(300);

    pub struct Pool {
        shared: Arc<Shared>,
        workers: Vec<JoinHandle<()>>,
        dispatch: Mutex<()>,
    }

    impl Pool {
        /// `threads` counts the calling thread; `None` when fewer than 2 or threads cannot start.
        pub fn new(threads: usize) -> Option<Pool> {
            if threads < 2 {
                return None;
            }
            let shared = Arc::new(Shared {
                gen: AtomicU64::new(0),
                done: AtomicUsize::new(0),
                stop: AtomicBool::new(false),
                sleepers: AtomicUsize::new(0),
                job: UnsafeCell::new(None),
                lock: Mutex::new(()),
                cv: Condvar::new(),
            });
            let mut pool = Pool { shared: shared.clone(), workers: Vec::new(), dispatch: Mutex::new(()) };
            for idx in 1..threads {
                let sh = shared.clone();
                let h = std::thread::Builder::new()
                    .name(format!("zhuin-zlm-{idx}"))
                    .stack_size(64 * 1024)
                    .spawn(move || worker(sh, idx));
                match h {
                    Ok(h) => pool.workers.push(h),
                    Err(_) => return None, // `pool` drops here and joins the started workers
                }
            }
            Some(pool)
        }

        /// Number of tasks a job is split into (workers + the calling thread).
        pub fn threads(&self) -> usize {
            self.workers.len() + 1
        }

        /// Runs `f(0..threads())` with `f(0)` on the calling thread; returns when all are done.
        pub fn run(&self, f: &(dyn Fn(usize) + Sync)) {
            let _guard = self.dispatch.lock().unwrap_or_else(|e| e.into_inner());
            let sh = &*self.shared;
            // SAFETY: lifetime erased only for the duration of this call, which waits below until
            // every worker has finished calling it.
            let job: Job = unsafe { std::mem::transmute::<*const (dyn Fn(usize) + Sync + '_), Job>(f) };
            unsafe { *sh.job.get() = Some(job) };
            sh.done.store(0, SeqCst);
            sh.gen.fetch_add(1, SeqCst);
            if sh.sleepers.load(SeqCst) > 0 {
                let _l = sh.lock.lock().unwrap_or_else(|e| e.into_inner());
                sh.cv.notify_all();
            }
            // Waits also when `f(0)` panics: the workers still use `f` and what it borrows.
            let _wait = WaitAll(sh, self.workers.len());
            f(0);
        }
    }

    struct WaitAll<'a>(&'a Shared, usize);
    impl Drop for WaitAll<'_> {
        fn drop(&mut self) {
            while self.0.done.load(Acquire) < self.1 {
                std::hint::spin_loop();
            }
        }
    }

    fn worker(sh: Arc<Shared>, idx: usize) {
        let mut seen = 0u64;
        loop {
            let start = Instant::now();
            let mut spins = 0u32;
            loop {
                if sh.stop.load(Acquire) {
                    return;
                }
                let g = sh.gen.load(Acquire);
                if g != seen {
                    seen = g;
                    break;
                }
                spins = spins.wrapping_add(1);
                if !spins.is_multiple_of(64) || start.elapsed() < SPIN {
                    std::hint::spin_loop();
                    continue;
                }
                let mut l = sh.lock.lock().unwrap_or_else(|e| e.into_inner());
                sh.sleepers.fetch_add(1, SeqCst);
                while sh.gen.load(SeqCst) == seen && !sh.stop.load(SeqCst) {
                    l = sh.cv.wait(l).unwrap_or_else(|e| e.into_inner());
                }
                sh.sleepers.fetch_sub(1, SeqCst);
                drop(l);
                spins = 0;
            }
            // SAFETY: see `Shared`.
            if let Some(job) = unsafe { *sh.job.get() } {
                let f = unsafe { &*job };
                let _ = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| f(idx)));
            }
            sh.done.fetch_add(1, Release);
        }
    }

    impl Drop for Pool {
        fn drop(&mut self) {
            self.shared.stop.store(true, SeqCst);
            {
                let _l = self.shared.lock.lock().unwrap_or_else(|e| e.into_inner());
                self.shared.cv.notify_all();
            }
            for h in self.workers.drain(..) {
                let _ = h.join();
            }
        }
    }
}

/// Raw output pointer handed to pool tasks, each of which writes a disjoint row range.
#[derive(Clone, Copy)]
struct OutPtr(*mut f32);
unsafe impl Send for OutPtr {}
unsafe impl Sync for OutPtr {}
impl OutPtr {
    #[inline]
    fn ptr(self) -> *mut f32 {
        self.0
    }
}

/// Threads for the scorer: `ZHUIN_ZLM_THREADS` if set, otherwise half the logical processors
/// (about the physical cores), at most 4: on an 8-core Ryzen 3700X, 8 threads were no faster
/// than 4 (its L3 is split between two 4-core halves).
#[cfg(not(target_arch = "wasm32"))]
fn zlm_threads() -> usize {
    if let Some(n) = std::env::var("ZHUIN_ZLM_THREADS").ok().and_then(|v| v.trim().parse::<usize>().ok()) {
        return n.clamp(1, 64);
    }
    let lp = std::thread::available_parallelism().map(|n| n.get()).unwrap_or(1);
    (lp / 2).clamp(1, 4)
}

/// Matrix-vector products smaller than this many multiply-adds stay on one thread.
#[cfg(any(target_arch = "x86", target_arch = "x86_64"))]
const PAR_MIN_MACS: usize = 96 * 1024;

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
pub const ZLM_DEFAULT_WEIGHT: f64 = 0.60;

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
    /// Batched scoring: K, V (`[slot * n_layer * d_model]`) and final normalized hidden state
    /// (`[slot * d_model]`) of candidate-tree nodes that are not on the cached path.
    bk: Vec<f32>,
    bv: Vec<f32>,
    bh: Vec<f32>,
    /// Per slot: log-sum-exp, valid where `blm` is true (individual child logits are computed on
    /// demand from `bh` + `tok_emb`, avoiding storing `[n_slots * vocab_size]` f32 = ~6.6 MB).
    blse: Vec<f64>,
    blm: Vec<bool>,
    free_slots: Vec<usize>,
    n_slots: usize,
    /// Candidate-tree nodes of the last calls (internal nodes only, parents before children), all
    /// of which hold their K, V and hidden state in a slot. Valid for the stem `[BOS, prefix...]`
    /// in `tree_key`, so a later call with the same stem reuses every node it shares.
    tree: Vec<TreeNode>,
    tree_key: Vec<u16>,
    /// Calls so far, for [`TreeNode::last`].
    clock: u64,
}

/// How many candidate-tree nodes are kept for later calls (~34 KB each with the 30 MB model);
/// a call that needs more keeps its own.
const ZLM_TREE_NODES: usize = 128;

struct TreeNode {
    tok: u16,
    slot: usize,
    children: Vec<usize>,
    /// The last call that used it (never before that of a child).
    last: u64,
}

impl Scratch {
    fn new(cfg: &ZlmConfig) -> Self {
        let cap = cfg.max_seq_len.clamp(16, 64);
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
            bk: Vec::new(),
            bv: Vec::new(),
            bh: Vec::new(),
            blse: Vec::new(),
            blm: Vec::new(),
            free_slots: Vec::new(),
            n_slots: 0,
            tree: Vec::new(),
            tree_key: Vec::new(),
            clock: 0,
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
        self.clear_tree();
    }

    fn clear_tree(&mut self) {
        for i in 0..self.tree.len() {
            let sl = self.tree[i].slot;
            self.free_slots.push(sl);
        }
        self.tree.clear();
        self.tree_key.clear();
    }

    /// Keep at most `max` tree nodes, those used last (all of the current call's at any rate).
    fn trim_tree(&mut self, max: usize) {
        if self.tree.len() <= max {
            return;
        }
        // A parent was used no earlier than its children and comes before them, so cutting this
        // order anywhere leaves a tree.
        let mut order: Vec<usize> = (0..self.tree.len()).collect();
        order.sort_by_key(|&i| (std::cmp::Reverse(self.tree[i].last), i));
        let current = order.iter().take_while(|&&i| self.tree[i].last == self.clock).count();
        order.truncate(max.max(current));
        order.sort_unstable();
        let mut idx = vec![usize::MAX; self.tree.len()];
        for (new, &i) in order.iter().enumerate() {
            idx[i] = new;
        }
        let old = std::mem::take(&mut self.tree);
        for (i, mut nd) in old.into_iter().enumerate() {
            if idx[i] == usize::MAX {
                self.free_slots.push(nd.slot);
                continue;
            }
            nd.children.retain_mut(|c| {
                *c = idx[*c];
                *c != usize::MAX
            });
            self.tree.push(nd);
        }
    }

    /// A free batch slot, growing the slot buffers when none is left.
    fn alloc_slot(&mut self, cfg: &ZlmConfig) -> usize {
        if let Some(sl) = self.free_slots.pop() {
            self.blm[sl] = false;
            return sl;
        }
        let sl = self.n_slots;
        self.n_slots += 1;
        let (d, ls) = (cfg.d_model, cfg.n_layer * cfg.d_model);
        // Room for 16 more at a time, not twice as many (a slot is large).
        for (v, size) in [(&mut self.bk, ls), (&mut self.bv, ls), (&mut self.bh, d)] {
            if v.capacity() < self.n_slots * size {
                v.reserve_exact(16 * size);
            }
        }
        self.bk.resize(self.n_slots * ls, 0.0);
        self.bv.resize(self.n_slots * ls, 0.0);
        self.bh.resize(self.n_slots * d, 0.0);
        self.blse.push(0.0);
        self.blm.push(false);
        sl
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
    /// Worker threads for large matrix-vector products, started on first use.
    #[cfg(not(target_arch = "wasm32"))]
    pool: std::sync::OnceLock<Option<pool::Pool>>,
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
    for &chunk in bytes.as_chunks::<4>().0 {
        out.push(f32::from_le_bytes(chunk));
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
        let ver = read_u32(mmap, 4)?;
        if ver != 1 {
            return Err(format!("unsupported ZLM version {ver}"));
        }
        let vocab_size = read_u32(mmap, 8)? as usize;
        let n_layer = read_u32(mmap, 12)? as usize;
        let d_model = read_u32(mmap, 16)? as usize;
        let n_head = read_u32(mmap, 20)? as usize;
        let d_ff = read_u32(mmap, 24)? as usize;
        let max_seq_len = read_u32(mmap, 28)? as usize;
        let pad_id = read_u32(mmap, 32)? as u16;
        let rope_theta = read_f32(mmap, 36)?;
        let rms_eps = read_f32(mmap, 40)?;
        let packed = read_u32(mmap, 44)?;
        let bos_id = (packed & 0xFFFF) as u16;
        let unk_id = ((packed >> 16) & 0xFFFF) as u16;

        if n_head == 0
            || d_model == 0
            || d_model > ZLM_MAX_D_MODEL
            || d_ff == 0
            || d_ff > ZLM_MAX_D_FF
            || n_layer > ZLM_MAX_LAYERS
            || !d_model.is_multiple_of(n_head)
            || !(d_model / n_head).is_multiple_of(2)
        {
            return Err(format!(
                "invalid ZLM1 dimensions: n_layer={n_layer}, d_model={d_model}, d_ff={d_ff}, n_head={n_head}"
            ));
        }
        if vocab_size == 0 || vocab_size > ZLM_MAX_VOCAB || !(2..=ZLM_MAX_SEQ_LEN).contains(&max_seq_len) {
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
        let tok_emb = take_qmat(mmap, &mut off, vocab_size, d_model)?;
        let mut layers = Vec::with_capacity(n_layer);
        for _ in 0..n_layer {
            layers.push(Layer {
                rms_attn: take_f32_vec(mmap, &mut off, d_model)?,
                wq: take_qmat(mmap, &mut off, d_model, d_model)?,
                wk: take_qmat(mmap, &mut off, d_model, d_model)?,
                wv: take_qmat(mmap, &mut off, d_model, d_model)?,
                wo: take_qmat(mmap, &mut off, d_model, d_model)?,
                rms_ffn: take_f32_vec(mmap, &mut off, d_model)?,
                w_gate: take_qmat(mmap, &mut off, d_ff, d_model)?,
                w_up: take_qmat(mmap, &mut off, d_ff, d_model)?,
                w_down: take_qmat(mmap, &mut off, d_model, d_ff)?,
            });
        }
        let rms_final = take_f32_vec(mmap, &mut off, d_model)?;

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
            #[cfg(not(target_arch = "wasm32"))]
            pool: std::sync::OnceLock::new(),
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
        self.scratch.lock().unwrap_or_else(|e| e.into_inner()).clear_cache();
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
        prof_add!(0, 1);
        prof_add!(1, slices.len());
        prof_time!(5, self.score_batch_with_prefix_locked(prefix_slice, &slices, &mut s))
    }

    /// [`Self::score_texts_with_prefix`] through the depth-first scorer (tests only).
    #[cfg(test)]
    fn score_texts_with_prefix_dfs(&self, prefix: &str, texts: &[&str]) -> Vec<f64> {
        let prefix_all = self.encode_prefix(prefix);
        let cap = self.stable_prefix_cap();
        let prefix_slice = if prefix_all.len() > cap { &prefix_all[prefix_all.len() - cap..] } else { &prefix_all[..] };
        let body_cap = self.cfg.max_seq_len.saturating_sub(1 + prefix_slice.len());
        let bodies: Vec<Vec<u16>> = texts.iter().map(|t| self.encode_body(t, body_cap)).collect();
        let slices: Vec<&[u16]> = bodies.iter().map(Vec::as_slice).collect();
        let mut s = self.scratch.lock().unwrap_or_else(|e| e.into_inner());
        self.score_batch_dfs_locked(prefix_slice, &slices, &mut s)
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
        let s: &mut Scratch = &mut guard;
        let total = 1 + prefix_slice.len();
        s.ensure_cap(total, &self.cfg);
        self.prefill_stem_locked(prefix_slice, true, s);

        let pos = prefix_slice.len();
        let d = self.cfg.d_model;
        let h_off = pos * d;
        s.xn.copy_from_slice(&s.norm_h[h_off..h_off + d]);
        self.qlinear_multi(&mut [(&self.tok_emb, &mut s.logits[..])], &s.xn, &mut s.xq_abs, &mut s.xq_sign);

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
            if !crate::engine::is_han_bmp(ch) {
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
                prof_add!(2, 1);
                prof_time!(6, self.forward_step(tok, pos, s));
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

    /// The original one-node-at-a-time depth-first scorer, kept to check that the batched scorer
    /// gives bit-identical scores and cache states.
    #[cfg(test)]
    fn score_batch_dfs_locked(&self, prefix: &[u16], bodies: &[&[u16]], s: &mut Scratch) -> Vec<f64> {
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
                prof_add!(3, 1);
                prof_time!(7, model.forward_step(tok, pos, s));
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
            prof_add!(4, 1);
            let lse = prof_time!(8, {
                model.qlinear_multi(&mut [(&model.tok_emb, &mut s.logits[..])], &s.xn, &mut s.xq_abs, &mut s.xq_sign);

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
                max_v as f64 + sum_exp.ln()
            });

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

    /// Scores every candidate body after `prefix`, computing the candidate prefix tree one depth
    /// at a time: all nodes at a depth go through each weight matrix together, so the weights are
    /// read once per depth instead of once per node. Each node's arithmetic is exactly that of
    /// [`Self::forward_step`] (same per-vector quantization, row kernel, attention order and
    /// log-sum-exp order), so scores are bit-identical to the depth-first scorer. Afterwards the
    /// path of the first candidate is left in the cross-call cache.
    fn score_batch_with_prefix_locked(&self, prefix: &[u16], bodies: &[&[u16]], s: &mut Scratch) -> Vec<f64> {
        let mut out = vec![0.0f64; bodies.len()];
        let max_body = bodies.iter().map(|q| q.len()).max().unwrap_or(0);
        if max_body == 0 {
            return out;
        }
        let max_len = 1 + prefix.len() + max_body;
        s.ensure_cap(max_len, &self.cfg);
        self.prefill_stem_locked(prefix, false, s);

        // Prefix tree: node 0 is the root (last prefix token, or BOS) at `root_pos`; a parent's
        // index is always below its children's.
        let root_pos = prefix.len();
        let root_tok = if prefix.is_empty() { self.cfg.bos_id } else { prefix[prefix.len() - 1] };
        let mut tok = vec![root_tok];
        let mut parent = vec![usize::MAX];
        let mut depth = vec![0usize];
        let mut children: Vec<Vec<usize>> = vec![Vec::new()];
        let mut ends: Vec<Vec<usize>> = vec![Vec::new()];
        for (si, body) in bodies.iter().enumerate() {
            if body.is_empty() {
                continue;
            }
            let mut cur = 0usize;
            for &t in *body {
                if let Some(&c) = children[cur].iter().find(|&&c| tok[c] == t) {
                    cur = c;
                } else {
                    let c = tok.len();
                    tok.push(t);
                    parent.push(cur);
                    depth.push(depth[cur] + 1);
                    children.push(Vec::new());
                    ends.push(Vec::new());
                    children[cur].push(c);
                    cur = c;
                }
            }
            ends[cur].push(si);
        }
        let n = tok.len();
        let d = self.cfg.d_model;
        let layer_stride = self.cfg.n_layer * d;

        // Nodes on the cached single path (`s.cached_ids`), whose K/V sit in `s.kv_*`.
        let mut on_cache = vec![false; n];
        {
            let mut u = 0usize;
            loop {
                let pos = root_pos + depth[u];
                if !(pos < s.cached_ids.len() && s.cached_ids[pos] == tok[u]) {
                    break;
                }
                on_cache[u] = true;
                match children[u].iter().find(|&&c| pos + 1 < s.cached_ids.len() && s.cached_ids[pos + 1] == tok[c]) {
                    Some(&c) => u = c,
                    None => break,
                }
            }
        }

        // Nodes of the last calls (same stem) this tree shares.
        if !self.same_stem(prefix, s) {
            s.clear_tree();
            s.tree_key.push(self.cfg.bos_id);
            s.tree_key.extend_from_slice(prefix);
        }
        let mut old = vec![usize::MAX; n];
        if !s.tree.is_empty() && s.tree[0].tok == root_tok {
            old[0] = 0;
            for u in 1..n {
                let o = old[parent[u]];
                if o != usize::MAX {
                    if let Some(&c) = s.tree[o].children.iter().find(|&&c| s.tree[c].tok == tok[u]) {
                        old[u] = c;
                    }
                }
            }
        }

        // Every internal node gets a slot holding its K, V, hidden state (and logits once known):
        // the previous tree's slot, a copy of the cached path, or a fresh Transformer step.
        let mut slot = vec![usize::MAX; n];
        let mut fwd_needed = vec![false; n];
        for u in 0..n {
            if children[u].is_empty() {
                continue;
            }
            if old[u] != usize::MAX {
                slot[u] = s.tree[old[u]].slot;
                continue;
            }
            let sl = s.alloc_slot(&self.cfg);
            slot[u] = sl;
            if on_cache[u] {
                let pos = root_pos + depth[u];
                let (src, dst) = (pos * layer_stride, sl * layer_stride);
                s.bk[dst..dst + layer_stride].copy_from_slice(&s.kv_k[src..src + layer_stride]);
                s.bv[dst..dst + layer_stride].copy_from_slice(&s.kv_v[src..src + layer_stride]);
                s.bh[sl * d..sl * d + d].copy_from_slice(&s.norm_h[pos * d..pos * d + d]);
            } else {
                fwd_needed[u] = true;
            }
        }

        let mut acc = vec![0.0f64; n];
        let mut lp_in = vec![f32::NAN; n];
        let max_depth = depth.iter().copied().max().unwrap_or(0);
        let mut by_depth: Vec<Vec<usize>> = vec![Vec::new(); max_depth + 1];
        for u in 0..n {
            by_depth[depth[u]].push(u);
        }
        let vs = self.cfg.vocab_size;
        for level in &by_depth {
            let fwd: Vec<usize> = level.iter().copied().filter(|&u| fwd_needed[u]).collect();
            if !fwd.is_empty() {
                prof_add!(10, 1);
                prof_add!(3, fwd.len());
                prof_time!(7, self.forward_nodes(&fwd, root_pos, &tok, &parent, &depth, &slot, s));
            }
            let mut head: Vec<usize> = Vec::new();
            let mut ready: Vec<usize> = Vec::new();
            for &u in level {
                if children[u].is_empty() {
                    continue;
                }
                let pos = root_pos + depth[u];
                if on_cache[u] && children[u].len() == 1 {
                    let c = children[u][0];
                    if on_cache[c] {
                        let lp = s.cached_step_lp[pos];
                        if lp.is_finite() {
                            lp_in[c] = lp;
                            acc[c] = acc[u] + lp as f64;
                            continue;
                        }
                    }
                }
                if s.blm[slot[u]] {
                    ready.push(u);
                } else {
                    head.push(u);
                }
            }
            let head_logits = if !head.is_empty() {
                prof_add!(4, head.len());
                prof_time!(8, self.lm_head_nodes(&head, &slot, s))
            } else {
                Vec::new()
            };
            for (i, &u) in head.iter().enumerate() {
                let sl = slot[u];
                let (logits, lse) = (&head_logits[i * vs..(i + 1) * vs], s.blse[sl]);
                for &c in &children[u] {
                    let lp = (logits[tok[c] as usize] as f64 - lse) as f32;
                    lp_in[c] = lp;
                    acc[c] = acc[u] + lp as f64;
                }
            }
            for &u in &ready {
                let sl = slot[u];
                let lse = s.blse[sl];
                let mut h_buf = [0.0f32; 0];
                let _ = &mut h_buf;
                let h = s.bh[sl * d..sl * d + d].to_vec();
                for &c in &children[u] {
                    let logit = self.tok_emb_logit(tok[c] as usize, &h, &mut s.xq_abs, &mut s.xq_sign);
                    let lp = (logit as f64 - lse) as f32;
                    lp_in[c] = lp;
                    acc[c] = acc[u] + lp as f64;
                }
            }
        }
        for u in 0..n {
            for &si in &ends[u] {
                out[si] = acc[u];
            }
        }

        // Backfill step log-probs the cache skipped (prefix positions) now that they are known.
        for u in 1..n {
            if on_cache[u] && lp_in[u].is_finite() {
                let p = root_pos + depth[u] - 1;
                if !s.cached_step_lp[p].is_finite() {
                    s.cached_step_lp[p] = lp_in[u];
                }
            }
        }

        // Leave the first candidate's path in the single-path cache (prefill and `next_chars`
        // read it).
        let mut path = Vec::new();
        if let Some(first) = bodies.iter().find(|b| !b.is_empty()) {
            let mut u = 0usize;
            path.push(u);
            for &t in first.iter() {
                let c = *children[u].iter().find(|&&c| tok[c] == t).expect("path in tree");
                if children[c].is_empty() {
                    break;
                }
                path.push(c);
                u = c;
            }
        }
        let mut writing = false;
        for &u in &path {
            if on_cache[u] && !writing {
                continue;
            }
            let pos = root_pos + depth[u];
            if !writing {
                s.cached_ids.truncate(pos);
                s.cached_step_lp.truncate(pos.saturating_sub(1));
                writing = true;
            }
            let (src, dst) = (slot[u] * layer_stride, pos * layer_stride);
            s.kv_k[dst..dst + layer_stride].copy_from_slice(&s.bk[src..src + layer_stride]);
            s.kv_v[dst..dst + layer_stride].copy_from_slice(&s.bv[src..src + layer_stride]);
            s.norm_h[pos * d..pos * d + d].copy_from_slice(&s.bh[slot[u] * d..slot[u] * d + d]);
            s.cached_ids.push(tok[u]);
            if pos > 0 {
                s.cached_step_lp.push(lp_in[u]);
            }
        }

        // Add this call's internal nodes to the tree later calls can reuse.
        s.clock += 1;
        let clock = s.clock;
        for u in 0..n {
            if slot[u] == usize::MAX {
                continue;
            }
            if old[u] == usize::MAX {
                old[u] = s.tree.len();
                s.tree.push(TreeNode { tok: tok[u], slot: slot[u], children: Vec::new(), last: clock });
                if u > 0 {
                    s.tree[old[parent[u]]].children.push(old[u]);
                }
            }
            s.tree[old[u]].last = clock;
        }
        s.trim_tree(ZLM_TREE_NODES);
        out
    }

    /// Whether the kept candidate tree continues exactly this prefix.
    fn same_stem(&self, prefix: &[u16], s: &Scratch) -> bool {
        s.tree_key.len() == prefix.len() + 1 && s.tree_key[0] == self.cfg.bos_id && s.tree_key[1..] == *prefix
    }

    /// Which of `bodies` can be scored after `prefix` with at most `max_steps` Transformer steps
    /// that are not cached yet, taken in order; the first always.
    fn within_steps(&self, prefix: &[u16], bodies: &[&[u16]], max_steps: usize, s: &Scratch) -> Vec<bool> {
        let tree = if self.same_stem(prefix, s) { s.tree.as_slice() } else { &[] };
        let stem = 1 + prefix.len();
        let path = if s.cached_ids.len() > stem && s.cached_ids[0] == self.cfg.bos_id && s.cached_ids[1..stem] == *prefix {
            &s.cached_ids[stem..]
        } else {
            &[]
        };
        let mut counted: std::collections::HashSet<&[u16]> = std::collections::HashSet::new();
        let mut steps = 0;
        let mut out = Vec::with_capacity(bodies.len());
        for (i, body) in bodies.iter().enumerate() {
            let on_path = body.iter().zip(path).take_while(|(a, b)| a == b).count();
            let mut in_tree = 0;
            let mut at = 0;
            while let Some(&c) = tree.get(at).and_then(|nd| {
                let t = body.get(in_tree)?;
                nd.children.iter().find(|&&c| tree[c].tok == *t)
            }) {
                at = c;
                in_tree += 1;
            }
            // Every character but the last needs a step.
            let new: Vec<&[u16]> =
                (on_path.max(in_tree) + 1..body.len()).map(|k| &body[..k]).filter(|p| !counted.contains(p)).collect();
            let ok = i == 0 || steps + new.len() <= max_steps;
            if ok {
                steps += new.len();
                counted.extend(new);
            }
            out.push(ok);
        }
        out
    }

    /// [`Self::score_texts_with_prefix`] with a limit on the work: texts are taken in order, and
    /// one that would need more than `max_steps` new Transformer steps in all is left out (`None`).
    pub fn score_texts_within(&self, prefix: &str, texts: &[&str], max_steps: usize) -> Vec<Option<f64>> {
        if texts.is_empty() {
            return Vec::new();
        }
        let prefix_all = self.encode_prefix(prefix);
        let prefix = &prefix_all[prefix_all.len().saturating_sub(self.stable_prefix_cap())..];
        let body_cap = self.cfg.max_seq_len.saturating_sub(1 + prefix.len());
        let bodies: Vec<Vec<u16>> = texts.iter().map(|t| self.encode_body(t, body_cap)).collect();
        let slices: Vec<&[u16]> = bodies.iter().map(Vec::as_slice).collect();
        let mut s = self.scratch.lock().unwrap_or_else(|e| e.into_inner());
        let fits = self.within_steps(prefix, &slices, max_steps, &s);
        let chosen: Vec<&[u16]> = slices.iter().zip(&fits).filter(|(_, &ok)| ok).map(|(b, _)| *b).collect();
        prof_add!(0, 1);
        prof_add!(1, chosen.len());
        let mut scores = prof_time!(5, self.score_batch_with_prefix_locked(prefix, &chosen, &mut s)).into_iter();
        fits.iter().map(|&ok| if ok { scores.next() } else { None }).collect()
    }

    /// One Transformer step for each node in `nodes` (all at the same depth), writing their K, V
    /// and final hidden state to their slots. Earlier positions are read from the cache (stem)
    /// or from ancestors' slots.
    #[allow(clippy::too_many_arguments)]
    fn forward_nodes(
        &self,
        nodes: &[usize],
        root_pos: usize,
        tok: &[u16],
        parent: &[usize],
        depth: &[usize],
        slot: &[usize],
        s: &mut Scratch,
    ) {
        let cfg = &self.cfg;
        let (d, n_head, hd, dff) = (cfg.d_model, cfg.n_head, cfg.head_dim(), cfg.d_ff);
        let half = hd / 2;
        let scale = 1.0 / (hd as f32).sqrt();
        let layer_stride = cfg.n_layer * d;
        let b = nodes.len();
        let data = self.data.as_slice();

        // Where each position's K/V lives: (in a slot?, base offset of that position).
        let mut srcs: Vec<Vec<(bool, usize)>> = Vec::with_capacity(b);
        for &u in nodes {
            let pos = root_pos + depth[u];
            let mut v: Vec<(bool, usize)> = (0..=pos).map(|t| (false, t * layer_stride)).collect();
            let mut a = u;
            loop {
                v[root_pos + depth[a]] = (true, slot[a] * layer_stride);
                if a == 0 {
                    break;
                }
                a = parent[a];
            }
            srcs.push(v);
        }
        let mut x = vec![0.0f32; b * d];
        let mut xn = vec![0.0f32; b * d];
        let mut q = vec![0.0f32; b * d];
        let mut k = vec![0.0f32; b * d];
        let mut v = vec![0.0f32; b * d];
        let mut att = vec![0.0f32; b * d];
        let mut proj = vec![0.0f32; b * d];
        let mut gate = vec![0.0f32; b * dff];
        let mut up = vec![0.0f32; b * dff];

        let emb_w = self.tok_emb.weights(data);
        for (i, &u) in nodes.iter().enumerate() {
            let t = tok[u] as usize;
            let row = &emb_w[t * d..(t + 1) * d];
            let emb_s = self.tok_emb.scales[t];
            for j in 0..d {
                x[i * d + j] = row[j] as f32 * emb_s;
            }
        }

        for (li, ly) in self.layers.iter().enumerate() {
            for i in 0..b {
                rmsnorm(&x[i * d..(i + 1) * d], &ly.rms_attn, cfg.rms_eps, &mut xn[i * d..(i + 1) * d]);
            }
            self.qlinear_batch(&mut [(&ly.wq, &mut q[..]), (&ly.wk, &mut k[..]), (&ly.wv, &mut v[..])], &xn, b, s);
            for (i, &u) in nodes.iter().enumerate() {
                let pos = root_pos + depth[u];
                let cos = &self.rope_cos[pos * half..(pos + 1) * half];
                let sin = &self.rope_sin[pos * half..(pos + 1) * half];
                apply_rope(&mut q[i * d..(i + 1) * d], n_head, hd, cos, sin);
                apply_rope(&mut k[i * d..(i + 1) * d], n_head, hd, cos, sin);
                let off = slot[u] * layer_stride + li * d;
                s.bk[off..off + d].copy_from_slice(&k[i * d..(i + 1) * d]);
                s.bv[off..off + d].copy_from_slice(&v[i * d..(i + 1) * d]);
            }

            // Attention, one (node, head) per task; each task uses its own score buffer.
            #[cfg(feature = "zlm-profile")]
            let t_att = std::time::Instant::now();
            {
                let tasks = b * n_head;
                let max_t = srcs.iter().map(|v| v.len()).max().unwrap_or(0);
                let nthreads = self.par_threads(tasks);
                let mut scores = vec![0.0f32; nthreads * max_t];
                let (sc_ptr, att_ptr) = (OutPtr(scores.as_mut_ptr()), OutPtr(att.as_mut_ptr()));
                let (kv_k, kv_v, bk, bv, qq, srcs) = (&s.kv_k[..], &s.kv_v[..], &s.bk[..], &s.bv[..], &q[..], &srcs);
                let body = |th: usize, j: usize| {
                    let (i, h) = (j / n_head, j % n_head);
                    let h_off = h * hd;
                    let src = &srcs[i];
                    // SAFETY: task `th` alone uses `scores[th * max_t..]`; `(i, h)` alone writes its head.
                    let sc = unsafe { std::slice::from_raw_parts_mut(sc_ptr.ptr().add(th * max_t), max_t) };
                    let oh = unsafe { std::slice::from_raw_parts_mut(att_ptr.ptr().add(i * d + h_off), hd) };
                    let qh = &qq[i * d + h_off..i * d + h_off + hd];
                    let mut max_a = f32::NEG_INFINITY;
                    for (t, &(br, base)) in src.iter().enumerate() {
                        let o = base + li * d + h_off;
                        let kh = if br { &bk[o..o + hd] } else { &kv_k[o..o + hd] };
                        let dot = dot_f32(qh, kh) * scale;
                        sc[t] = dot;
                        if dot > max_a {
                            max_a = dot;
                        }
                    }
                    let mut sum_a = 0.0f32;
                    for e in sc[..src.len()].iter_mut() {
                        *e = (*e - max_a).exp();
                        sum_a += *e;
                    }
                    let inv_sum = 1.0 / sum_a;
                    oh.fill(0.0);
                    for (t, &(br, base)) in src.iter().enumerate() {
                        let w = sc[t] * inv_sum;
                        let o = base + li * d + h_off;
                        let vh = if br { &bv[o..o + hd] } else { &kv_v[o..o + hd] };
                        axpy_f32(oh, vh, w);
                    }
                };
                self.par_for(tasks, nthreads, &body);
            }
            #[cfg(feature = "zlm-profile")]
            prof::add(9, t_att.elapsed().as_nanos() as u64);

            self.qlinear_batch(&mut [(&ly.wo, &mut proj[..])], &att, b, s);
            for j in 0..b * d {
                x[j] += proj[j];
            }
            for i in 0..b {
                rmsnorm(&x[i * d..(i + 1) * d], &ly.rms_ffn, cfg.rms_eps, &mut xn[i * d..(i + 1) * d]);
            }
            self.qlinear_batch(&mut [(&ly.w_gate, &mut gate[..]), (&ly.w_up, &mut up[..])], &xn, b, s);
            for j in 0..b * dff {
                let g = gate[j];
                gate[j] = (g / (1.0 + (-g).exp())) * up[j];
            }
            self.qlinear_batch(&mut [(&ly.w_down, &mut proj[..])], &gate, b, s);
            for j in 0..b * d {
                x[j] += proj[j];
            }
        }
        for (i, &u) in nodes.iter().enumerate() {
            let o = slot[u] * d;
            rmsnorm(&x[i * d..(i + 1) * d], &self.rms_final, cfg.rms_eps, &mut s.bh[o..o + d]);
        }
    }

    /// `lm_head` and log-sum-exp for each node in `nodes`, storing only `blse` per slot and
    /// returning the temporary `[b * vocab_size]` logits for immediate child-logit reads.
    fn lm_head_nodes(&self, nodes: &[usize], slot: &[usize], s: &mut Scratch) -> Vec<f32> {
        let (d, vs) = (self.cfg.d_model, self.cfg.vocab_size);
        let b = nodes.len();
        let mut h = vec![0.0f32; b * d];
        for (i, &u) in nodes.iter().enumerate() {
            let sl = slot[u];
            h[i * d..(i + 1) * d].copy_from_slice(&s.bh[sl * d..sl * d + d]);
        }
        let mut logits = vec![0.0f32; b * vs];
        self.qlinear_batch(&mut [(&self.tok_emb, &mut logits[..])], &h, b, s);
        let mut lse = vec![0.0f64; b];
        let lse_ptr = OutPtr(lse.as_mut_ptr() as *mut f32);
        let lg = &logits;
        let body = |_th: usize, i: usize| {
            let row = &lg[i * vs..(i + 1) * vs];
            let mut max_v = f32::NEG_INFINITY;
            for &v in row {
                if v > max_v {
                    max_v = v;
                }
            }
            let cutoff = max_v - 20.0;
            let mut sum_exp = 0.0f64;
            for &v in row {
                if v >= cutoff {
                    sum_exp += ((v - max_v) as f64).exp();
                }
            }
            // SAFETY: task `i` alone writes `lse[i]`.
            unsafe { *(lse_ptr.ptr() as *mut f64).add(i) = max_v as f64 + sum_exp.ln() };
        };
        self.par_for(b, self.par_threads(b), &body);
        for (i, &u) in nodes.iter().enumerate() {
            let sl = slot[u];
            s.blse[sl] = lse[i];
            s.blm[sl] = true;
        }
        logits
    }

    /// Compute a single `tok_emb` logit row using the exact same kernel as `qlinear`.
    #[inline]
    fn tok_emb_logit(&self, tok: usize, x: &[f32], xq_abs: &mut [u8], xq_sign: &mut [i8]) -> f32 {
        let d = self.tok_emb.cols;
        let w = &self.tok_emb.weights(self.data.as_slice())[tok * d..(tok + 1) * d];
        let sc = &self.tok_emb.scales[tok..tok + 1];
        let mut out = [0.0f32; 1];
        #[cfg(any(target_arch = "x86", target_arch = "x86_64"))]
        {
            if self.fast_int8 && d.is_multiple_of(32) && is_x86_feature_detected!("avx2") {
                unsafe {
                    qlinear_avx2_i8(w, sc, 1, d, x, &mut out, xq_abs, xq_sign);
                }
                return out[0];
            }
            if d.is_multiple_of(8) && is_x86_feature_detected!("avx2") && is_x86_feature_detected!("fma") {
                unsafe {
                    qlinear_avx2_f32(w, sc, 1, d, x, &mut out);
                }
                return out[0];
            }
        }
        let _ = (xq_abs, xq_sign);
        qlinear_scalar(w, sc, 1, d, x, &mut out);
        out[0]
    }

    /// Threads worth using for `tasks` independent tasks (1 without a pool).
    fn par_threads(&self, tasks: usize) -> usize {
        #[cfg(not(target_arch = "wasm32"))]
        {
            if tasks >= 2 {
                if let Some(p) = self.pool.get_or_init(|| pool::Pool::new(zlm_threads())).as_ref() {
                    return p.threads();
                }
            }
        }
        let _ = tasks;
        1
    }

    /// Runs `f(thread, j)` for `j in 0..tasks`, task `j` on thread `j % threads`. With
    /// `threads == 1` everything runs here, in order.
    fn par_for(&self, tasks: usize, threads: usize, f: &(dyn Fn(usize, usize) + Sync)) {
        #[cfg(not(target_arch = "wasm32"))]
        {
            if threads > 1 {
                if let Some(p) = self.pool.get().and_then(|p| p.as_ref()) {
                    let n = p.threads();
                    p.run(&|th| {
                        let mut j = th;
                        while j < tasks {
                            f(th, j);
                            j += n;
                        }
                    });
                    return;
                }
            }
        }
        let _ = threads;
        for j in 0..tasks {
            f(0, j);
        }
    }

    /// `out[i] = mat · xs[i]` for `b` input vectors (`xs` is `[b][cols]`, each output `[b][rows]`)
    /// and each `(mat, out)` pair. Each vector is quantized on its own and every (row, vector)
    /// uses the single-vector kernel, so results equal [`Self::qlinear`] bit for bit; the rows are
    /// walked in small blocks so a block of weights is read from memory once for all vectors.
    fn qlinear_batch(&self, mats: &mut [(&QMat, &mut [f32])], xs: &[f32], b: usize, s: &mut Scratch) {
        let cols = mats[0].0.cols;
        #[cfg(any(target_arch = "x86", target_arch = "x86_64"))]
        {
            if self.fast_int8 && cols.is_multiple_of(32) && mats.iter().all(|(m, _)| m.cols == cols) && is_x86_feature_detected!("avx2") {
                let mut xa = vec![0u8; b * cols];
                let mut xsg = vec![0i8; b * cols];
                let mut xscale = vec![0.0f32; b];
                for i in 0..b {
                    xscale[i] = quantize_act(&xs[i * cols..(i + 1) * cols], &mut xa[i * cols..(i + 1) * cols], &mut xsg[i * cols..(i + 1) * cols]);
                }
                let data = self.data.as_slice();
                let jobs: Vec<(&[i8], &[f32], usize, OutPtr)> =
                    mats.iter_mut().map(|(m, o)| (m.weights(data), &m.scales[..], m.rows, OutPtr(o.as_mut_ptr()))).collect();
                let macs: usize = mats.iter().map(|(m, _)| m.rows * m.cols).sum::<usize>() * b;
                let threads = if macs >= PAR_MIN_MACS { self.par_threads(2) } else { 1 };
                let block = ((16 * 1024 / cols).max(4)) & !3;
                let (xa, xsg, xscale) = (&xa, &xsg, &xscale);
                let body = |_th: usize, t: usize| {
                    for &(w, sc, rows, out) in &jobs {
                        let chunk = (rows.div_ceil(threads) + 3) & !3;
                        let (r0, r1) = ((t * chunk).min(rows), ((t + 1) * chunk).min(rows));
                        let mut r = r0;
                        while r < r1 {
                            let re = (r + block).min(r1);
                            for i in 0..b {
                                // SAFETY: rows `r..re` of output vector `i` belong to this task alone.
                                let o = unsafe { out.ptr().add(i * rows) };
                                if xscale[i] == 0.0 {
                                    for rr in r..re {
                                        unsafe { *o.add(rr) = 0.0 };
                                    }
                                } else {
                                    unsafe {
                                        qrows_avx2_i8(w, sc, cols, r, re, &xa[i * cols..], &xsg[i * cols..], xscale[i], o)
                                    }
                                }
                            }
                            r = re;
                        }
                    }
                };
                prof_time!(11, self.par_for(threads, threads, &body));
                return;
            }
        }
        for (m, o) in mats.iter_mut() {
            for i in 0..b {
                self.qlinear(m, &xs[i * cols..(i + 1) * cols], &mut o[i * m.rows..(i + 1) * m.rows], &mut s.xq_abs, &mut s.xq_sign);
            }
        }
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
            self.qlinear_multi(
                &mut [(&ly.wq, &mut s.q[..]), (&ly.wk, &mut s.k[..]), (&ly.wv, &mut s.v[..])],
                &s.xn,
                &mut s.xq_abs,
                &mut s.xq_sign,
            );

            // Apply RoPE to Q and K
            apply_rope(&mut s.q, n_head, hd, cos, sin);
            apply_rope(&mut s.k, n_head, hd, cos, sin);

            // Store K and V into cache at `(pos, li)`
            let kv_off = pos * layer_stride + li * d;
            s.kv_k[kv_off..kv_off + d].copy_from_slice(&s.k);
            s.kv_v[kv_off..kv_off + d].copy_from_slice(&s.v);

            // Multi-head causal self-attention over `0..=pos`
            #[cfg(feature = "zlm-profile")]
            let t_att = std::time::Instant::now();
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

            #[cfg(feature = "zlm-profile")]
            prof::add(9, t_att.elapsed().as_nanos() as u64);

            // Output projection + residual
            self.qlinear_multi(&mut [(&ly.wo, &mut s.proj[..])], &s.att_out, &mut s.xq_abs, &mut s.xq_sign);
            for i in 0..d {
                s.x[i] += s.proj[i];
            }

            // Pre-FFN RMSNorm + SwiGLU + residual
            rmsnorm(&s.x, &ly.rms_ffn, self.cfg.rms_eps, &mut s.xn);
            self.qlinear_multi(
                &mut [(&ly.w_gate, &mut s.gate[..]), (&ly.w_up, &mut s.up[..])],
                &s.xn,
                &mut s.xq_abs,
                &mut s.xq_sign,
            );
            for i in 0..self.cfg.d_ff {
                let g = s.gate[i];
                s.gate[i] = (g / (1.0 + (-g).exp())) * s.up[i];
            }
            self.qlinear_multi(&mut [(&ly.w_down, &mut s.proj[..])], &s.gate, &mut s.xq_abs, &mut s.xq_sign);
            for i in 0..d {
                s.x[i] += s.proj[i];
            }
        }

        // Final RMSNorm -> store in `s.norm_h[pos]`
        let h_off = pos * d;
        rmsnorm(&s.x, &self.rms_final, self.cfg.rms_eps, &mut s.norm_h[h_off..h_off + d]);
    }

    /// `out = mat · x` for each `(mat, out)` pair, all sharing the input `x`. Large products on the
    /// AVX2 int8 path are split by rows across the thread pool after quantizing `x` once; every
    /// row gets exactly the value the single-threaded kernel would give it.
    fn qlinear_multi(&self, mats: &mut [(&QMat, &mut [f32])], x: &[f32], xq_abs: &mut [u8], xq_sign: &mut [i8]) {
        #[cfg(all(not(target_arch = "wasm32"), any(target_arch = "x86", target_arch = "x86_64")))]
        {
            let cols = mats[0].0.cols;
            let macs: usize = mats.iter().map(|(m, _)| m.rows * m.cols).sum();
            if self.fast_int8
                && cols.is_multiple_of(32)
                && macs >= PAR_MIN_MACS
                && mats.iter().all(|(m, _)| m.cols == cols)
                && is_x86_feature_detected!("avx2")
            {
                if let Some(pool) = self.pool.get_or_init(|| pool::Pool::new(zlm_threads())).as_ref() {
                    let x_scale = quantize_act(&x[..cols], xq_abs, xq_sign);
                    if x_scale == 0.0 {
                        for (m, o) in mats.iter_mut() {
                            o[..m.rows].fill(0.0);
                        }
                        return;
                    }
                    let data = self.data.as_slice();
                    let n = pool.threads();
                    let jobs: Vec<(&[i8], &[f32], usize, OutPtr)> = mats
                        .iter_mut()
                        .map(|(m, o)| (m.weights(data), &m.scales[..], m.rows, OutPtr(o.as_mut_ptr())))
                        .collect();
                    let (xa, xs) = (&*xq_abs, &*xq_sign);
                    pool.run(&|t| {
                        for &(w, sc, rows, out) in &jobs {
                            let chunk = (rows.div_ceil(n) + 3) & !3;
                            let r0 = (t * chunk).min(rows);
                            let r1 = ((t + 1) * chunk).min(rows);
                            if r0 < r1 {
                                // SAFETY: AVX2 checked above; tasks write disjoint rows `r0..r1`.
                                unsafe { qrows_avx2_i8(w, sc, cols, r0, r1, xa, xs, x_scale, out.ptr()) }
                            }
                        }
                    });
                    return;
                }
            }
        }
        for (m, o) in mats.iter_mut() {
            self.qlinear(m, x, o, xq_abs, xq_sign);
        }
    }

    #[inline]
    fn qlinear(&self, mat: &QMat, x: &[f32], out: &mut [f32], xq_abs: &mut [u8], xq_sign: &mut [i8]) {
        let w = mat.weights(self.data.as_slice());
        #[cfg(any(target_arch = "x86", target_arch = "x86_64"))]
        {
            if self.fast_int8 && mat.cols.is_multiple_of(32) && is_x86_feature_detected!("avx2") {
                // SAFETY: runtime AVX2 check passed and `cols` is a multiple of 32.
                unsafe {
                    qlinear_avx2_i8(w, &mat.scales, mat.rows, mat.cols, x, out, xq_abs, xq_sign);
                }
                return;
            }
            if mat.cols.is_multiple_of(8) && is_x86_feature_detected!("avx2") && is_x86_feature_detected!("fma") {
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

    fn logprob_within(&self, prefix: &str, texts: &[&str], max_steps: usize) -> Option<Vec<Option<f64>>> {
        Some(self.score_texts_within(prefix, texts, max_steps))
    }

    fn next_chars(&self, prefix: &str, top_k: usize) -> Option<Vec<(char, f64)>> {
        Some(ZlmScorer::next_chars(self, prefix, top_k))
    }

    fn has_prefix_cached(&self, prefix: &str) -> bool {
        if prefix.is_empty() {
            return true;
        }
        let pids = self.encode_prefix(prefix);
        let s = self.scratch.lock().unwrap_or_else(|e| e.into_inner());
        self.same_stem(&pids, &s)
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
    #[cfg(any(target_arch = "x86", target_arch = "x86_64"))]
    if a.len() >= 8 && is_x86_feature_detected!("avx2") && is_x86_feature_detected!("fma") {
        // SAFETY: AVX2+FMA checked above; loop stays strictly within `a.len().min(b.len())`.
        return unsafe { dot_f32_avx2(a, b) };
    }
    let mut sum = 0.0f32;
    for i in 0..a.len() {
        sum += a[i] * b[i];
    }
    sum
}

#[cfg(any(target_arch = "x86", target_arch = "x86_64"))]
#[target_feature(enable = "avx2,fma")]
unsafe fn dot_f32_avx2(a: &[f32], b: &[f32]) -> f32 {
    #[cfg(target_arch = "x86")]
    use std::arch::x86::*;
    #[cfg(target_arch = "x86_64")]
    use std::arch::x86_64::*;
    let n = a.len().min(b.len());
    let mut acc = _mm256_setzero_ps();
    let mut i = 0;
    while i + 8 <= n {
        let va = _mm256_loadu_ps(a.as_ptr().add(i));
        let vb = _mm256_loadu_ps(b.as_ptr().add(i));
        acc = _mm256_fmadd_ps(va, vb, acc);
        i += 8;
    }
    let hi = _mm256_extractf128_ps(acc, 1);
    let lo = _mm256_castps256_ps128(acc);
    let s1 = _mm_add_ps(lo, hi);
    let s2 = _mm_add_ps(s1, _mm_movehl_ps(s1, s1));
    let s3 = _mm_add_ss(s2, _mm_shuffle_ps(s2, s2, 1));
    let mut sum = _mm_cvtss_f32(s3);
    while i < n {
        sum += *a.get_unchecked(i) * *b.get_unchecked(i);
        i += 1;
    }
    sum
}

#[inline]
fn axpy_f32(dst: &mut [f32], src: &[f32], alpha: f32) {
    #[cfg(any(target_arch = "x86", target_arch = "x86_64"))]
    if dst.len() >= 8 && is_x86_feature_detected!("avx2") && is_x86_feature_detected!("fma") {
        // SAFETY: AVX2+FMA checked above; loop stays strictly within `dst.len().min(src.len())`.
        unsafe { axpy_f32_avx2(dst, src, alpha) };
        return;
    }
    for i in 0..dst.len() {
        dst[i] += alpha * src[i];
    }
}

#[cfg(any(target_arch = "x86", target_arch = "x86_64"))]
#[target_feature(enable = "avx2,fma")]
unsafe fn axpy_f32_avx2(dst: &mut [f32], src: &[f32], alpha: f32) {
    #[cfg(target_arch = "x86")]
    use std::arch::x86::*;
    #[cfg(target_arch = "x86_64")]
    use std::arch::x86_64::*;
    let n = dst.len().min(src.len());
    let va = _mm256_set1_ps(alpha);
    let mut i = 0;
    while i + 8 <= n {
        let vd = _mm256_loadu_ps(dst.as_ptr().add(i));
        let vs = _mm256_loadu_ps(src.as_ptr().add(i));
        _mm256_storeu_ps(dst.as_mut_ptr().add(i), _mm256_fmadd_ps(va, vs, vd));
        i += 8;
    }
    while i < n {
        *dst.get_unchecked_mut(i) += alpha * *src.get_unchecked(i);
        i += 1;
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
    let x_scale = quantize_act(&x[..cols], xq_abs, xq_sign);
    if x_scale == 0.0 {
        out[..rows].fill(0.0);
        return;
    }
    qrows_avx2_i8(w, scales, cols, 0, rows, xq_abs, xq_sign, x_scale, out.as_mut_ptr());
}

/// Symmetric per-vector int8 quantization of `x` into `|q|` and `q`; returns the scale, or 0.0
/// when `x` is all zeros (the product is then all zeros).
#[cfg(any(target_arch = "x86", target_arch = "x86_64"))]
fn quantize_act(x: &[f32], xq_abs: &mut [u8], xq_sign: &mut [i8]) -> f32 {
    let mut max_abs = 0.0f32;
    for &v in x {
        let a = v.abs();
        if a > max_abs {
            max_abs = a;
        }
    }
    if max_abs == 0.0 {
        return 0.0;
    }
    let x_scale = max_abs / 127.0;
    let inv = 127.0 / max_abs;
    for (i, &v) in x.iter().enumerate() {
        let q = (v * inv).round().clamp(-127.0, 127.0) as i8;
        xq_sign[i] = q;
        xq_abs[i] = q.unsigned_abs();
    }
    x_scale
}

/// Rows `r0..r1` of the AVX2 `int8 × int8` product into `out[r0..r1]` (absolute row indices),
/// from an input already quantized by [`quantize_act`]. Each row's integer sum is exact, so the
/// result for a row does not depend on how rows are grouped or split.
#[cfg(any(target_arch = "x86", target_arch = "x86_64"))]
#[target_feature(enable = "avx2")]
#[allow(clippy::too_many_arguments)]
unsafe fn qrows_avx2_i8(
    w: &[i8],
    scales: &[f32],
    cols: usize,
    r0: usize,
    r1: usize,
    xq_abs: &[u8],
    xq_sign: &[i8],
    x_scale: f32,
    out: *mut f32,
) {
    #[cfg(target_arch = "x86")]
    use std::arch::x86::*;
    #[cfg(target_arch = "x86_64")]
    use std::arch::x86_64::*;

    let rows = r1;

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
    let mut r = r0;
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
        *out.add(r) = hsum256_i32(a0) as f32 * (scales[r] * x_scale);
        *out.add(r + 1) = hsum256_i32(a1) as f32 * (scales[r + 1] * x_scale);
        *out.add(r + 2) = hsum256_i32(a2) as f32 * (scales[r + 2] * x_scale);
        *out.add(r + 3) = hsum256_i32(a3) as f32 * (scales[r + 3] * x_scale);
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
        *out.add(r) = hsum256_i32(a0) as f32 * (scales[r] * x_scale);
        r += 1;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_panic_on_the_calling_thread_waits_for_the_workers() {
        let pool = pool::Pool::new(3).expect("pool");
        let finished = std::sync::atomic::AtomicUsize::new(0);
        let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
            pool.run(&|t| {
                assert_ne!(t, 0, "expected in this test");
                std::thread::sleep(std::time::Duration::from_millis(30));
                finished.fetch_add(1, std::sync::atomic::Ordering::SeqCst);
            })
        }));
        assert!(r.is_err());
        assert_eq!(finished.load(std::sync::atomic::Ordering::SeqCst), 2);
    }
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
    fn step_limit_leaves_out_later_texts_and_kept_nodes_cost_nothing() {
        let dir = std::env::temp_dir().join(format!("zhuin_zlm_steps_test_{}", std::process::id()));
        build_synthetic_zlm(&dir, 64, 2, 64, 4, 128);
        let z = ZlmScorer::load_dir(&dir).unwrap();
        let texts = ["今天天氣", "今天好好", "台北台北", "今天天好"];
        // 今, 今天, 今天天; 今天好; 台, 台北, 台北台: the third text needs 7 steps in all.
        let got = z.score_texts_within("我們", &texts, 6);
        assert_eq!(got.iter().map(Option::is_some).collect::<Vec<_>>(), [true, true, false, true]);
        // What was read stays: the third one alone now needs only its own 3.
        let again = z.score_texts_within("我們", &texts, 3);
        assert!(again.iter().all(Option::is_some));
        let cold = ZlmScorer::load_dir(&dir).unwrap().score_texts_with_prefix("我們", &texts);
        for (a, b) in again.iter().zip(&cold) {
            assert_eq!(a.unwrap().to_bits(), b.to_bits());
        }
        // The first text is scored whatever it takes; the tree is kept within its limit.
        assert_eq!(z.score_texts_within("他們", &["今天天氣", "台北"], 0).iter().filter(|x| x.is_some()).count(), 1);
        let chars: Vec<char> = "今天氣好台北我們很".chars().collect();
        for i in 0..300usize {
            let t: String = (0..6).map(|k| chars[(i / chars.len().pow(k % 3) + k as usize) % chars.len()]).collect();
            z.score_texts_with_prefix("我們", &[&t]);
            let s = z.scratch.lock().unwrap();
            assert!(s.tree.len() <= ZLM_TREE_NODES);
            assert_eq!(s.tree.len() + s.free_slots.len(), s.n_slots, "no slot lost");
        }
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn batched_tree_scorer_is_bit_identical_to_depth_first() {
        let dir = std::env::temp_dir().join(format!("zhuin_zlm_batch_test_{}", std::process::id()));
        build_synthetic_zlm(&dir, 64, 3, 128, 4, 384);
        let calls: &[(&str, &[&str])] = &[
            ("", &["今天天氣", "今天氣好", "金天添氣", "今天天好", "今"]),
            ("", &["今天天氣很好", "今天天氣狠好", "今天天氣很號", "今天天好"]),
            ("台北我們", &["今天", "今天天氣", "金天", ""]),
            ("台北我們", &["今天天氣很", "今天天氣狠", "今天添"]),
            ("台北我們", &["今天添好", "今天天氣狠好", "金"]),
            ("台北我們", &["今天天氣很", "今天添好呀", "今天天氣狠好嗎"]),
            ("台北我們", &["今天添好呀我", "今天天氣"]),
            ("台北我們今天", &["天氣", "添氣", "天好", "天氣很好"]),
            ("台北", &["我們今天", "我們今天天氣", "我門"]),
            ("台北我們今天天氣很好我們今天天氣很好我們今天天氣很好我們今天天氣很好台北", &["今天天氣", "我們台北"]),
            ("", &["台北我們", "台北我門", "台北"]),
            ("今天", &["天氣", "天氣", "天"]),
        ];
        for fast in [true, false] {
            let mut a = ZlmScorer::load_dir(&dir).unwrap();
            let mut b = ZlmScorer::load_dir(&dir).unwrap();
            a.fast_int8 = fast;
            b.fast_int8 = fast;
            for round in 0..2 {
                for (prefix, cands) in calls {
                    let got = a.score_texts_with_prefix(prefix, cands);
                    let want = if prefix.is_empty() {
                        b.score_texts_with_prefix_dfs("", cands)
                    } else {
                        b.score_texts_with_prefix_dfs(prefix, cands)
                    };
                    assert_eq!(got.len(), want.len());
                    for (x, y) in got.iter().zip(&want) {
                        assert_eq!(x.to_bits(), y.to_bits(), "fast={fast} round={round} prefix={prefix:?} {cands:?}: {x} vs {y}");
                    }
                    // A cold scorer must agree too (the cache never changes a score).
                    let cold = ZlmScorer::load_dir(&dir).unwrap();
                    let mut cold = cold;
                    cold.fast_int8 = fast;
                    let c = cold.score_texts_with_prefix(prefix, cands);
                    for (x, y) in got.iter().zip(&c) {
                        assert_eq!(x.to_bits(), y.to_bits(), "cold differs: fast={fast} prefix={prefix:?} {cands:?}");
                    }
                }
            }
            // next_chars reads the cache the batched scorer left behind.
            let na = a.next_chars("台北我們今天", 5);
            let nb = b.next_chars("台北我們今天", 5);
            assert_eq!(na.len(), nb.len());
            for (x, y) in na.iter().zip(&nb) {
                assert_eq!(x.0, y.0);
                assert_eq!(x.1.to_bits(), y.1.to_bits());
            }
        }
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[cfg(all(not(target_arch = "wasm32"), any(target_arch = "x86", target_arch = "x86_64")))]
    #[test]
    fn pool_row_split_is_bit_identical_to_one_thread() {
        if !is_x86_feature_detected!("avx2") {
            return;
        }
        let (rows, cols) = (1411, 512);
        let w: Vec<i8> = (0..rows * cols).map(|i| ((i * 53 + 7) % 255) as i32 - 127).map(|v| v as i8).collect();
        let scales: Vec<f32> = (0..rows).map(|r| 0.001 + (r as f32) * 0.00003).collect();
        let x: Vec<f32> = (0..cols).map(|c| ((c as f32 * 0.31).cos()) * 2.3).collect();
        let (mut xa, mut xs) = (vec![0u8; cols], vec![0i8; cols]);
        let mut serial = vec![0.0f32; rows];
        unsafe { qlinear_avx2_i8(&w, &scales, rows, cols, &x, &mut serial, &mut xa, &mut xs) };
        for threads in [2, 3, 5, 8] {
            let pool = pool::Pool::new(threads).expect("pool");
            let x_scale = quantize_act(&x, &mut xa, &mut xs);
            for _ in 0..50 {
                let mut par = vec![f32::NAN; rows];
                let out = OutPtr(par.as_mut_ptr());
                let n = pool.threads();
                let (a, b) = (&xa, &xs);
                pool.run(&|t| {
                    let chunk = (rows.div_ceil(n) + 3) & !3;
                    let (r0, r1) = ((t * chunk).min(rows), ((t + 1) * chunk).min(rows));
                    if r0 < r1 {
                        unsafe { qrows_avx2_i8(&w, &scales, cols, r0, r1, a, b, x_scale, out.ptr()) }
                    }
                });
                assert!(serial.iter().zip(&par).all(|(p, q)| p.to_bits() == q.to_bits()), "{threads} threads differ");
            }
            // Let the workers fall asleep, then wake them again.
            std::thread::sleep(std::time::Duration::from_millis(5));
            let mut par = vec![f32::NAN; rows];
            let out = OutPtr(par.as_mut_ptr());
            pool.run(&|t| {
                let n = pool.threads();
                let chunk = (rows.div_ceil(n) + 3) & !3;
                let (r0, r1) = ((t * chunk).min(rows), ((t + 1) * chunk).min(rows));
                if r0 < r1 {
                    unsafe { qrows_avx2_i8(&w, &scales, cols, r0, r1, &xa, &xs, x_scale, out.ptr()) }
                }
            });
            assert!(serial.iter().zip(&par).all(|(p, q)| p.to_bits() == q.to_bits()));
        }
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
