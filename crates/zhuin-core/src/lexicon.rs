//! Lexicon: words with Bopomofo readings and counts.
//!
//! TSV format (one entry per line, `#` starts a comment):
//! `word<TAB>reading<TAB>count` — reading is space separated Bopomofo with the
//! first tone unmarked (`ㄋㄧˇ ㄏㄠˇ`); `count` is optional (default 1).

use crate::bopomofo::{format_reading, parse_reading, Syllable};
use std::collections::HashMap;
use std::io::{self, BufRead, Write};

pub const BOS: u32 = 0;
pub const UNK: u32 = 1;
const NO_ALIAS: u32 = u32::MAX;

/// Extra cost (ln scale) for matching a tone-sandhi variant instead of the dictionary reading.
const ALIAS_PENALTY: f64 = -0.5;

#[derive(Clone, Debug)]
pub struct Entry {
    pub word: u32,
    pub reading: Vec<Syllable>,
    pub count: f64,
    /// log P(reading | word)
    pub lp_reading: f64,
    /// For generated tone-sandhi variants: the entry they were derived from.
    /// Aliases take part in lookup only; they are not stored in model files.
    alias_of: u32,
}

impl Entry {
    pub fn is_alias(&self) -> bool {
        self.alias_of != NO_ALIAS
    }
    /// The entry this one is a tone-sandhi alias of (itself if it is not an alias).
    pub fn source(&self, id: u32) -> u32 {
        if self.is_alias() { self.alias_of } else { id }
    }
}

fn is_yi(s: Syllable) -> bool {
    s.toneless() == Syllable::from_parts(0, 1, 0, 0) // ㄧ
}
fn is_bu(s: Syllable) -> bool {
    s.toneless() == Syllable::from_parts(1, 2, 0, 0) // ㄅㄨ
}

/// Alternative readings of `word` caused by tone sandhi of 一 (ㄧ/ㄧˊ/ㄧˋ) and 不 (ㄅㄨˊ/ㄅㄨˋ/ㄅㄨ˙):
/// people type either the dictionary tone or the pronounced one.
fn sandhi_variants(word: &str, reading: &[Syllable]) -> Vec<Vec<Syllable>> {
    let chars: Vec<char> = word.chars().collect();
    if chars.len() != reading.len() {
        return Vec::new();
    }
    let mut combos: Vec<Vec<Syllable>> = vec![Vec::new()];
    let mut varying = false;
    for (c, &syl) in chars.iter().zip(reading) {
        let tones: &[u8] = if *c == '一' && is_yi(syl) {
            &[1, 2, 4]
        } else if *c == '不' && is_bu(syl) {
            &[2, 4, 5]
        } else {
            &[]
        };
        if tones.contains(&syl.tone()) {
            varying = true;
            let mut next = Vec::new();
            for base in &combos {
                for &t in tones {
                    let mut v = base.clone();
                    v.push(syl.with_tone(t));
                    next.push(v);
                }
            }
            combos = next;
        } else {
            for v in combos.iter_mut() {
                v.push(syl);
            }
        }
        if combos.len() > 12 {
            return Vec::new();
        }
    }
    if !varying {
        return Vec::new();
    }
    combos.into_iter().filter(|v| v.as_slice() != reading).collect()
}


#[derive(Default)]
pub struct Lexicon {
    strings: Vec<String>,
    string_ids: HashMap<String, u32>,
    entries: Vec<Entry>,
    /// toneless syllable sequence -> entry ids
    index: HashMap<Vec<u16>, Vec<u32>>,
    word_entries: Vec<Vec<u32>>,
    word_total: Vec<f64>,
    max_len: usize,
    n_alias: usize,
    variants_done: usize,
}

impl Lexicon {
    pub fn new() -> Self {
        let mut l = Lexicon::default();
        l.intern("<s>");
        l.intern("<unk>");
        l
    }

    /// Register a word string (ids are assigned in call order).
    pub fn intern(&mut self, s: &str) -> u32 {
        if let Some(&id) = self.string_ids.get(s) {
            return id;
        }
        let id = self.strings.len() as u32;
        self.strings.push(s.to_string());
        self.string_ids.insert(s.to_string(), id);
        self.word_entries.push(Vec::new());
        id
    }

    pub fn word_id(&self, s: &str) -> Option<u32> {
        self.string_ids.get(s).copied()
    }
    /// True if `id` has at least one reading (is a real vocabulary word).
    pub fn has_entries(&self, id: u32) -> bool {
        !self.word_entries[id as usize].is_empty()
    }
    pub fn word_str(&self, id: u32) -> &str {
        &self.strings[id as usize]
    }
    pub fn num_words(&self) -> usize {
        self.strings.len()
    }
    /// All dictionary entries (generated tone-sandhi aliases are excluded).
    pub fn real_entries(&self) -> impl Iterator<Item = &Entry> {
        self.entries.iter().filter(|e| !e.is_alias())
    }
    /// Number of dictionary entries (aliases excluded).
    pub fn num_entries(&self) -> usize {
        self.entries.len() - self.n_alias
    }
    pub fn max_len(&self) -> usize {
        self.max_len
    }
    pub fn word_totals(&self) -> &[f64] {
        &self.word_total
    }
    pub fn entry(&self, id: u32) -> &Entry {
        &self.entries[id as usize]
    }

    /// The entry for `word` read `reading`, if there is one.
    pub fn find_entry(&self, word: u32, reading: &[Syllable]) -> Option<u32> {
        let key: Vec<u16> = reading.iter().map(|s| s.toneless().raw()).collect();
        self.lookup(&key).iter().copied().find(|&e| self.entries[e as usize].word == word && self.entries[e as usize].reading == reading)
    }

    /// Entries whose toneless reading equals `key`.
    pub fn lookup(&self, key: &[u16]) -> &[u32] {
        self.index.get(key).map(|v| v.as_slice()).unwrap_or(&[])
    }

    /// Add (or merge) an entry. Call [`Lexicon::finalize`] when done.
    pub fn add(&mut self, word: &str, reading: Vec<Syllable>, count: f64) {
        if reading.is_empty() || word.is_empty() {
            return;
        }
        let wid = self.intern(word);
        let key: Vec<u16> = reading.iter().map(|s| s.toneless().raw()).collect();
        if let Some(ids) = self.index.get(&key) {
            for &eid in ids {
                let e = &mut self.entries[eid as usize];
                if e.word == wid && e.reading == reading {
                    e.count += count;
                    return;
                }
            }
        }
        let eid = self.entries.len() as u32;
        self.max_len = self.max_len.max(reading.len());
        self.entries.push(Entry { word: wid, reading, count, lp_reading: 0.0, alias_of: NO_ALIAS });
        self.index.entry(key).or_default().push(eid);
        self.word_entries[wid as usize].push(eid);
    }

    /// Recompute per-word totals and reading probabilities, and (re)generate
    /// tone-sandhi aliases for any entries added since the last call.
    pub fn finalize(&mut self) {
        self.word_total = vec![0.0; self.strings.len()];
        for e in self.entries.iter().filter(|e| !e.is_alias()) {
            self.word_total[e.word as usize] += e.count;
        }
        for e in self.entries.iter_mut().filter(|e| !e.is_alias()) {
            let t = self.word_total[e.word as usize];
            e.lp_reading = (e.count / t).ln();
        }
        self.add_variants();
        for i in 0..self.entries.len() {
            if self.entries[i].is_alias() {
                let src = self.entries[i].alias_of as usize;
                self.entries[i].lp_reading = self.entries[src].lp_reading + ALIAS_PENALTY;
            }
        }
    }

    fn add_variants(&mut self) {
        let end = self.entries.len();
        for eid in self.variants_done..end {
            if self.entries[eid].is_alias() {
                continue;
            }
            let (word, reading) = {
                let e = &self.entries[eid];
                (e.word, e.reading.clone())
            };
            let variants = sandhi_variants(&self.strings[word as usize], &reading);
            for v in variants {
                let key: Vec<u16> = v.iter().map(|s| s.toneless().raw()).collect();
                let exists = self
                    .index
                    .get(&key)
                    .map_or(false, |ids| ids.iter().any(|&i| self.entries[i as usize].word == word && self.entries[i as usize].reading == v));
                if exists {
                    continue;
                }
                let id = self.entries.len() as u32;
                self.entries.push(Entry { word, reading: v, count: 0.0, lp_reading: 0.0, alias_of: eid as u32 });
                self.index.entry(key).or_default().push(id);
                self.n_alias += 1;
            }
        }
        self.variants_done = self.entries.len();
    }

    /// Like [`Lexicon::apply_word_counts`], but a single character's count is split over its
    /// readings by how the character is used, instead of evenly. A text corpus does not say which
    /// reading was meant, so an even split lets an archaic reading of a common character
    /// (區 ㄍㄡ, 句 ㄍㄡ) outrank the characters really read that way (溝, 勾).
    ///
    /// Evidence comes from longer words: how often the character occurs with each reading inside
    /// them (a word with several readings counts only for its `primary` one, 大家 ㄉㄚˋ ㄐㄧㄚ).
    /// A character standing alone mostly has its primary reading, so another reading gets `beta`
    /// times its in-word occurrences, a light-tone reading at least `light_floor` of the count
    /// (的 ˙ㄉㄜ, 個 ˙ㄍㄜ), the primary reading the rest but at least `primary_floor`, and every
    /// reading at least `min_share`, so that it stays in the candidate list.
    pub fn apply_word_counts_by_reading_use(
        &mut self,
        counts: &HashMap<u32, f64>,
        primary: &HashMap<String, Syllable>,
        primary_words: &HashMap<String, Vec<Syllable>>,
        beta: f64,
        primary_floor: f64,
        light_floor: f64,
        min_share: f64,
    ) {
        // How often each (character, reading) occurs inside longer words.
        let mut inside: HashMap<(char, u16), f64> = HashMap::new();
        for (&w, &c) in counts {
            let ids = &self.word_entries[w as usize];
            let word = &self.strings[w as usize];
            let chars: Vec<char> = word.chars().collect();
            if ids.is_empty() || chars.len() < 2 {
                continue;
            }
            let main = primary_words.get(word.as_str()).filter(|m| ids.iter().any(|&e| &self.entries[e as usize].reading == *m));
            for &eid in ids {
                let e = &self.entries[eid as usize];
                let share = match main {
                    Some(m) if ids.len() > 1 => {
                        if &e.reading == m { 1.0 } else { 0.0 }
                    }
                    _ => 1.0 / ids.len() as f64,
                };
                for (ch, syl) in chars.iter().zip(&e.reading) {
                    *inside.entry((*ch, syl.raw())).or_default() += c * share;
                }
            }
        }
        for (&w, &c) in counts {
            let ids = self.word_entries[w as usize].clone();
            if ids.is_empty() {
                continue;
            }
            let word = &self.strings[w as usize];
            let mut chars = word.chars();
            let mut amounts = vec![c / ids.len() as f64; ids.len()];
            if let (Some(ch), None, true) = (chars.next(), chars.next(), ids.len() > 1) {
                let reading = |eid: u32| self.entries[eid as usize].reading[0];
                let ev: Vec<f64> = ids.iter().map(|&eid| *inside.get(&(ch, reading(eid).raw())).unwrap_or(&0.0)).collect();
                let total: f64 = ev.iter().sum();
                let main = primary.get(word.as_str()).copied().filter(|&m| ids.iter().any(|&e| reading(e) == m));
                if let Some(m) = main {
                    let mut rest = c;
                    for (i, &eid) in ids.iter().enumerate() {
                        let r = reading(eid);
                        if r == m {
                            continue;
                        }
                        let mut a = (beta * ev[i]).min(c);
                        if r.tone() == 5 {
                            a = a.max(light_floor * c);
                        }
                        amounts[i] = a.max(min_share * c);
                        rest -= amounts[i];
                    }
                    for (i, &eid) in ids.iter().enumerate() {
                        if reading(eid) == m {
                            amounts[i] = rest.max(primary_floor * c);
                        }
                    }
                } else if total > 0.0 {
                    for (i, &eid) in ids.iter().enumerate() {
                        let mut share = ev[i] / total;
                        if reading(eid).tone() == 5 {
                            share = share.max(light_floor);
                        }
                        amounts[i] = c * share.max(min_share);
                    }
                }
                let sum: f64 = amounts.iter().sum();
                for a in amounts.iter_mut() {
                    *a *= c / sum;
                }
            }
            for (&eid, a) in ids.iter().zip(amounts) {
                self.entries[eid as usize].count += a;
            }
        }
        self.finalize();
    }

    /// Add corpus counts to a word, split evenly over its readings.
    pub fn apply_word_counts(&mut self, counts: &HashMap<u32, f64>) {
        for (&w, &c) in counts {
            let ids = &self.word_entries[w as usize];
            if ids.is_empty() {
                continue;
            }
            let share = c / ids.len() as f64;
            for &eid in ids.clone().iter() {
                self.entries[eid as usize].count += share;
            }
        }
        self.finalize();
    }

    pub fn load_tsv<R: BufRead>(&mut self, r: R) -> io::Result<usize> {
        let mut n = 0;
        for line in r.lines() {
            let line = line?;
            let line = line.trim();
            if line.is_empty() || line.starts_with('#') {
                continue;
            }
            let mut it = line.split('\t');
            let (Some(word), Some(reading)) = (it.next(), it.next()) else {
                continue;
            };
            let count = it.next().and_then(|c| c.trim().parse().ok()).unwrap_or(1.0);
            self.add(word, parse_reading(reading), count);
            n += 1;
        }
        self.finalize();
        Ok(n)
    }

    pub fn write_tsv<W: Write>(&self, mut w: W) -> io::Result<()> {
        let mut ids: Vec<usize> = (0..self.entries.len()).filter(|&i| !self.entries[i].is_alias()).collect();
        ids.sort_by(|&a, &b| {
            let (ea, eb) = (&self.entries[a], &self.entries[b]);
            self.word_str(ea.word)
                .cmp(self.word_str(eb.word))
                .then_with(|| ea.reading.cmp(&eb.reading))
        });
        for i in ids {
            let e = &self.entries[i];
            writeln!(w, "{}\t{}\t{}", self.word_str(e.word), format_reading(&e.reading), e.count)?;
        }
        Ok(())
    }

    /// Reading for `word`: the whole word's most frequent reading if known,
    /// otherwise the concatenation of each character's most frequent reading.
    pub fn auto_reading(&self, word: &str) -> Option<Vec<Syllable>> {
        let best = |w: &str| -> Option<Vec<Syllable>> {
            let id = self.word_id(w)?;
            self.word_entries[id as usize]
                .iter()
                .map(|&e| &self.entries[e as usize])
                .max_by(|a, b| a.count.total_cmp(&b.count))
                .map(|e| e.reading.clone())
        };
        if let Some(r) = best(word) {
            return Some(r);
        }
        let mut out = Vec::new();
        for c in word.chars() {
            let r = best(&c.to_string())?;
            out.extend(r);
        }
        if out.is_empty() { None } else { Some(out) }
    }

    /// Greedy forward-maximum-match segmentation of `text` into word ids
    /// (`UNK` for characters that start no known word).
    pub fn segment(&self, text: &str) -> Vec<u32> {
        let chars: Vec<char> = text.chars().collect();
        let mut out = Vec::new();
        let mut i = 0;
        while i < chars.len() {
            let mut matched = None;
            let max = self.max_len.min(chars.len() - i);
            for len in (1..=max).rev() {
                let s: String = chars[i..i + len].iter().collect();
                if let Some(id) = self.word_id(&s) {
                    if !self.word_entries[id as usize].is_empty() {
                        matched = Some((id, len));
                        break;
                    }
                }
            }
            match matched {
                Some((id, len)) => {
                    out.push(id);
                    i += len;
                }
                None => {
                    out.push(UNK);
                    i += 1;
                }
            }
        }
        out
    }
}
