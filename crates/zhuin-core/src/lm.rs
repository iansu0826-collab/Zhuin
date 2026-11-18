//! Word-level n-gram language model (orders 1–3) with interpolated
//! Kneser–Ney smoothing.
//!
//! * Order 3 (default): interpolated KN trigram, backing off to a KN
//!   bigram (continuation counts) and finally a continuation unigram.
//! * Order 2: interpolated absolute-discount bigram on raw counts.
//! * Order 1: unigram (continuation counts).
//!
//! Sentences are padded with two `<s>` tokens. Trigrams below a count
//! threshold can be pruned at build time; their probability mass is
//! absorbed by the lower order, while context statistics stay exact.

use crate::fxhash::FastMap;
use crate::lexicon::{Lexicon, BOS};
use std::io::{self, Read, Write};

#[derive(Clone, Copy, Default)]
struct Bi {
    /// raw count c(v,w)
    c: f32,
    /// continuation count N1+(• v w)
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

pub struct Lm {
    /// Highest n-gram order used at query time (1, 2 or 3).
    pub order: u8,
    /// Additive prior on the unigram level.
    pub alpha: f64,
    d3: f64,
    d2c: f64,
    d2r: f64,
    bi: FastMap<(u32, u32), Bi>,
    tri: FastMap<(u32, u32, u32), f32>,
    ctx2: FastMap<u32, Ctx2>,
    ctx3: FastMap<(u32, u32), Ctx3>,
    cont1: Vec<f32>,
    cont1_total: f64,
    boost: FastMap<u32, f64>,
    vocab: f64,
}

/// Accumulates raw trigram counts from a corpus.
#[derive(Default)]
pub struct LmBuilder {
    tri: FastMap<(u32, u32, u32), f32>,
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
                *self.tri.entry((u, v, w)).or_default() += 1.0;
            }
            u = v;
            v = w;
        }
    }

    pub fn num_trigrams(&self) -> usize {
        self.tri.len()
    }

    /// Compute smoothing statistics and prune trigrams with count < `min_tri`.
    pub fn build(self, lex: &Lexicon, min_tri: f32) -> Lm {
        let mut lm = Lm::empty(lex);
        let (mut n1_3, mut n2_3) = (0f64, 0f64);
        let mut cont_map: FastMap<(u32, u32), f32> = FastMap::default();

        for (&(u, v, w), &c) in &self.tri {
            let cx = lm.ctx3.entry((u, v)).or_default();
            cx.tot += c;
            cx.types += 1.0;
            *cont_map.entry((v, w)).or_default() += 1.0;
            lm.bi.entry((v, w)).or_default().c += c;
            if c == 1.0 {
                n1_3 += 1.0;
            } else if c == 2.0 {
                n2_3 += 1.0;
            }
        }
        for (&(v, w), b) in lm.bi.iter_mut() {
            b.cont = if v == BOS { b.c } else { cont_map[&(v, w)] };
        }
        let (mut n1c, mut n2c, mut n1r, mut n2r) = (0f64, 0f64, 0f64, 0f64);
        for b in lm.bi.values() {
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
        }
        lm.d3 = discount(n1_3, n2_3);
        lm.d2c = discount(n1c, n2c);
        lm.d2r = discount(n1r, n2r);
        lm.tri = self.tri.into_iter().filter(|&(_, c)| c >= min_tri).collect();
        lm.rebuild_derived();
        lm
    }
}

fn discount(n1: f64, n2: f64) -> f64 {
    if n1 + n2 <= 0.0 {
        return 0.75;
    }
    (n1 / (n1 + 2.0 * n2)).clamp(0.1, 0.95)
}

impl Lm {
    fn empty(lex: &Lexicon) -> Lm {
        let vocab = lex.word_totals().iter().filter(|&&c| c > 0.0).count().max(1) as f64;
        Lm {
            order: 3,
            alpha: 0.1,
            d3: 0.75,
            d2c: 0.75,
            d2r: 0.75,
            bi: FastMap::default(),
            tri: FastMap::default(),
            ctx2: FastMap::default(),
            ctx3: FastMap::default(),
            cont1: vec![0.0; lex.num_words()],
            cont1_total: 0.0,
            boost: FastMap::default(),
            vocab,
        }
    }

    /// A model with no n-gram data (unigram prior only).
    pub fn from_lexicon(lex: &Lexicon) -> Lm {
        let mut lm = Lm::empty(lex);
        lm.rebuild_derived();
        lm
    }

    /// Recompute `ctx2` and `cont1` from the bigram table.
    fn rebuild_derived(&mut self) {
        self.ctx2.clear();
        for c in self.cont1.iter_mut() {
            *c = 0.0;
        }
        for (&(v, w), b) in &self.bi {
            let cx = self.ctx2.entry(v).or_default();
            cx.raw_tot += b.c;
            cx.cont_tot += b.cont;
            cx.types += 1.0;
            let w = w as usize;
            if w >= self.cont1.len() {
                self.cont1.resize(w + 1, 0.0);
            }
            self.cont1[w] += 1.0;
        }
        self.cont1_total = self.cont1.iter().map(|&c| c as f64).sum();
    }

    pub fn num_bigrams(&self) -> usize {
        self.bi.len()
    }
    pub fn num_trigrams(&self) -> usize {
        self.tri.len()
    }

    fn p1(&self, w: u32) -> f64 {
        let c = self.cont1.get(w as usize).copied().unwrap_or(0.0) as f64
            + self.boost.get(&w).copied().unwrap_or(0.0);
        (c + self.alpha) / (self.cont1_total + self.alpha * self.vocab)
    }

    fn p2_cont(&self, v: u32, w: u32) -> f64 {
        let p1 = self.p1(w);
        match self.ctx2.get(&v) {
            Some(cx) if cx.cont_tot > 0.0 => {
                let cont = self.bi.get(&(v, w)).map_or(0.0, |b| b.cont) as f64;
                let d = self.d2c;
                ((cont - d).max(0.0) + d * cx.types as f64 * p1) / cx.cont_tot as f64
            }
            _ => p1,
        }
    }

    fn p2_raw(&self, v: u32, w: u32) -> f64 {
        let p1 = self.p1(w);
        match self.ctx2.get(&v) {
            Some(cx) if cx.raw_tot > 0.0 => {
                let c = self.bi.get(&(v, w)).map_or(0.0, |b| b.c) as f64;
                let d = self.d2r;
                ((c - d).max(0.0) + d * cx.types as f64 * p1) / cx.raw_tot as f64
            }
            _ => p1,
        }
    }

    fn p3(&self, u: u32, v: u32, w: u32) -> f64 {
        let lower = self.p2_cont(v, w);
        match self.ctx3.get(&(u, v)) {
            Some(cx) if cx.tot > 0.0 => {
                let c = self.tri.get(&(u, v, w)).copied().unwrap_or(0.0) as f64;
                let d = self.d3;
                ((c - d).max(0.0) + d * cx.types as f64 * lower) / cx.tot as f64
            }
            _ => lower,
        }
    }

    /// ln P(w | u, v) where `u`, `v` are the two preceding words
    /// (`BOS` padded at sentence start).
    pub fn log_prob(&self, u: u32, v: u32, w: u32) -> f64 {
        match self.order {
            1 => self.p1(w),
            2 => self.p2_raw(v, w),
            _ => self.p3(u, v, w),
        }
        .ln()
    }

    /// Record a user-committed word with its two-word history.
    pub fn add_observation(&mut self, u: u32, v: u32, w: u32, weight: f64) {
        let wt = weight as f32;
        *self.boost.entry(w).or_default() += weight;
        let new_tri = !self.tri.contains_key(&(u, v, w));
        *self.tri.entry((u, v, w)).or_default() += wt;
        let c3 = self.ctx3.entry((u, v)).or_default();
        c3.tot += wt;
        if new_tri {
            c3.types += 1.0;
        }
        let b = self.bi.entry((v, w)).or_default();
        let new_bi = b.cont == 0.0;
        b.c += wt;
        if new_bi {
            b.cont = 1.0;
        }
        let c2 = self.ctx2.entry(v).or_default();
        c2.raw_tot += wt;
        if new_bi {
            c2.cont_tot += 1.0;
            c2.types += 1.0;
            let wi = w as usize;
            if wi >= self.cont1.len() {
                self.cont1.resize(wi + 1, 0.0);
            }
            self.cont1[wi] += 1.0;
            self.cont1_total += 1.0;
        }
    }

    // ---- binary (de)serialisation -------------------------------------

    pub fn write_to<W: Write>(&self, mut w: W) -> io::Result<()> {
        for d in [self.d3, self.d2c, self.d2r] {
            w.write_all(&d.to_le_bytes())?;
        }
        w.write_all(&(self.bi.len() as u32).to_le_bytes())?;
        for (&(a, b), x) in &self.bi {
            w.write_all(&a.to_le_bytes())?;
            w.write_all(&b.to_le_bytes())?;
            w.write_all(&x.c.to_le_bytes())?;
            w.write_all(&x.cont.to_le_bytes())?;
        }
        w.write_all(&(self.tri.len() as u32).to_le_bytes())?;
        for (&(a, b, c), x) in &self.tri {
            for v in [a, b, c] {
                w.write_all(&v.to_le_bytes())?;
            }
            w.write_all(&x.to_le_bytes())?;
        }
        w.write_all(&(self.ctx3.len() as u32).to_le_bytes())?;
        for (&(a, b), x) in &self.ctx3 {
            w.write_all(&a.to_le_bytes())?;
            w.write_all(&b.to_le_bytes())?;
            w.write_all(&x.tot.to_le_bytes())?;
            w.write_all(&x.types.to_le_bytes())?;
        }
        Ok(())
    }

    pub fn read_from<R: Read>(mut r: R, lex: &Lexicon) -> io::Result<Lm> {
        let mut lm = Lm::empty(lex);
        lm.d3 = rd_f64(&mut r)?;
        lm.d2c = rd_f64(&mut r)?;
        lm.d2r = rd_f64(&mut r)?;
        for _ in 0..rd_u32(&mut r)? {
            let (a, b, c, cont) = (rd_u32(&mut r)?, rd_u32(&mut r)?, rd_f32(&mut r)?, rd_f32(&mut r)?);
            lm.bi.insert((a, b), Bi { c, cont });
        }
        for _ in 0..rd_u32(&mut r)? {
            let (a, b, c, x) = (rd_u32(&mut r)?, rd_u32(&mut r)?, rd_u32(&mut r)?, rd_f32(&mut r)?);
            lm.tri.insert((a, b, c), x);
        }
        for _ in 0..rd_u32(&mut r)? {
            let (a, b, tot, types) = (rd_u32(&mut r)?, rd_u32(&mut r)?, rd_f32(&mut r)?, rd_f32(&mut r)?);
            lm.ctx3.insert((a, b), Ctx3 { tot, types });
        }
        lm.rebuild_derived();
        Ok(lm)
    }
}

fn rd_u32<R: Read>(r: &mut R) -> io::Result<u32> {
    let mut b = [0; 4];
    r.read_exact(&mut b)?;
    Ok(u32::from_le_bytes(b))
}
fn rd_f32<R: Read>(r: &mut R) -> io::Result<f32> {
    let mut b = [0; 4];
    r.read_exact(&mut b)?;
    Ok(f32::from_le_bytes(b))
}
fn rd_f64<R: Read>(r: &mut R) -> io::Result<f64> {
    let mut b = [0; 8];
    r.read_exact(&mut b)?;
    Ok(f64::from_le_bytes(b))
}
