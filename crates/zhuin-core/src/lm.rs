//! Word-level bigram language model with interpolated smoothing.

use crate::lexicon::{Lexicon, BOS};
use std::collections::HashMap;
use std::io::{self, BufRead, Write};

pub struct Lm {
    uni: Vec<f64>,
    total: f64,
    vocab: f64,
    bi: HashMap<(u32, u32), f64>,
    ctx: HashMap<u32, f64>,
    /// Disable to get a unigram-only baseline.
    pub use_bigram: bool,
    /// Interpolation strength: lambda(prev) = c(prev) / (c(prev) + k).
    pub k: f64,
    /// Additive smoothing for unigrams.
    pub alpha: f64,
}

impl Lm {
    pub fn from_lexicon(lex: &Lexicon) -> Self {
        let uni = lex.word_totals().to_vec();
        let total = uni.iter().sum();
        let vocab = uni.iter().filter(|&&c| c > 0.0).count().max(1) as f64;
        Lm { uni, total, vocab, bi: HashMap::new(), ctx: HashMap::new(), use_bigram: true, k: 5.0, alpha: 0.1 }
    }

    pub fn add_unigram(&mut self, w: u32, c: f64) {
        let w = w as usize;
        if w >= self.uni.len() {
            self.uni.resize(w + 1, 0.0);
        }
        self.uni[w] += c;
        self.total += c;
    }

    pub fn add_bigram(&mut self, prev: u32, w: u32, c: f64) {
        *self.bi.entry((prev, w)).or_default() += c;
        *self.ctx.entry(prev).or_default() += c;
    }

    pub fn bigrams(&self) -> impl Iterator<Item = (u32, u32, f64)> + '_ {
        self.bi.iter().map(|(&(a, b), &c)| (a, b, c))
    }
    pub fn num_bigrams(&self) -> usize {
        self.bi.len()
    }

    fn p_uni(&self, w: u32) -> f64 {
        let c = self.uni.get(w as usize).copied().unwrap_or(0.0);
        (c + self.alpha) / (self.total + self.alpha * self.vocab)
    }

    /// ln P(w | prev)
    pub fn log_prob(&self, prev: u32, w: u32) -> f64 {
        let pu = self.p_uni(w);
        if !self.use_bigram {
            return pu.ln();
        }
        let c_ctx = self.ctx.get(&prev).copied().unwrap_or(0.0);
        if c_ctx <= 0.0 {
            return pu.ln();
        }
        let c_bi = self.bi.get(&(prev, w)).copied().unwrap_or(0.0);
        let lambda = c_ctx / (c_ctx + self.k);
        (lambda * c_bi / c_ctx + (1.0 - lambda) * pu).ln()
    }

    /// Bigram TSV: `prev<TAB>word<TAB>count`; `<s>` is the sentence start.
    pub fn load_bigrams<R: BufRead>(&mut self, lex: &Lexicon, r: R) -> io::Result<usize> {
        let mut n = 0;
        for line in r.lines() {
            let line = line?;
            let mut it = line.split('\t');
            let (Some(a), Some(b), Some(c)) = (it.next(), it.next(), it.next()) else {
                continue;
            };
            let (Some(a), Some(b), Ok(c)) = (lex.word_id(a), lex.word_id(b), c.trim().parse::<f64>())
            else {
                continue;
            };
            self.add_bigram(a, b, c);
            n += 1;
        }
        Ok(n)
    }

    pub fn write_bigrams<W: Write>(&self, lex: &Lexicon, mut w: W) -> io::Result<()> {
        let mut rows: Vec<(&str, &str, f64)> = self
            .bi
            .iter()
            .map(|(&(a, b), &c)| (lex.word_str(a), lex.word_str(b), c))
            .collect();
        rows.sort_by(|x, y| x.0.cmp(y.0).then(x.1.cmp(y.1)));
        for (a, b, c) in rows {
            writeln!(w, "{}\t{}\t{}", a, b, c)?;
        }
        Ok(())
    }
}

pub const SENTENCE_START: u32 = BOS;
