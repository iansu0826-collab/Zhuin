//! Corpus training: unigram counts into the lexicon, bigram counts into the LM.

use crate::lexicon::{Lexicon, BOS, UNK};
use crate::lm::Lm;
use std::collections::HashMap;
use std::io::{self, BufRead};

fn is_cjk(c: char) -> bool {
    matches!(c as u32, 0x3400..=0x4DBF | 0x4E00..=0x9FFF | 0xF900..=0xFAFF)
}

/// Train from a plain-text corpus (one paragraph/sentence per line).
///
/// A line containing ASCII spaces is treated as already word-segmented;
/// otherwise greedy maximum matching against the lexicon is used. Any
/// non-CJK character ends a clause. Lexicon counts are updated in place.
pub fn train<R: BufRead>(lex: &mut Lexicon, corpus: R) -> io::Result<Lm> {
    let mut uni: HashMap<u32, f64> = HashMap::new();
    let mut bi: HashMap<(u32, u32), f64> = HashMap::new();

    let mut handle_clause = |lex: &Lexicon, tokens: Vec<u32>| {
        let mut prev = BOS;
        for w in tokens {
            if w != UNK {
                *uni.entry(w).or_default() += 1.0;
                if prev != UNK {
                    *bi.entry((prev, w)).or_default() += 1.0;
                }
            }
            prev = w;
        }
        let _ = lex;
    };

    for line in corpus.lines() {
        let line = line?;
        let line = line.trim();
        if line.is_empty() {
            continue;
        }
        if line.contains(' ') {
            let toks: Vec<u32> = line
                .split_whitespace()
                .map(|t| lex.word_id(t).filter(|&id| id > UNK).unwrap_or(UNK))
                .collect();
            handle_clause(lex, toks);
        } else {
            let mut clause = String::new();
            for c in line.chars().chain(std::iter::once('\n')) {
                if is_cjk(c) {
                    clause.push(c);
                } else if !clause.is_empty() {
                    let toks = lex.segment(&clause);
                    handle_clause(lex, toks);
                    clause.clear();
                }
            }
        }
    }

    lex.apply_word_counts(&uni);
    let mut lm = Lm::from_lexicon(lex);
    for ((a, b), c) in bi {
        lm.add_bigram(a, b, c);
    }
    Ok(lm)
}
