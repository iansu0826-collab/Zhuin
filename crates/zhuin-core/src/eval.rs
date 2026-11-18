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
    let mut rep = Report { n_best, ..Default::default() };
    for case in cases {
        let gold: Vec<char> = case.text.chars().collect();
        if gold.len() != case.reading.len() {
            rep.skipped += 1;
            continue;
        }
        let input: Vec<Syllable> = if strip_tones {
            case.reading.iter().map(|s| s.with_tone(0)).collect()
        } else {
            case.reading.clone()
        };
        let cands = engine.convert(&input, n_best.max(1));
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
        if top.text == case.text {
            rep.top1_sentences += 1;
        }
        if cands.iter().any(|c| c.text == case.text) {
            rep.topn_sentences += 1;
        }
        if verbose && top.text != case.text {
            println!("MISS  expected: {}\n      got     : {}", case.text, top.text);
        }
    }
    rep
}
