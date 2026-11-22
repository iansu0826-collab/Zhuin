//! Corpus training: unigram counts into the lexicon, trigram counts into the LM.

use crate::lexicon::{Lexicon, UNK};
use crate::lm::{Lm, LmBuilder, Prune};
use std::collections::{HashMap, HashSet};
use std::io::{self, BufRead};

fn is_cjk(c: char) -> bool {
    matches!(c as u32, 0x3400..=0x4DBF | 0x4E00..=0x9FFF | 0xF900..=0xFAFF)
}

/// Train from a plain-text corpus (one paragraph/sentence per line).
///
/// A line containing ASCII spaces is treated as already word-segmented
/// (e.g. by `tools/segment_corpus.py`); otherwise greedy maximum matching
/// against the lexicon is used. Any
/// non-CJK character ends a clause. Lexicon counts are updated in place.
pub fn train<R: BufRead>(lex: &mut Lexicon, corpus: R) -> io::Result<Lm> {
    train_with(lex, corpus, Prune { min_tri: 1.0, min_bi: 1.0, min_ctx: 1.0 })
}

/// Word-frequency prior (e.g. from jieba's dictionary): `freq` by word string, mixed into the
/// unigram level with the given `weight`.
pub struct Prior {
    pub freq: HashMap<String, f64>,
    pub weight: f64,
}

/// [`train`] keeps every n-gram (suitable for small corpora); `train_with`
/// takes explicit pruning thresholds.
pub fn train_with<R: BufRead>(lex: &mut Lexicon, corpus: R, prune: Prune) -> io::Result<Lm> {
    train_full(lex, corpus, prune, None)
}

/// Like [`train_with`], optionally mixing in a word-frequency [`Prior`].
pub fn train_full<R: BufRead>(lex: &mut Lexicon, corpus: R, prune: Prune, prior: Option<&Prior>) -> io::Result<Lm> {
    train_merge(lex, corpus, prune, prior, None, None)
}

/// Like [`train_full`]; in a pre-segmented corpus, runs of single-character tokens (where the
/// segmenter did not know a word) are searched for the words in `merge` (longest first), so
/// words added to the lexicon after segmentation get their counts.
///
/// Words in `list_only` (rare characters and variants) stay in the lexicon, so they are offered
/// in candidate lists, but are counted as unknown: they are never preferred in a conversion.
pub fn train_merge<R: BufRead>(
    lex: &mut Lexicon,
    corpus: R,
    prune: Prune,
    prior: Option<&Prior>,
    merge: Option<&HashSet<String>>,
    list_only: Option<&HashSet<String>>,
) -> io::Result<Lm> {
    train_ext(lex, corpus, prune, prior, &TrainExtra { merge, list_only, primary: None, join: None })
}

/// Optional training inputs (see [`train_merge`] and [`Lexicon::apply_word_counts_by_reading_use`]).
#[derive(Default)]
pub struct TrainExtra<'a> {
    /// Words to find in runs of single-character tokens.
    pub merge: Option<&'a HashSet<String>>,
    /// Words offered in candidate lists but never counted.
    pub list_only: Option<&'a HashSet<String>>,
    /// Words to form by joining adjacent tokens of a pre-segmented corpus (up to
    /// [`JOIN_MAX_TOKENS`]; the segmenter split terms it did not know: 迴歸 係數 → 迴歸係數).
    pub join: Option<&'a HashSet<String>>,
    /// Each character's (and multi-reading word's) most common reading: with it, a single
    /// character's count is split over its readings by how it is used
    /// (see `Lexicon::apply_word_counts_by_reading_use`).
    pub primary: Option<&'a HashMap<String, Vec<crate::bopomofo::Syllable>>>,
}

/// At most this many adjacent tokens are joined into one word (see [`TrainExtra::join`]).
pub const JOIN_MAX_TOKENS: usize = 4;

/// Joins adjacent CJK tokens into the longest word of `join` (greedy, left to right).
pub fn join_tokens<'t>(tokens: &[&'t str], join: &HashSet<String>) -> Vec<std::borrow::Cow<'t, str>> {
    let mut out = Vec::with_capacity(tokens.len());
    let mut i = 0;
    while i < tokens.len() {
        let mut step = 1;
        if tokens[i].chars().all(is_cjk) {
            let mut k = JOIN_MAX_TOKENS.min(tokens.len() - i);
            while k >= 2 {
                if tokens[i..i + k].iter().all(|t| t.chars().all(is_cjk)) {
                    let w: String = tokens[i..i + k].concat();
                    if join.contains(&w) {
                        out.push(std::borrow::Cow::Owned(w));
                        step = k;
                        break;
                    }
                }
                k -= 1;
            }
        }
        if step == 1 {
            out.push(std::borrow::Cow::Borrowed(tokens[i]));
        }
        i += step;
    }
    out
}

pub fn train_ext<R: BufRead>(lex: &mut Lexicon, corpus: R, prune: Prune, prior: Option<&Prior>, extra: &TrainExtra) -> io::Result<Lm> {
    let (merge, list_only) = (extra.merge, extra.list_only);
    let hidden: HashSet<u32> = list_only
        .map(|set| set.iter().filter_map(|w| lex.word_id(w)).filter(|&id| id > UNK).collect())
        .unwrap_or_default();
    let merge_max = merge.map_or(0, |m| m.iter().map(|w| w.chars().count()).max().unwrap_or(0));
    let mut uni: HashMap<u32, f64> = HashMap::new();
    let mut builder = LmBuilder::new();

    let mut handle_clause = |mut tokens: Vec<u32>| {
        if !hidden.is_empty() {
            for w in tokens.iter_mut() {
                if hidden.contains(w) {
                    *w = UNK;
                }
            }
        }
        for &w in &tokens {
            if w != UNK {
                *uni.entry(w).or_default() += 1.0;
            }
        }
        builder.add_clause(&tokens);
    };

    for line in corpus.lines() {
        let line = line?;
        let line = line.trim();
        if line.is_empty() {
            continue;
        }
        if line.contains(' ') {
            // Pre-segmented: any token with a non-CJK character ends the
            // clause; tokens missing from the lexicon are re-segmented by
            // maximum matching so their known sub-words still count.
            let mut toks: Vec<u32> = Vec::new();
            let mut run: Vec<char> = Vec::new(); // single-character tokens in a row
            let known = |lex: &Lexicon, t: &str| lex.word_id(t).filter(|&id| id > UNK && lex.has_entries(id));
            let flush = |lex: &Lexicon, run: &mut Vec<char>, toks: &mut Vec<u32>| {
                let mut i = 0;
                while i < run.len() {
                    let mut step = 1;
                    if let Some(m) = merge {
                        for len in (2..=merge_max.min(run.len() - i)).rev() {
                            let w: String = run[i..i + len].iter().collect();
                            if m.contains(&w) {
                                if let Some(id) = known(lex, &w) {
                                    toks.push(id);
                                    step = len;
                                    break;
                                }
                            }
                        }
                    }
                    if step == 1 {
                        let c = run[i].to_string();
                        match known(lex, &c) {
                            Some(id) => toks.push(id),
                            None => toks.extend(lex.segment(&c)),
                        }
                    }
                    i += step;
                }
                run.clear();
            };
            let raw: Vec<&str> = line.split_whitespace().collect();
            let joined = extra.join.map(|j| join_tokens(&raw, j));
            let tokens: Vec<&str> = match &joined {
                Some(j) => j.iter().map(|c| c.as_ref()).collect(),
                None => raw.clone(),
            };
            for t in tokens {
                let mut cs = t.chars();
                if let (Some(c), None, true) = (cs.next(), cs.next(), merge.is_some()) {
                    if is_cjk(c) {
                        run.push(c);
                        continue;
                    }
                }
                flush(lex, &mut run, &mut toks);
                if !t.chars().all(is_cjk) {
                    if !toks.is_empty() {
                        handle_clause(std::mem::take(&mut toks));
                    }
                } else if let Some(id) = known(lex, t) {
                    toks.push(id);
                } else {
                    toks.extend(lex.segment(t));
                }
            }
            flush(lex, &mut run, &mut toks);
            if !toks.is_empty() {
                handle_clause(toks);
            }
        } else {
            let mut clause = String::new();
            for c in line.chars().chain(std::iter::once('\n')) {
                if is_cjk(c) {
                    clause.push(c);
                } else if !clause.is_empty() {
                    let toks = lex.segment(&clause);
                    handle_clause(toks);
                    clause.clear();
                }
            }
        }
    }

    match extra.primary {
        Some(primary) => {
            let chars: HashMap<String, crate::bopomofo::Syllable> =
                primary.iter().filter(|(_, r)| r.len() == 1).map(|(w, r)| (w.clone(), r[0])).collect();
            lex.apply_word_counts_by_reading_use(&uni, &chars, primary, 0.2, 0.5, 0.25, 0.00001)
        }
        None => lex.apply_word_counts(&uni),
    }
    if let Some(p) = prior {
        let mut by_id = vec![0f64; lex.num_words()];
        for (w, &f) in &p.freq {
            if let Some(id) = lex.word_id(w).filter(|&id| id > UNK && lex.has_entries(id) && !hidden.contains(&id)) {
                by_id[id as usize] = f;
            }
        }
        builder.set_prior(by_id, p.weight);
    }
    Ok(builder.build(lex, prune))
}
