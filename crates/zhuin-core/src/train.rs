//! Corpus training: unigram counts into the lexicon, trigram counts into the LM.

use crate::lexicon::{Lexicon, UNK};
use crate::lm::{Lm, LmBuilder, Prune};
use std::collections::HashMap;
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

/// [`train`] keeps every n-gram (suitable for small corpora); `train_with`
/// takes explicit pruning thresholds.
pub fn train_with<R: BufRead>(lex: &mut Lexicon, corpus: R, prune: Prune) -> io::Result<Lm> {
    let mut uni: HashMap<u32, f64> = HashMap::new();
    let mut builder = LmBuilder::new();

    let mut handle_clause = |tokens: Vec<u32>| {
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
            for t in line.split_whitespace() {
                if !t.chars().all(is_cjk) {
                    if !toks.is_empty() {
                        handle_clause(std::mem::take(&mut toks));
                    }
                } else if let Some(id) = lex.word_id(t).filter(|&id| id > UNK && lex.has_entries(id)) {
                    toks.push(id);
                } else {
                    toks.extend(lex.segment(t));
                }
            }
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

    lex.apply_word_counts(&uni);
    Ok(builder.build(lex, prune))
}
