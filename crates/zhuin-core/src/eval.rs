//! Accuracy evaluation. Test file format: `reading<TAB>expected text`,
//! one syllable per expected character.

use crate::bopomofo::{parse_reading, Syllable};
use crate::engine::Engine;
use std::fmt;
use std::io::{self, BufRead};

pub struct Case {
    pub reading: Vec<Syllable>,
    pub text: String,
}

pub fn load_cases<R: BufRead>(r: R) -> io::Result<Vec<Case>> {
    let mut cases = Vec::new();
    for line in r.lines() {
        let line = line?;
        if line.trim().is_empty() || line.starts_with('#') {
            continue;
        }
        let mut it = line.split('\t');
        let (Some(rd), Some(text)) = (it.next(), it.next()) else { continue };
        cases.push(Case { reading: parse_reading(rd), text: text.trim().to_string() });
    }
    Ok(cases)
}

#[derive(Default, Debug)]
pub struct Report {
    pub sentences: usize,
    pub skipped: usize,
    pub chars: usize,
    pub top1_sentences: usize,
    pub topn_sentences: usize,
    pub n_best: usize,
    pub correct_chars: usize,
    /// Number of maximal wrong runs in the 1-best output; each needs at
    /// least one manual candidate selection.
    pub selections: usize,
}

impl Report {
    pub fn sentence_acc(&self) -> f64 {
        ratio(self.top1_sentences, self.sentences)
    }
    pub fn char_acc(&self) -> f64 {
        ratio(self.correct_chars, self.chars)
    }
    pub fn selections_per_100_chars(&self) -> f64 {
        100.0 * ratio(self.selections, self.chars)
    }
}

fn ratio(a: usize, b: usize) -> f64 {
    if b == 0 { 0.0 } else { a as f64 / b as f64 }
}

impl fmt::Display for Report {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        writeln!(f, "sentences evaluated      : {} (skipped {})", self.sentences, self.skipped)?;
        writeln!(f, "characters               : {}", self.chars)?;
        writeln!(f, "sentence accuracy (top1) : {:.2}%", 100.0 * self.sentence_acc())?;
        writeln!(
            f,
            "sentence accuracy (top{}) : {:.2}%",
            self.n_best,
            100.0 * ratio(self.topn_sentences, self.sentences)
        )?;
        writeln!(f, "character accuracy       : {:.2}%", 100.0 * self.char_acc())?;
        write!(f, "selections / 100 chars   : {:.2}", self.selections_per_100_chars())
    }
}

pub fn evaluate(engine: &Engine, cases: &[Case], n_best: usize, strip_tones: bool, verbose: bool) -> Report {
    evaluate_shown(engine, cases, n_best, strip_tones, verbose, &|t| t.to_string())
}

/// [`evaluate`] with the results and the expected text both passed through `shown` first, as a
/// session shows them (`--tai`: 臺 as 台).
pub fn evaluate_shown(engine: &Engine, cases: &[Case], n_best: usize, strip_tones: bool, verbose: bool, shown: &dyn Fn(&str) -> String) -> Report {
    let mut rep = Report { n_best, ..Default::default() };
    for case in cases {
        let expected = shown(&case.text);
        let gold: Vec<char> = expected.chars().collect();
        if gold.len() != case.reading.len() {
            rep.skipped += 1;
            continue;
        }
        let input: Vec<Syllable> = if strip_tones {
            case.reading.iter().map(|s| s.with_tone(0)).collect()
        } else {
            case.reading.clone()
        };
        let rerank = engine.rerank.get().filter(|_| input.len() >= 2);
        let mut cands = engine.convert(&input, n_best.max(1).max(rerank.map_or(0, |r| r.nbest)));
        if rerank.is_some() {
            engine.rerank_candidates(&mut cands);
        }
        for c in cands.iter_mut() {
            c.text = shown(&c.text);
            for seg in c.segments.iter_mut() {
                seg.text = shown(&seg.text);
            }
        }
        let Some(top) = cands.first() else {
            rep.skipped += 1;
            continue;
        };

        // Per-syllable output of the 1-best result.
        let mut out: Vec<Option<char>> = vec![None; gold.len()];
        for seg in &top.segments {
            let cs: Vec<char> = seg.text.chars().collect();
            if cs.len() == seg.end - seg.start {
                for (i, c) in cs.into_iter().enumerate() {
                    out[seg.start + i] = Some(c);
                }
            }
        }
        let mut in_run = false;
        let mut ok_chars = 0;
        for (g, o) in gold.iter().zip(&out) {
            if *o == Some(*g) {
                ok_chars += 1;
                in_run = false;
            } else {
                if !in_run {
                    rep.selections += 1;
                }
                in_run = true;
            }
        }
        rep.sentences += 1;
        rep.chars += gold.len();
        rep.correct_chars += ok_chars;
        if top.text == expected {
            rep.top1_sentences += 1;
        }
        if cands.iter().any(|c| c.text == expected) {
            rep.topn_sentences += 1;
        }
        if verbose && top.text != expected {
            println!("MISS  expected: {}\n      got     : {}", expected, top.text);
        }
    }
    rep
}

/// Like [`evaluate`], but as a user typing the cases in order: each wrongly converted word is
/// corrected by choosing it from the list (a pick, and for 2+ characters the word chosen for its
/// reading), and every sentence is committed (learned). Shows how learning changes the number of
/// selections over time.
pub fn evaluate_learning(engine: &mut Engine, cases: &[Case], verbose: bool) -> Report {
    let mut rep = Report { n_best: 1, ..Default::default() };
    for case in cases {
        let gold: Vec<char> = case.text.chars().collect();
        if gold.len() != case.reading.len() {
            rep.skipped += 1;
            continue;
        }
        let Some(top) = engine.convert(&case.reading, 1).into_iter().next() else {
            rep.skipped += 1;
            continue;
        };
        let mut out: Vec<Option<char>> = vec![None; gold.len()];
        for seg in &top.segments {
            let cs: Vec<char> = seg.text.chars().collect();
            if cs.len() == seg.end - seg.start {
                for (i, c) in cs.into_iter().enumerate() {
                    out[seg.start + i] = Some(c);
                }
            }
        }
        let wrong: Vec<bool> = gold.iter().zip(&out).map(|(g, o)| *o != Some(*g)).collect();
        let mut in_run = false;
        for &w in &wrong {
            if w && !in_run {
                rep.selections += 1;
            }
            in_run = w;
        }
        rep.sentences += 1;
        rep.chars += gold.len();
        rep.correct_chars += wrong.iter().filter(|w| !**w).count();
        if top.text == case.text {
            rep.top1_sentences += 1;
        } else if verbose {
            println!("MISS  expected: {}\n      got     : {}", case.text, top.text);
        }
        // The user's corrections: the words of the sentence over wrong characters are chosen.
        let ids = engine.lex.segment(&case.text);
        let words: Vec<String> = ids.iter().map(|&id| engine.lex.word_str(id).to_string()).collect();
        let mut pos = 0;
        for w in &words {
            let n = w.chars().count();
            if pos + n <= gold.len() && wrong[pos..pos + n].iter().any(|&x| x) {
                engine.record_pick(w);
                engine.record_last_word(&case.reading[pos..pos + n], w);
            }
            pos += n;
        }
        let refs: Vec<&str> = words.iter().map(|s| s.as_str()).collect();
        engine.learn(&refs);
    }
    rep
}
