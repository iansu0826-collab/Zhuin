//! Word-level n-gram language model (orders 1–3) with interpolated
//! Kneser–Ney smoothing, stored in a compact, memory-mappable layout.
//!
//! * Order 3 (default): interpolated KN trigram, backing off to a KN
//!   bigram (continuation counts) and finally a continuation unigram.
//! * Order 2: interpolated absolute-discount bigram on raw counts.
//! * Order 1: unigram (continuation counts).
//!
//! Sentences are padded with two `<s>` tokens. N-grams below a count
//! threshold are pruned when the model is built; their probability mass
//! is absorbed by the lower order because context statistics
//! (totals / type counts) are computed *before* pruning and stored.
//!
//! # Layout of the LM section (little endian, no alignment required)
//!
//! Counts are whole numbers, stored exactly up to 2047 (13 bits) or 32767 (16 bits) and on a log
//! scale above (relative error < 0.2 % / 0.03 %): 13 bits packed with a word id (19 bits) for
//! bigrams and trigrams, 16 bits elsewhere. Word ids must be below 2^19.
//!
//! ```text
//! header (192 B): "ZHL5" | n_words u32 | d3 d2c d2r cont1_total vocab (f64 x5)
//!                 | n_bi u64 | n_ctx3 u64 | n_tri u64 | seven u64 section offsets | prior_total f64
//! ctx2   [n_words]    x 12 B : raw_tot f32, cont_tot f32, types f32
//! cont1  [n_words]    x  4 B : f32
//! bioff  [n_words+1]  x  4 B : u32 offsets into bi
//! bi     [n_bi]       x  6 B : w|q13(c) u32, q16(cont) u16             (sorted by (v, w))
//! c3off  [n_words+1]  x  4 B : u32 offsets into ctx3, by v
//! ctx3   [n_ctx3+1]   x 12 B : u u32, q16(tot) u16, q16(types) u16, tri_off u32  (sorted by (v, u))
//! tri    [n_tri]      x  4 B : w|q13(c) u32                             (sorted by ((v, u), w))
//! prior1 [n_words]    x  4 B : f32  prior mass for the unigram level (word-frequency prior,
//!                                    scaled to continuation-count units)
//! ```
//!
//! The model is immutable once built; user learning lives in a small
//! in-memory overlay that is added on top of the stored counts.

use crate::fxhash::FastMap;
use crate::lexicon::{Lexicon, BOS};
#[cfg(not(target_arch = "wasm32"))]
use memmap2::Mmap;
use std::sync::Arc;

const MAGIC: &[u8; 4] = b"ZHL5";
const HEADER: usize = 192;

/// Word ids in packed bigram / trigram entries.
const WORD_BITS: u32 = 19;
const WORD_MASK: u32 = (1 << WORD_BITS) - 1;
/// Counts are whole numbers: below `EXACT13` / `EXACT16` they are stored exactly, above on a
/// log scale up to 1e9 (relative error < 0.2 % / 0.03 %).
const EXACT13: u32 = 2048;
const EXACT16: u32 = 32768;
const MAX_COUNT: f64 = 1e9;

fn quant(x: f32, exact: u32, codes: u32) -> u32 {
    let x = x.max(0.0) as f64;
    if x < exact as f64 {
        return x.round() as u32;
    }
    let span = (codes - 1 - exact) as f64;
    let q = exact as f64 + ((x / exact as f64).ln() / (MAX_COUNT / exact as f64).ln() * span).round();
    q.min((codes - 1) as f64) as u32
}
fn dequant(q: u32, exact: u32, codes: u32) -> f32 {
    if q < exact {
        return q as f32;
    }
    let span = (codes - 1 - exact) as f64;
    (exact as f64 * ((q - exact) as f64 / span * (MAX_COUNT / exact as f64).ln()).exp()) as f32
}
fn q13(x: f32) -> u32 {
    quant(x, EXACT13, 8192)
}
fn q16(x: f32) -> u16 {
    quant(x, EXACT16, 65536) as u16
}
fn lut13() -> &'static [f32] {
    static T: std::sync::OnceLock<Vec<f32>> = std::sync::OnceLock::new();
    T.get_or_init(|| (0..8192).map(|q| dequant(q, EXACT13, 8192)).collect())
}
fn lut16() -> &'static [f32] {
    static T: std::sync::OnceLock<Vec<f32>> = std::sync::OnceLock::new();
    T.get_or_init(|| (0..65536).map(|q| dequant(q, EXACT16, 65536)).collect())
}
#[inline]
fn d13(x: u32) -> f32 {
    lut13()[(x >> WORD_BITS) as usize]
}
#[inline]
fn d16(x: u16) -> f32 {
    lut16()[x as usize]
}

/// Owned bytes or a memory-mapped file.
pub enum Backing {
    Owned(Vec<u8>),
    #[cfg(not(target_arch = "wasm32"))]
    Mapped(Mmap),
}

impl Backing {
    pub fn bytes(&self) -> &[u8] {
        match self {
            Backing::Owned(v) => v,
            #[cfg(not(target_arch = "wasm32"))]
            Backing::Mapped(m) => m,
        }
    }
}

#[derive(Clone, Copy, Default)]
struct Bi {
    c: f32,
    cont: f32,
}

#[derive(Clone, Copy, Default)]
struct Ctx2 {
    raw_tot: f32,
    cont_tot: f32,
    types: f32,
}

#[derive(Clone, Copy, Default)]
struct Ctx3 {
    tot: f32,
    types: f32,
}

/// What the model knows about the two words before a position ([`Lm::history`]): looked up once
/// for all the words tried after them.
pub struct History {
    u: u32,
    v: u32,
    ctx2: Ctx2,
    ctx3: Ctx3,
    tri: (usize, usize),
}

/// User-learning deltas applied on top of the immutable base model.
#[derive(Default)]
struct Overlay {
    tri: FastMap<(u32, u32, u32), f32>,
    ctx3: FastMap<(u32, u32), (f32, f32)>,
    bi: FastMap<(u32, u32), (f32, f32)>,
    ctx2: FastMap<u32, (f32, f32, f32)>,
    cont1: FastMap<u32, f32>,
    cont1_total: f64,
    boost: FastMap<u32, f64>,
}

/// Pruning thresholds applied when building a model.
#[derive(Clone, Copy, Debug)]
pub struct Prune {
    /// Drop trigrams seen fewer than this many times.
    pub min_tri: f32,
    /// Drop bigrams (raw count) below this.
    pub min_bi: f32,
    /// Drop trigram contexts with total count below this (clamped to
    /// `min_tri` so kept trigrams always keep their context).
    pub min_ctx: f32,
}

impl Default for Prune {
    fn default() -> Self {
        Prune { min_tri: 2.0, min_bi: 2.0, min_ctx: 2.0 }
    }
}

pub struct Lm {
    /// Highest n-gram order used at query time (1, 2 or 3).
    pub order: u8,
    /// Additive prior on the unigram level.
    pub alpha: f64,
    /// Weight of the sentence-start statistics for the *first* word (1.0 = trust them fully).
    /// An IME buffer is a phrase, not a real sentence, so the start-of-sentence distribution
    /// (headings, list items) is only partly trustworthy; the rest comes from the general unigram.
    pub start_mix: f64,
    backing: Arc<Backing>,
    start: usize,
    len: usize,
    n_words: usize,
    d3: f64,
    d2c: f64,
    d2r: f64,
    cont1_total: f64,
    vocab: f64,
    prior_total: f64,
    prior_off: usize,
    n_bi: usize,
    n_ctx3: usize,
    n_tri: usize,
    off: [usize; 7], // ctx2, cont1, bioff, bi, c3off, ctx3, tri
    ov: Overlay,
    /// Boosts for user-defined words (independent of learning; always applied).
    user_boost: FastMap<u32, f64>,
    /// Apply what was learned from the user's choices (the overlay). Off = the stored model only.
    pub use_overlay: bool,
    /// Total of the words' raw counts as contexts (≈ corpus tokens), for [`Lm::log_freq`].
    raw_total: std::sync::OnceLock<f64>,
}

#[inline]
fn u32_at(s: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(s[o..o + 4].try_into().unwrap())
}
#[inline]
fn f32_at(s: &[u8], o: usize) -> f32 {
    f32::from_le_bytes(s[o..o + 4].try_into().unwrap())
}
#[inline]
fn u16_at(s: &[u8], o: usize) -> u16 {
    u16::from_le_bytes(s[o..o + 2].try_into().unwrap())
}
#[inline]
fn u64_at(s: &[u8], o: usize) -> u64 {
    u64::from_le_bytes(s[o..o + 8].try_into().unwrap())
}
#[inline]
fn f64_at(s: &[u8], o: usize) -> f64 {
    f64::from_le_bytes(s[o..o + 8].try_into().unwrap())
}

impl Lm {
    /// Open an LM section stored at `backing[start..start+len]`.
    pub fn open(backing: Arc<Backing>, start: usize, len: usize) -> std::io::Result<Lm> {
        let bad = |m: &str| std::io::Error::new(std::io::ErrorKind::InvalidData, m.to_string());
        let all = backing.bytes();
        let end = start.checked_add(len).ok_or_else(|| bad("LM section offset overflow"))?;
        if end > all.len() || len < HEADER {
            return Err(bad("truncated LM section"));
        }
        let s = &all[start..end];
        if &s[0..4] != MAGIC {
            return Err(bad("bad LM magic"));
        }
        let to_usize = |v: u64| usize::try_from(v).map_err(|_| bad("LM field overflows usize"));
        let mut off = [0usize; 7];
        for i in 0..7 {
            off[i] = to_usize(u64_at(s, 72 + 8 * i))?;
        }
        let n_words = u32_at(s, 4) as usize;
        let d3 = f64_at(s, 8);
        let d2c = f64_at(s, 16);
        let d2r = f64_at(s, 24);
        let cont1_total = f64_at(s, 32);
        let vocab = f64_at(s, 40);
        let prior_total = f64_at(s, 136);
        if ![d3, d2c, d2r, cont1_total, vocab, prior_total].iter().all(|v| v.is_finite() && *v >= 0.0) {
            return Err(bad("invalid floating-point header field in LM"));
        }
        let n_bi = to_usize(u64_at(s, 48))?;
        let n_ctx3 = to_usize(u64_at(s, 56))?;
        let n_tri = to_usize(u64_at(s, 64))?;

        let check_range = |base: usize, count: usize, stride: usize| -> std::io::Result<usize> {
            if base < HEADER {
                return Err(bad("LM section overlaps header"));
            }
            let bytes = count.checked_mul(stride).ok_or_else(|| bad("LM section size overflow"))?;
            let section_end = base.checked_add(bytes).ok_or_else(|| bad("LM section end overflow"))?;
            if section_end > len {
                return Err(bad("LM section shorter than its header claims"));
            }
            Ok(section_end)
        };
        let n_words_plus1 = n_words.checked_add(1).ok_or_else(|| bad("n_words overflow"))?;
        let n_ctx3_plus1 = n_ctx3.checked_add(1).ok_or_else(|| bad("n_ctx3 overflow"))?;
        check_range(off[0], n_words, 12)?;
        check_range(off[1], n_words, 4)?;
        check_range(off[2], n_words_plus1, 4)?;
        check_range(off[3], n_bi, 6)?;
        check_range(off[4], n_words_plus1, 4)?;
        check_range(off[5], n_ctx3_plus1, 12)?;
        let prior_off = check_range(off[6], n_tri, 4)?;
        check_range(prior_off, n_words, 4)?;

        Ok(Lm {
            order: 3,
            alpha: 0.1,
            start_mix: 1.0,
            n_words,
            d3,
            d2c,
            d2r,
            cont1_total,
            vocab,
            prior_total,
            prior_off,
            n_bi,
            n_ctx3,
            n_tri,
            off,
            backing,
            start,
            len,
            ov: Overlay::default(),
            user_boost: FastMap::default(),
            use_overlay: true,
            raw_total: std::sync::OnceLock::new(),
        })
    }

    /// An LM with no n-gram data (unigram prior only).
    pub fn from_lexicon(lex: &Lexicon) -> Lm {
        LmBuilder::new().build(lex, Prune::default())
    }

    /// The immutable stored model bytes (user overlay not included).
    pub fn base_bytes(&self) -> &[u8] {
        &self.backing.bytes()[self.start..self.start + self.len]
    }

    pub fn num_bigrams(&self) -> usize {
        self.n_bi
    }
    pub fn num_trigrams(&self) -> usize {
        self.n_tri
    }
    pub fn num_contexts(&self) -> usize {
        self.n_ctx3
    }

    /// Build a pruned copy of this LM, dropping bigrams with raw count < `min_bi` and trigrams
    /// with count < `min_tri` while preserving exact Kneser-Ney totals, type counts, and priors.
    pub fn prune_copy(&self, min_bi: f32, min_tri: f32) -> Lm {
        let s = self.s();
        let n = self.n_words;

        // 1. Filter bigrams
        let mut bioff: Vec<u32> = Vec::with_capacity(n + 1);
        let mut bi: Vec<u8> = Vec::new();
        for v in 0..n {
            bioff.push((bi.len() / 6) as u32);
            let lo = u32_at(s, self.off[2] + 4 * v) as usize;
            let hi = u32_at(s, self.off[2] + 4 * (v + 1)) as usize;
            for i in lo..hi {
                let p = self.off[3] + 6 * i;
                let packed = u32_at(s, p);
                if d13(packed) >= min_bi {
                    bi.extend_from_slice(&s[p..p + 6]);
                }
            }
        }
        bioff.push((bi.len() / 6) as u32);
        let n_bi = bi.len() / 6;

        // 2. Filter trigrams & ctx3
        let mut c3off: Vec<u32> = Vec::with_capacity(n + 1);
        let mut ctx3: Vec<u8> = Vec::new();
        let mut tri: Vec<u8> = Vec::new();
        for v in 0..n {
            c3off.push((ctx3.len() / 12) as u32);
            if min_tri.is_finite() {
                let clo = u32_at(s, self.off[4] + 4 * v) as usize;
                let chi = u32_at(s, self.off[4] + 4 * (v + 1)) as usize;
                for ci in clo..chi {
                    let cp = self.off[5] + 12 * ci;
                    let tlo = u32_at(s, cp + 8) as usize;
                    let thi = u32_at(s, cp + 12 + 8) as usize;
                    let new_tri_start = (tri.len() / 4) as u32;
                    let mut kept = 0usize;
                    for ti in tlo..thi {
                        let tp = self.off[6] + 4 * ti;
                        let packed = u32_at(s, tp);
                        if d13(packed) >= min_tri {
                            tri.extend_from_slice(&s[tp..tp + 4]);
                            kept += 1;
                        }
                    }
                    if kept > 0 {
                        ctx3.extend_from_slice(&s[cp..cp + 8]);
                        ctx3.extend_from_slice(&new_tri_start.to_le_bytes());
                    }
                }
            }
        }
        c3off.push((ctx3.len() / 12) as u32);
        let n_ctx3 = ctx3.len() / 12;
        let n_tri = tri.len() / 4;
        // Sentinel ctx3 entry holding total tri count
        ctx3.extend_from_slice(&0u32.to_le_bytes());
        ctx3.extend_from_slice(&0u16.to_le_bytes());
        ctx3.extend_from_slice(&0u16.to_le_bytes());
        ctx3.extend_from_slice(&(n_tri as u32).to_le_bytes());

        // 3. Assemble ZHL5 binary
        let o0 = HEADER;
        let o1 = o0 + n * 12;
        let o2 = o1 + n * 4;
        let o3 = o2 + (n + 1) * 4;
        let o4 = o3 + bi.len();
        let o5 = o4 + (n + 1) * 4;
        let o6 = o5 + ctx3.len();
        let total = o6 + tri.len() + n * 4;

        let mut out = Vec::with_capacity(total);
        out.extend_from_slice(MAGIC);
        out.extend_from_slice(&(n as u32).to_le_bytes());
        for &f in &[self.d3, self.d2c, self.d2r, self.cont1_total, self.vocab] {
            out.extend_from_slice(&f.to_le_bytes());
        }
        out.extend_from_slice(&(n_bi as u64).to_le_bytes());
        out.extend_from_slice(&(n_ctx3 as u64).to_le_bytes());
        out.extend_from_slice(&(n_tri as u64).to_le_bytes());
        for &o in &[o0, o1, o2, o3, o4, o5, o6] {
            out.extend_from_slice(&(o as u64).to_le_bytes());
        }
        out.extend_from_slice(&self.prior_total.to_le_bytes());
        out.resize(HEADER, 0);

        out.extend_from_slice(&s[self.off[0]..self.off[0] + n * 12]);
        out.extend_from_slice(&s[self.off[1]..self.off[1] + n * 4]);
        for x in bioff {
            out.extend_from_slice(&x.to_le_bytes());
        }
        out.extend_from_slice(&bi);
        for x in c3off {
            out.extend_from_slice(&x.to_le_bytes());
        }
        out.extend_from_slice(&ctx3);
        out.extend_from_slice(&tri);
        out.extend_from_slice(&s[self.prior_off..self.prior_off + n * 4]);

        let len = out.len();
        Lm::open(Arc::new(Backing::Owned(out)), 0, len).expect("pruned LM must be valid")
    }

    #[inline]
    fn s(&self) -> &[u8] {
        &self.backing.bytes()[self.start..self.start + self.len]
    }

    fn ctx2(&self, v: u32) -> Ctx2 {
        let mut c = Ctx2::default();
        if (v as usize) < self.n_words {
            let o = self.off[0] + 12 * v as usize;
            let s = self.s();
            c = Ctx2 { raw_tot: f32_at(s, o), cont_tot: f32_at(s, o + 4), types: f32_at(s, o + 8) };
        }
        if let Some(&(a, b, t)) = self.ov.ctx2.get(&v).filter(|_| self.use_overlay) {
            c.raw_tot += a;
            c.cont_tot += b;
            c.types += t;
        }
        c
    }

    fn cont1(&self, w: u32) -> f64 {
        let mut c = 0.0;
        if (w as usize) < self.n_words {
            c = f32_at(self.s(), self.off[1] + 4 * w as usize) as f64;
        }
        c + if self.use_overlay { self.ov.cont1.get(&w).copied().unwrap_or(0.0) as f64 } else { 0.0 }
    }

    fn bi_with_overlay(&self, v: u32, w: u32, include_overlay: bool) -> Bi {
        let mut b = Bi::default();
        if (v as usize) < self.n_words {
            let s = self.s();
            let mut lo = u32_at(s, self.off[2] + 4 * v as usize) as usize;
            let mut hi = (u32_at(s, self.off[2] + 4 * (v as usize + 1)) as usize).min(self.n_bi);
            while lo < hi {
                let mid = lo + (hi - lo) / 2;
                let o = self.off[3] + 6 * mid;
                let x = u32_at(s, o);
                let k = x & WORD_MASK;
                if k < w {
                    lo = mid + 1;
                } else if k > w {
                    hi = mid;
                } else {
                    b = Bi { c: d13(x), cont: d16(u16_at(s, o + 4)) };
                    break;
                }
            }
        }
        if include_overlay {
            if let Some(&(c, cont)) = self.ov.bi.get(&(v, w)) {
                b.c += c;
                b.cont += cont;
            }
        }
        b
    }

    fn bi(&self, v: u32, w: u32) -> Bi {
        self.bi_with_overlay(v, w, self.use_overlay)
    }

    /// Context stats plus the stored trigram range for `(u, v)`.
    fn ctx3(&self, u: u32, v: u32) -> (Ctx3, usize, usize) {
        let s = self.s();
        let mut c = Ctx3::default();
        let (mut ts, mut te) = (0, 0);
        if (v as usize) < self.n_words {
            let mut lo = u32_at(s, self.off[4] + 4 * v as usize) as usize;
            let mut hi = (u32_at(s, self.off[4] + 4 * (v as usize + 1)) as usize).min(self.n_ctx3);
            while lo < hi {
                let mid = lo + (hi - lo) / 2;
                let o = self.off[5] + 12 * mid;
                let k = u32_at(s, o);
                if k < u {
                    lo = mid + 1;
                } else if k > u {
                    hi = mid;
                } else {
                    c = Ctx3 { tot: d16(u16_at(s, o + 4)), types: d16(u16_at(s, o + 6)) };
                    ts = (u32_at(s, o + 8) as usize).min(self.n_tri);
                    te = (u32_at(s, o + 12 + 8) as usize).min(self.n_tri);
                    if ts > te {
                        ts = te;
                    }
                    break;
                }
            }
        }
        if let Some(&(t, ty)) = self.ov.ctx3.get(&(u, v)).filter(|_| self.use_overlay) {
            c.tot += t;
            c.types += ty;
        }
        (c, ts, te)
    }

    fn tri_in_with_overlay(&self, ts: usize, te: usize, u: u32, v: u32, w: u32, include_overlay: bool) -> f32 {
        let s = self.s();
        let (mut lo, mut hi) = (ts.min(self.n_tri), te.min(self.n_tri));
        let mut c = 0.0;
        while lo < hi {
            let mid = lo + (hi - lo) / 2;
            let x = u32_at(s, self.off[6] + 4 * mid);
            let k = x & WORD_MASK;
            if k < w {
                lo = mid + 1;
            } else if k > w {
                hi = mid;
            } else {
                c = d13(x);
                break;
            }
        }
        c + if include_overlay { self.ov.tri.get(&(u, v, w)).copied().unwrap_or(0.0) } else { 0.0 }
    }

    fn tri_in(&self, ts: usize, te: usize, u: u32, v: u32, w: u32) -> f32 {
        self.tri_in_with_overlay(ts, te, u, v, w, self.use_overlay)
    }

    /// Words seen after `v`, with their (raw) bigram counts, user learning included; unsorted.
    pub fn successors(&self, v: u32) -> Vec<(u32, f32)> {
        let mut out: Vec<(u32, f32)> = Vec::new();
        if (v as usize) < self.n_words {
            let s = self.s();
            let lo = u32_at(s, self.off[2] + 4 * v as usize) as usize;
            let hi = (u32_at(s, self.off[2] + 4 * (v as usize + 1)) as usize).min(self.n_bi);
            if lo < hi {
                out.reserve(hi - lo);
                for i in lo..hi {
                    let x = u32_at(s, self.off[3] + 6 * i);
                    out.push((x & WORD_MASK, d13(x)));
                }
            }
        }
        if self.use_overlay {
            for (&(a, w), &(c, _)) in &self.ov.bi {
                if a == v {
                    match out.iter_mut().find(|(x, _)| *x == w) {
                        Some(e) => e.1 += c,
                        None => out.push((w, c)),
                    }
                }
            }
        }
        out
    }

    /// ln of the word's share of the frequency prior (0 when the model has no prior).
    /// Words the prior does not know get a floor equal to a very rare word.
    pub fn log_prior(&self, w: u32) -> f64 {
        if self.prior_total <= 0.0 {
            return 0.0;
        }
        const FLOOR: f64 = 3e-8;
        (self.prior1(w) / self.prior_total).max(FLOOR).ln()
    }

    fn prior1(&self, w: u32) -> f64 {
        if (w as usize) < self.n_words {
            f32_at(self.s(), self.prior_off + 4 * w as usize) as f64
        } else {
            0.0
        }
    }

    /// P(w) whatever precedes it, for [`Lm::log_prob_in`].
    pub fn p1(&self, w: u32) -> f64 {
        self.p1b(w, true)
    }

    /// `boost`: include the user words' pseudo-frequency (see [`Lm::add_boost`]).
    fn p1b(&self, w: u32, boost: bool) -> f64 {
        let user = if boost { self.user_boost.get(&w).copied().unwrap_or(0.0).max(0.0) } else { 0.0 };
        let learned = if self.use_overlay { self.ov.boost.get(&w).copied().unwrap_or(0.0).max(0.0) } else { 0.0 };
        let learned_total = if self.use_overlay { self.ov.cont1_total.max(0.0) } else { 0.0 };
        let c = self.cont1(w).max(0.0) + self.prior1(w).max(0.0) + user + learned;
        let denom = (self.cont1_total + self.prior_total + learned_total + self.alpha * self.vocab).max(1e-30);
        let p = (c + self.alpha).max(1e-30) / denom;
        if p.is_finite() && p > 0.0 { p } else { 1e-30 }
    }

    pub fn history(&self, u: u32, v: u32) -> History {
        let (ctx3, from, to) = self.ctx3(u, v);
        History { u, v, ctx2: self.ctx2(v), ctx3, tri: (from, to) }
    }

    fn p2_cont(&self, h: &History, w: u32, p1: f64) -> f64 {
        let cx = h.ctx2;
        if cx.cont_tot > 0.0 {
            let cont = self.bi(h.v, w).cont as f64;
            let d = self.d2c;
            ((cont - d).max(0.0) + d * cx.types as f64 * p1) / cx.cont_tot as f64
        } else {
            p1
        }
    }

    fn p2_raw(&self, v: u32, w: u32) -> f64 {
        let p1 = self.p1(w);
        let cx = self.ctx2(v);
        if cx.raw_tot > 0.0 {
            let c = self.bi(v, w).c as f64;
            let d = self.d2r;
            ((c - d).max(0.0) + d * cx.types as f64 * p1) / cx.raw_tot as f64
        } else {
            p1
        }
    }

    fn p3(&self, h: &History, w: u32, p1: f64) -> f64 {
        let lower = self.p2_cont(h, w, p1);
        let cx = h.ctx3;
        if cx.tot > 0.0 {
            let c = self.tri_in(h.tri.0, h.tri.1, h.u, h.v, w) as f64;
            let d = self.d3;
            ((c - d).max(0.0) + d * cx.types as f64 * lower) / cx.tot as f64
        } else {
            lower
        }
    }

    /// ln P(w | u, v) where `u`, `v` are the two preceding words
    /// (`BOS` padded at sentence start).
    pub fn log_prob(&self, u: u32, v: u32, w: u32) -> f64 {
        match self.order {
            1 => self.p1(w).ln(),
            2 => self.p2_raw(v, w).ln(),
            _ => self.log_prob_in(&self.history(u, v), w, self.p1(w)),
        }
    }

    /// [`Lm::log_prob`] after the words of `h`; `p1` is [`Lm::p1`] of `w`.
    pub fn log_prob_in(&self, h: &History, w: u32, p1: f64) -> f64 {
        if self.order < 3 {
            return self.log_prob(h.u, h.v, w);
        }
        let p3 = self.p3(h, w, p1);
        if h.u == BOS && h.v == BOS && self.start_mix < 1.0 {
            (self.start_mix * p3 + (1.0 - self.start_mix) * p1).ln()
        } else {
            p3.ln()
        }
    }

    /// ln P(w | u, v) from the corpus and learning only, without the user words' boost: how
    /// much the context itself supports a word.
    pub fn log_prob_unboosted(&self, u: u32, v: u32, w: u32) -> f64 {
        if self.order < 3 {
            return self.log_prob(u, v, w);
        }
        self.p3(&self.history(u, v), w, self.p1b(w, false)).ln()
    }

    /// How often the word occurs in the corpus (its count as a context).
    pub fn count(&self, w: u32) -> f64 {
        self.ctx2(w).raw_tot as f64
    }

    /// ln of the word's share of the corpus by its own count (how often it occurs, whatever
    /// precedes it): the baseline against which a context's preference for a word is measured.
    /// Unlike the Kneser–Ney unigram this does not shrink words that follow few others (個).
    pub fn log_freq(&self, w: u32) -> f64 {
        let total = *self.raw_total.get_or_init(|| {
            let s = self.s();
            (0..self.n_words).map(|v| f32_at(s, self.off[0] + 12 * v) as f64).sum::<f64>().max(1.0)
        });
        ((self.count(w) + 0.5) / total).ln()
    }

    /// ln P(w) for a syllable typed on its own with nothing before it: such a character is
    /// rarely the start of a sentence, so the start-of-sentence distribution (which favours
    /// 李, 各 …) gets only the weight `lone_mix` and the general unigram the rest.
    pub fn log_prob_lone(&self, w: u32, lone_mix: f64) -> f64 {
        if self.order < 3 {
            return self.log_prob(BOS, BOS, w);
        }
        let p1 = self.p1(w);
        (lone_mix * self.p3(&self.history(BOS, BOS), w, p1) + (1.0 - lone_mix) * p1).ln()
    }

    /// Add a unigram boost (pseudo-frequency) for a word, e.g. a user word.
    /// Drop the boost of a user word that was deleted.
    pub fn remove_boost(&mut self, w: u32) {
        self.user_boost.remove(&w);
    }

    /// Forget everything learned from the user's sentences (user words are kept).
    pub fn clear_overlay(&mut self) {
        self.ov = Overlay::default();
    }

    pub fn add_boost(&mut self, w: u32, weight: f64) {
        if !weight.is_finite() || weight <= 0.0 {
            return;
        }
        *self.user_boost.entry(w).or_default() += weight;
    }

    /// Record a user-committed word with its two-word history.
    pub fn add_observation(&mut self, u: u32, v: u32, w: u32, weight: f64) {
        if !weight.is_finite() || weight <= 0.0 {
            return;
        }
        let wt = weight as f32;
        *self.ov.boost.entry(w).or_default() += weight;
        let (_, ts, te) = self.ctx3(u, v);
        // Always include existing overlay entries when checking novelty, even if `use_overlay` is
        // temporarily false (e.g., loading or rebuilding overlay while learning is paused).
        let new_tri = self.tri_in_with_overlay(ts, te, u, v, w, true) <= 0.0;
        *self.ov.tri.entry((u, v, w)).or_default() += wt;
        let c3 = self.ov.ctx3.entry((u, v)).or_default();
        c3.0 += wt;
        if new_tri {
            c3.1 += 1.0;
        }
        let new_bi = self.bi_with_overlay(v, w, true).cont <= 0.0;
        let b = self.ov.bi.entry((v, w)).or_default();
        b.0 += wt;
        if new_bi {
            b.1 += 1.0;
        }
        let c2 = self.ov.ctx2.entry(v).or_default();
        c2.0 += wt;
        if new_bi {
            c2.1 += 1.0;
            c2.2 += 1.0;
            *self.ov.cont1.entry(w).or_default() += 1.0;
            self.ov.cont1_total += 1.0;
        }
    }
}

/// Raw trigram counts, in shards (so that growing a table never needs room for a second copy of
/// all counts) with the three word ids packed into 63 bits stored as two u32 (12 bytes an entry
/// with the f32 count).
const TRI_SHARDS: usize = 64;

#[derive(Default)]
struct TriCounts {
    shards: Vec<FastMap<[u32; 2], f32>>,
}

impl TriCounts {
    fn pack(u: u32, v: u32, w: u32) -> [u32; 2] {
        debug_assert!(u < 1 << 21 && v < 1 << 21 && w < 1 << 21);
        let k = ((u as u64) << 42) | ((v as u64) << 21) | w as u64;
        [(k >> 32) as u32, k as u32]
    }
    fn unpack(k: [u32; 2]) -> (u32, u32, u32) {
        let k = ((k[0] as u64) << 32) | k[1] as u64;
        ((k >> 42) as u32, ((k >> 21) & 0x1F_FFFF) as u32, (k & 0x1F_FFFF) as u32)
    }
    fn add(&mut self, u: u32, v: u32, w: u32) {
        if self.shards.is_empty() {
            self.shards = (0..TRI_SHARDS).map(|_| FastMap::default()).collect();
        }
        let shard = (v as usize ^ (w as usize).wrapping_mul(31)) % TRI_SHARDS;
        *self.shards[shard].entry(Self::pack(u, v, w)).or_default() += 1.0;
    }
    fn len(&self) -> usize {
        self.shards.iter().map(|m| m.len()).sum()
    }
    fn iter(&self) -> impl Iterator<Item = ((u32, u32, u32), f32)> + '_ {
        self.shards.iter().flat_map(|m| m.iter().map(|(&k, &c)| (Self::unpack(k), c)))
    }
    fn into_iter(self) -> impl Iterator<Item = ((u32, u32, u32), f32)> {
        self.shards.into_iter().flat_map(|m| m.into_iter().map(|(k, c)| (Self::unpack(k), c)))
    }
}

/// Accumulates raw trigram counts from a corpus.
#[derive(Default)]
pub struct LmBuilder {
    tri: TriCounts,
    prior: Vec<f64>,
    prior_weight: f64,
}

fn discount(n1: f64, n2: f64) -> f64 {
    if n1 + n2 <= 0.0 {
        return 0.75;
    }
    (n1 / (n1 + 2.0 * n2)).clamp(0.1, 0.95)
}

impl LmBuilder {
    pub fn new() -> Self {
        Self::default()
    }

    /// Add one clause of word ids (no sentence markers). N-grams whose
    /// *target* is `UNK` are skipped, but `UNK` may appear in histories.
    pub fn add_clause(&mut self, tokens: &[u32]) {
        let (mut u, mut v) = (BOS, BOS);
        for &w in tokens {
            if w != crate::lexicon::UNK {
                self.tri.add(u, v, w);
            }
            u = v;
            v = w;
        }
    }

    /// Word-frequency prior, indexed by word id (e.g. from a large general-purpose
    /// frequency list). `weight` is the fraction of unigram probability mass given to
    /// the prior (0.5 = as much mass as the corpus-derived continuation counts).
    pub fn set_prior(&mut self, freq_by_word_id: Vec<f64>, weight: f64) {
        self.prior = freq_by_word_id;
        self.prior_weight = weight;
    }

    pub fn num_trigrams(&self) -> usize {
        self.tri.len()
    }

    /// Compute smoothing statistics, prune, and emit the compact model.
    pub fn build(self, lex: &Lexicon, prune: Prune) -> Lm {
        let n_words = lex.num_words();
        let vocab = lex.word_totals().iter().filter(|&&c| c > 0.0).count().max(1) as f64;
        let min_ctx = prune.min_ctx.min(prune.min_tri);

        // Full statistics (before pruning).
        let mut ctx3: FastMap<(u32, u32), Ctx3> = FastMap::default();
        let mut bi: FastMap<(u32, u32), Bi> = FastMap::default();
        let mut cont_map: FastMap<(u32, u32), f32> = FastMap::default();
        let (mut n1_3, mut n2_3) = (0f64, 0f64);
        for ((u, v, w), c) in self.tri.iter() {
            let cx = ctx3.entry((u, v)).or_default();
            cx.tot += c;
            cx.types += 1.0;
            *cont_map.entry((v, w)).or_default() += 1.0;
            bi.entry((v, w)).or_default().c += c;
            if c == 1.0 {
                n1_3 += 1.0;
            } else if c == 2.0 {
                n2_3 += 1.0;
            }
        }
        for (&(v, w), b) in bi.iter_mut() {
            b.cont = if v == BOS { b.c } else { cont_map[&(v, w)] };
        }
        drop(cont_map);

        let (mut n1c, mut n2c, mut n1r, mut n2r) = (0f64, 0f64, 0f64, 0f64);
        let mut ctx2 = vec![Ctx2::default(); n_words];
        let mut cont1 = vec![0f32; n_words];
        for (&(v, w), b) in &bi {
            match b.cont as u32 {
                1 => n1c += 1.0,
                2 => n2c += 1.0,
                _ => {}
            }
            match b.c as u32 {
                1 => n1r += 1.0,
                2 => n2r += 1.0,
                _ => {}
            }
            let cx = &mut ctx2[v as usize];
            cx.raw_tot += b.c;
            cx.cont_tot += b.cont;
            cx.types += 1.0;
            cont1[w as usize] += 1.0;
        }
        let d3 = discount(n1_3, n2_3);
        let d2c = discount(n1c, n2c);
        let d2r = discount(n1r, n2r);
        let cont1_total: f64 = cont1.iter().map(|&c| c as f64).sum();
        // Prior mass per word, in continuation-count units.
        let mut prior1 = vec![0f32; n_words];
        let mut prior_total = 0f64;
        let psum: f64 = self.prior.iter().take(n_words).filter(|&&f| f > 0.0).sum();
        if psum > 0.0 && self.prior_weight > 0.0 {
            for (w, &f) in self.prior.iter().take(n_words).enumerate() {
                if f > 0.0 {
                    let v = self.prior_weight * cont1_total * f / psum;
                    prior1[w] = v as f32;
                    prior_total += v as f32 as f64;
                }
            }
        }

        // Kept entries, sorted.
        let mut bis: Vec<(u32, u32, f32, f32)> = bi
            .iter()
            .filter(|(_, b)| b.c >= prune.min_bi)
            .map(|(&(v, w), b)| (v, w, b.c, b.cont))
            .collect();
        drop(bi);
        bis.sort_unstable_by_key(|&(v, w, _, _)| (v, w));

        assert!(n_words <= WORD_MASK as usize + 1, "too many words for the model format ({n_words})");
        // Contexts and trigrams sorted by (v, u), then w: contexts of the same v are contiguous.
        let mut tris: Vec<(u64, u32, f32)> = self
            .tri
            .into_iter()
            .filter(|&(_, c)| c >= prune.min_tri)
            .map(|((u, v, w), c)| ((((v as u64) << 32) | u as u64), w, c))
            .collect();
        tris.sort_unstable_by_key(|&(k, w, _)| (k, w));
        let mut ctxs: Vec<(u64, Ctx3)> = ctx3
            .into_iter()
            .filter(|(_, c)| c.tot >= min_ctx)
            .map(|((u, v), c)| ((((v as u64) << 32) | u as u64), c))
            .collect();
        ctxs.sort_unstable_by_key(|&(k, _)| k);

        // Serialise.
        let mut out: Vec<u8> = vec![0; HEADER];
        let mut off = [0usize; 7];
        off[0] = out.len();
        for c in &ctx2 {
            out.extend_from_slice(&c.raw_tot.to_le_bytes());
            out.extend_from_slice(&c.cont_tot.to_le_bytes());
            out.extend_from_slice(&c.types.to_le_bytes());
        }
        off[1] = out.len();
        for c in &cont1 {
            out.extend_from_slice(&c.to_le_bytes());
        }
        off[2] = out.len();
        let mut bioff = vec![0u32; n_words + 1];
        for &(v, _, _, _) in &bis {
            bioff[v as usize + 1] += 1;
        }
        for i in 0..n_words {
            bioff[i + 1] += bioff[i];
        }
        for o in &bioff {
            out.extend_from_slice(&o.to_le_bytes());
        }
        off[3] = out.len();
        for &(_, w, c, cont) in &bis {
            out.extend_from_slice(&(w | (q13(c) << WORD_BITS)).to_le_bytes());
            out.extend_from_slice(&q16(cont).to_le_bytes());
        }
        off[4] = out.len();
        let mut c3off = vec![0u32; n_words + 1];
        for &(k, _) in &ctxs {
            c3off[(k >> 32) as usize + 1] += 1;
        }
        for i in 0..n_words {
            c3off[i + 1] += c3off[i];
        }
        for o in &c3off {
            out.extend_from_slice(&o.to_le_bytes());
        }
        // Trigram offsets per context (merge-join of two sorted lists).
        off[5] = out.len();
        let mut ti = 0usize;
        for &(k, c) in &ctxs {
            while ti < tris.len() && tris[ti].0 < k {
                ti += 1; // trigram whose context was dropped (cannot happen when min_ctx<=min_tri)
            }
            out.extend_from_slice(&(k as u32).to_le_bytes()); // u
            out.extend_from_slice(&q16(c.tot).to_le_bytes());
            out.extend_from_slice(&q16(c.types).to_le_bytes());
            out.extend_from_slice(&(ti as u32).to_le_bytes());
            while ti < tris.len() && tris[ti].0 == k {
                ti += 1;
            }
        }
        // Sentinel.
        out.extend_from_slice(&u32::MAX.to_le_bytes());
        out.extend_from_slice(&0u16.to_le_bytes());
        out.extend_from_slice(&0u16.to_le_bytes());
        out.extend_from_slice(&(tris.len() as u32).to_le_bytes());
        off[6] = out.len();
        for &(_, w, c) in &tris {
            out.extend_from_slice(&(w | (q13(c) << WORD_BITS)).to_le_bytes());
        }
        for p in &prior1 {
            out.extend_from_slice(&p.to_le_bytes());
        }

        // Header.
        out[0..4].copy_from_slice(MAGIC);
        out[4..8].copy_from_slice(&(n_words as u32).to_le_bytes());
        for (i, d) in [d3, d2c, d2r, cont1_total, vocab].iter().enumerate() {
            out[8 + 8 * i..16 + 8 * i].copy_from_slice(&d.to_le_bytes());
        }
        out[48..56].copy_from_slice(&(bis.len() as u64).to_le_bytes());
        out[56..64].copy_from_slice(&(ctxs.len() as u64).to_le_bytes());
        out[64..72].copy_from_slice(&(tris.len() as u64).to_le_bytes());
        for (i, o) in off.iter().enumerate() {
            out[72 + 8 * i..80 + 8 * i].copy_from_slice(&(*o as u64).to_le_bytes());
        }
        out[136..144].copy_from_slice(&prior_total.to_le_bytes());
        let len = out.len();
        Lm::open(Arc::new(Backing::Owned(out)), 0, len).expect("freshly built LM is valid")
    }
}
