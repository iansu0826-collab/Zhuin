//! Sentence-level conversion: lattice over lexicon matches + beam search
//! scored by the bigram language model.

use crate::bopomofo::Syllable;
use crate::lexicon::{Lexicon, BOS, UNK};
use crate::lm::Lm;
use std::collections::{HashMap, HashSet};
use std::io::{self, BufRead, Write};

#[derive(Clone, Debug)]
pub struct Options {
    pub beam: usize,
    /// Max hypotheses kept per (position, last two words).
    pub per_state: usize,
    /// Penalty for emitting raw Bopomofo when no word matches.
    pub unk_penalty: f64,
    /// Pseudo-count added when the user commits a word / word pair.
    pub user_weight: f64,
}

impl Default for Options {
    fn default() -> Self {
        Options { beam: 64, per_state: 2, unk_penalty: 15.0, user_weight: 5.0 }
    }
}

#[derive(Clone, Debug)]
pub struct Segment {
    pub start: usize,
    pub end: usize,
    pub text: String,
}

#[derive(Clone, Debug)]
pub struct Candidate {
    pub text: String,
    pub segments: Vec<Segment>,
    pub score: f64,
}

struct Node {
    start: usize,
    end: usize,
    word: u32,
    emit: f64,
    text: Option<String>,
}

#[derive(Clone, Copy)]
struct Hyp {
    score: f64,
    node: u32,
    prev: u32,
}

const NO_NODE: u32 = u32::MAX;

pub struct Engine {
    pub lex: Lexicon,
    pub lm: Lm,
    pub opts: Options,
    user_log: Vec<(String, String, String)>,
    user_saved: usize,
}

impl Engine {
    pub fn new(lex: Lexicon, lm: Lm) -> Self {
        Engine { lex, lm, opts: Options::default(), user_log: Vec::new(), user_saved: 0 }
    }

    fn build_nodes(&self, input: &[Syllable]) -> Vec<Node> {
        let n = input.len();
        let mut nodes = Vec::new();
        let mut key: Vec<u16> = Vec::new();
        for s in 0..n {
            key.clear();
            let max = self.lex.max_len().min(n - s);
            for len in 1..=max {
                key.push(input[s + len - 1].toneless().raw());
                for &eid in self.lex.lookup(&key) {
                    let e = self.lex.entry(eid);
                    let ok = (0..len).all(|j| {
                        let t = input[s + j].tone();
                        t == 0 || t == e.reading[j].tone()
                    });
                    if ok {
                        nodes.push(Node { start: s, end: s + len, word: e.word, emit: e.lp_reading, text: None });
                    }
                }
            }
            // Fallback so every input converts, even unknown syllables.
            nodes.push(Node {
                start: s,
                end: s + 1,
                word: UNK,
                emit: -self.opts.unk_penalty,
                text: Some(input[s].to_string()),
            });
        }
        nodes
    }

    /// Convert syllables to the `n_best` most likely sentences.
    pub fn convert(&self, input: &[Syllable], n_best: usize) -> Vec<Candidate> {
        let n = input.len();
        if n == 0 || n_best == 0 {
            return Vec::new();
        }
        let nodes = self.build_nodes(input);
        let mut starts: Vec<Vec<u32>> = vec![Vec::new(); n + 1];
        for (i, nd) in nodes.iter().enumerate() {
            starts[nd.start].push(i as u32);
        }

        let mut hyps: Vec<Hyp> = vec![Hyp { score: 0.0, node: NO_NODE, prev: NO_NODE }];
        let mut beams: Vec<Vec<u32>> = vec![Vec::new(); n + 1];
        beams[0].push(0);

        let word_of = |hyps: &[Hyp], h: u32| -> u32 {
            if h == NO_NODE {
                return BOS;
            }
            let nd = hyps[h as usize].node;
            if nd == NO_NODE { BOS } else { nodes[nd as usize].word }
        };
        // (two-words-back, last word) of a hypothesis
        let ctx_of = |hyps: &[Hyp], h: u32| -> (u32, u32) {
            let prev = hyps[h as usize].prev;
            (word_of(hyps, prev), word_of(hyps, h))
        };

        for pos in 0..=n {
            let mut list = std::mem::take(&mut beams[pos]);
            list.sort_by(|&a, &b| hyps[b as usize].score.total_cmp(&hyps[a as usize].score));
            let per_state = if pos == n { usize::MAX } else { self.opts.per_state };
            let limit = if pos == n { self.opts.beam.max(n_best * 8) } else { self.opts.beam };
            let mut seen: HashMap<(u32, u32), usize> = HashMap::new();
            list.retain(|&h| {
                let c = seen.entry(ctx_of(&hyps, h)).or_default();
                *c += 1;
                *c <= per_state
            });
            list.truncate(limit);
            if pos == n {
                beams[pos] = list;
                break;
            }
            for &h in &list {
                let hy = hyps[h as usize];
                let (pw2, pw1) = ctx_of(&hyps, h);
                for &ni in &starts[pos] {
                    let nd = &nodes[ni as usize];
                    let score = hy.score + self.lm.log_prob(pw2, pw1, nd.word) + nd.emit;
                    let id = hyps.len() as u32;
                    hyps.push(Hyp { score, node: ni, prev: h });
                    beams[nd.end].push(id);
                }
            }
        }

        let mut out: Vec<Candidate> = Vec::new();
        let mut seen: HashSet<String> = HashSet::new();
        for &h in &beams[n] {
            let mut segs = Vec::new();
            let mut cur = h;
            while hyps[cur as usize].node != NO_NODE {
                let nd = &nodes[hyps[cur as usize].node as usize];
                let text = nd.text.clone().unwrap_or_else(|| self.lex.word_str(nd.word).to_string());
                segs.push(Segment { start: nd.start, end: nd.end, text });
                cur = hyps[cur as usize].prev;
            }
            segs.reverse();
            let text: String = segs.iter().map(|s| s.text.as_str()).collect();
            if seen.insert(text.clone()) {
                out.push(Candidate { text, segments: segs, score: hyps[h as usize].score });
                if out.len() == n_best {
                    break;
                }
            }
        }
        out
    }

    /// Learn from a committed sentence (list of words the user accepted).
    pub fn learn(&mut self, words: &[&str]) {
        let (mut u, mut v) = (BOS, BOS);
        for w in words {
            match self.lex.word_id(w) {
                Some(id) if id > UNK => {
                    self.lm.add_observation(u, v, id, self.opts.user_weight);
                    self.user_log.push((
                        self.lex.word_str(u).to_string(),
                        self.lex.word_str(v).to_string(),
                        w.to_string(),
                    ));
                    u = v;
                    v = id;
                }
                _ => {
                    u = v;
                    v = UNK;
                }
            }
        }
    }

    /// TSV lines for user-learning entries not yet persisted; marks them
    /// as persisted. Append the result to the user file.
    pub fn take_unsaved_user_lines(&mut self) -> String {
        let mut out = String::new();
        for (a, b, c) in &self.user_log[self.user_saved..] {
            out.push_str(&format!("{}\t{}\t{}\n", a, b, c));
        }
        self.user_saved = self.user_log.len();
        out
    }

    pub fn save_user<W: Write>(&self, mut w: W) -> io::Result<()> {
        for (a, b, c) in &self.user_log {
            writeln!(w, "{}\t{}\t{}", a, b, c)?;
        }
        Ok(())
    }

    pub fn load_user<R: BufRead>(&mut self, r: R) -> io::Result<usize> {
        let mut n = 0;
        for line in r.lines() {
            let line = line?;
            let mut it = line.split('\t');
            let (Some(a), Some(b), Some(c)) = (it.next(), it.next(), it.next()) else { continue };
            let (Some(ia), Some(ib), Some(ic)) =
                (self.lex.word_id(a), self.lex.word_id(b), self.lex.word_id(c))
            else {
                continue;
            };
            if ic > UNK {
                self.lm.add_observation(ia, ib, ic, self.opts.user_weight);
                self.user_log.push((a.to_string(), b.to_string(), c.to_string()));
                self.user_saved = self.user_log.len();
                n += 1;
            }
        }
        Ok(n)
    }
}
