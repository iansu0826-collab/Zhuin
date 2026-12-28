//! Lexicon: words with Bopomofo readings and counts.
//!
//! TSV format (one entry per line, `#` starts a comment):
//! `word<TAB>reading<TAB>count` — reading is space separated Bopomofo with the
//! first tone unmarked (`ㄋㄧˇ ㄏㄠˇ`); `count` is optional (default 1).

use crate::bopomofo::{format_reading, parse_reading, Syllable};
use std::borrow::Cow;
use std::collections::HashMap;
use std::ops::Range;
use std::io::{self, BufRead, Write};

pub const BOS: u32 = 0;
pub const UNK: u32 = 1;
const NO_ALIAS: u32 = u32::MAX;

/// Extra cost (ln scale) for matching a tone-sandhi variant instead of the dictionary reading.
const ALIAS_PENALTY: f64 = -0.5;

/// A reading: up to seven syllables stored inline (nearly every word), longer ones on the heap.
/// Dereferences to `[Syllable]`.
#[derive(Clone)]
pub enum Reading {
    Inline(u8, [Syllable; 7]),
    Heap(Box<[Syllable]>),
}

impl Reading {
    pub fn new(s: &[Syllable]) -> Reading {
        if s.len() <= 7 {
            let mut a = [Syllable::default(); 7];
            a[..s.len()].copy_from_slice(s);
            Reading::Inline(s.len() as u8, a)
        } else {
            Reading::Heap(s.into())
        }
    }
}
impl std::ops::Deref for Reading {
    type Target = [Syllable];
    fn deref(&self) -> &[Syllable] {
        match self {
            Reading::Inline(n, a) => &a[..*n as usize],
            Reading::Heap(b) => b,
        }
    }
}
impl<'a> IntoIterator for &'a Reading {
    type Item = &'a Syllable;
    type IntoIter = std::slice::Iter<'a, Syllable>;
    fn into_iter(self) -> Self::IntoIter {
        self.iter()
    }
}
impl std::fmt::Debug for Reading {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        (**self).fmt(f)
    }
}
impl PartialEq for Reading {
    fn eq(&self, o: &Reading) -> bool {
        **self == **o
    }
}
impl PartialEq<[Syllable]> for Reading {
    fn eq(&self, o: &[Syllable]) -> bool {
        **self == *o
    }
}
impl PartialEq<Vec<Syllable>> for Reading {
    fn eq(&self, o: &Vec<Syllable>) -> bool {
        **self == **o
    }
}

#[derive(Clone, Debug)]
pub struct Entry {
    pub word: u32,
    pub reading: Reading,
    pub count: f64,
    /// log P(reading | word)
    pub lp_reading: f64,
    /// For generated tone-sandhi variants: the entry they were derived from.
    /// Aliases take part in lookup only; they are not stored in model files.
    alias_of: u32,
    /// Next entry of the same word (linked list from `Lexicon::first_entry`), NONE at the end.
    next: u32,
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

const NONE: u32 = u32::MAX;

fn str_hash(s: &str) -> u64 {
    use std::hash::Hasher;
    let mut h = crate::fxhash::FxHasher::default();
    h.write(s.as_bytes());
    h.finish()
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


/// Words, their readings and counts. Kept compact because every program that uses the IME has
/// its own copy: the word strings in one buffer with an open-addressing hash table, readings
/// inline in the entries, the reading index as a sorted array, and each word's entries as a
/// linked list.
#[derive(Default)]
pub struct Lexicon {
    /// All word strings, back to back; `str_end[i]` is where word `i` ends.
    blob: String,
    str_end: Vec<u32>,
    /// Open addressing: word id + 1, 0 = empty slot. Size a power of two, at most half full.
    table: Vec<u32>,
    entries: Vec<Entry>,
    /// Entry ids sorted by toneless reading (everything up to the last `finalize`).
    sorted: Vec<u32>,
    /// Entries added since the last `finalize` (looked up linearly).
    pending: Vec<u32>,
    /// First entry of each word (`NONE` if it has none); real entries and aliases.
    first_entry: Vec<u32>,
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

    fn str_at(&self, id: usize) -> &str {
        let start = if id == 0 { 0 } else { self.str_end[id - 1] as usize };
        &self.blob[start..self.str_end[id] as usize]
    }

    fn slot_of(&self, s: &str) -> (usize, Option<u32>) {
        let mask = self.table.len() - 1;
        let mut i = str_hash(s) as usize & mask;
        loop {
            match self.table[i] {
                0 => return (i, None),
                v if self.str_at(v as usize - 1) == s => return (i, Some(v - 1)),
                _ => i = (i + 1) & mask,
            }
        }
    }

    fn grow_table(&mut self) {
        let size = (self.str_end.len() * 2 + 2).next_power_of_two().max(1024) * 2;
        self.table = vec![0; size];
        let mask = size - 1;
        for id in 0..self.str_end.len() {
            let mut i = str_hash(self.str_at(id)) as usize & mask;
            while self.table[i] != 0 {
                i = (i + 1) & mask;
            }
            self.table[i] = id as u32 + 1;
        }
    }

    /// Register a word string (ids are assigned in call order).
    pub fn intern(&mut self, s: &str) -> u32 {
        if (self.str_end.len() + 1) * 2 > self.table.len() {
            self.grow_table();
        }
        let (slot, found) = self.slot_of(s);
        if let Some(id) = found {
            return id;
        }
        let id = self.str_end.len() as u32;
        self.blob.push_str(s);
        self.str_end.push(self.blob.len() as u32);
        self.table[slot] = id + 1;
        self.first_entry.push(NONE);
        id
    }

    /// The id of word `s` exactly as written (no 台／臺 fallback, see [`Lexicon::word_id`]).
    pub fn exact_word_id(&self, s: &str) -> Option<u32> {
        if self.table.is_empty() {
            return None;
        }
        self.slot_of(s).1
    }

    /// The id of word `s`. A word written with 台 that the lexicon only has with 臺 (台灣 → 臺灣),
    /// or the other way round (臺北 → 台北), finds that form: text people typed or committed
    /// with either form (see `session::Options::tai`) still counts as the dictionary word.
    pub fn word_id(&self, s: &str) -> Option<u32> {
        if self.table.is_empty() {
            return None;
        }
        let found = self.slot_of(s).1;
        if found.is_some() {
            return found;
        }
        if s.contains('台') {
            self.slot_of(&s.replace('台', "臺")).1
        } else if s.contains('臺') {
            self.slot_of(&s.replace('臺', "台")).1
        } else {
            None
        }
    }
    /// Entry ids of word `id` (real entries, not tone-sandhi aliases).
    pub fn word_entry_ids(&self, id: u32) -> impl Iterator<Item = u32> + '_ {
        let mut e = self.first_entry.get(id as usize).copied().unwrap_or(NONE);
        std::iter::from_fn(move || {
            while e != NONE {
                let cur = e;
                e = self.entries[cur as usize].next;
                if !self.entries[cur as usize].is_alias() {
                    return Some(cur);
                }
            }
            None
        })
    }
    /// True if `id` has at least one reading (is a real vocabulary word).
    pub fn has_entries(&self, id: u32) -> bool {
        self.word_entry_ids(id).next().is_some()
    }
    pub fn word_str(&self, id: u32) -> &str {
        self.str_at(id as usize)
    }
    pub fn num_words(&self) -> usize {
        self.str_end.len()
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
        self.word_entry_ids(word).find(|&e| *self.entries[e as usize].reading == *reading)
    }

    /// Where every indexed reading is, to start [`Lexicon::narrow`] from.
    pub fn all(&self) -> Range<usize> {
        0..self.sorted.len()
    }

    /// The readings that start with `key` (toneless), given where those are that start with all of
    /// it but the last syllable: growing a key syllable by syllable only ever searches what is
    /// left. None if no entry starts with `key`.
    pub fn narrow(&self, within: &Range<usize>, key: &[u16]) -> Option<Range<usize>> {
        let last = key.len() - 1;
        let at = |&e: &u32| self.entries[e as usize].reading.get(last).map(|s| s.toneless().raw());
        let part = &self.sorted[within.clone()];
        let lo = part.partition_point(|e| at(e) < Some(key[last]));
        let hi = lo + part[lo..].partition_point(|e| at(e) == Some(key[last]));
        let starts = |&e: &u32| {
            let r = &self.entries[e as usize].reading;
            r.len() >= key.len() && r.iter().zip(key).all(|(s, &k)| s.toneless().raw() == k)
        };
        (lo < hi || self.pending.iter().any(starts)).then(|| within.start + lo..within.start + hi)
    }

    /// The entries whose toneless reading is `key`, given where those are that start with it (see
    /// [`Lexicon::narrow`]). Borrowed unless entries were added since the last `finalize`.
    pub fn exact(&self, within: &Range<usize>, key: &[u16]) -> Cow<'_, [u32]> {
        let part = &self.sorted[within.clone()];
        // The shortest readings, which are the key itself, sort first.
        let found = &part[..part.partition_point(|&e| self.entries[e as usize].reading.len() == key.len())];
        if self.pending.is_empty() {
            return Cow::Borrowed(found);
        }
        let is_key = |&e: &u32| self.entries[e as usize].reading.iter().map(|s| s.toneless().raw()).eq(key.iter().copied());
        found.iter().copied().chain(self.pending.iter().copied().filter(is_key)).collect()
    }

    /// Entries whose toneless reading equals `key`.
    pub fn lookup(&self, key: &[u16]) -> Vec<u32> {
        let mut range = self.all();
        for len in 1..=key.len() {
            match self.narrow(&range, &key[..len]) {
                Some(r) => range = r,
                None => return Vec::new(),
            }
        }
        self.exact(&range, key).into_owned()
    }

    fn push_entry(&mut self, word: u32, reading: &[Syllable], count: f64, alias_of: u32) -> u32 {
        let eid = self.entries.len() as u32;
        self.max_len = self.max_len.max(reading.len());
        let next = self.first_entry[word as usize];
        self.entries.push(Entry { word, reading: Reading::new(reading), count, lp_reading: 0.0, alias_of, next });
        self.first_entry[word as usize] = eid;
        self.pending.push(eid);
        eid
    }

    /// Add (or merge) an entry. Call [`Lexicon::finalize`] when done.
    pub fn add(&mut self, word: &str, reading: Vec<Syllable>, count: f64) {
        if reading.is_empty() || word.is_empty() || !count.is_finite() || count <= 0.0 {
            return;
        }
        let wid = self.intern(word);
        if let Some(eid) = self.find_entry(wid, &reading) {
            self.entries[eid as usize].count += count;
            return;
        }
        self.push_entry(wid, &reading, count, NO_ALIAS);
    }

    /// Recompute per-word totals and reading probabilities, (re)generate tone-sandhi aliases for
    /// any entries added since the last call, and sort the reading index.
    pub fn finalize(&mut self) {
        self.word_total = vec![0.0; self.str_end.len()];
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
        if !self.pending.is_empty() {
            let mut all = std::mem::take(&mut self.sorted);
            all.append(&mut self.pending);
            let entries = &self.entries;
            // Stable: it merges the part that is sorted already instead of sorting it again.
            all.sort_by(|&a, &b| {
                let ka = entries[a as usize].reading.iter().map(|s| s.toneless().raw());
                let kb = entries[b as usize].reading.iter().map(|s| s.toneless().raw());
                ka.cmp(kb).then(a.cmp(&b))
            });
            self.sorted = all;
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
                (e.word, e.reading.to_vec())
            };
            let variants = sandhi_variants(self.word_str(word), &reading);
            for v in variants {
                let mut e = self.first_entry[word as usize];
                let mut exists = false;
                while e != NONE {
                    if *self.entries[e as usize].reading == *v {
                        exists = true;
                        break;
                    }
                    e = self.entries[e as usize].next;
                }
                if exists {
                    continue;
                }
                self.push_entry(word, &v, 0.0, eid as u32);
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
            let ids: Vec<u32> = self.word_entry_ids(w).collect();
            let word = self.word_str(w);
            let chars: Vec<char> = word.chars().collect();
            if ids.is_empty() || chars.len() < 2 {
                continue;
            }
            let main = primary_words.get(word).filter(|m| ids.iter().any(|&e| self.entries[e as usize].reading == **m));
            for &eid in &ids {
                let e = &self.entries[eid as usize];
                let share = match main {
                    Some(m) if ids.len() > 1 => {
                        if e.reading == **m { 1.0 } else { 0.0 }
                    }
                    _ => 1.0 / ids.len() as f64,
                };
                for (ch, syl) in chars.iter().zip(&e.reading) {
                    *inside.entry((*ch, syl.raw())).or_default() += c * share;
                }
            }
        }
        for (&w, &c) in counts {
            let ids: Vec<u32> = self.word_entry_ids(w).collect();
            if ids.is_empty() {
                continue;
            }
            let word = self.word_str(w).to_string();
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
            let ids: Vec<u32> = self.word_entry_ids(w).collect();
            if ids.is_empty() {
                continue;
            }
            let share = c / ids.len() as f64;
            for &eid in ids.iter() {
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
            let count = it
                .next()
                .and_then(|c| c.trim().parse::<f64>().ok())
                .filter(|c| c.is_finite() && *c > 0.0)
                .unwrap_or(1.0);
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
                .then_with(|| (*ea.reading).cmp(&*eb.reading))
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
            self.word_entry_ids(id)
                .map(|e| &self.entries[e as usize])
                .max_by(|a, b| a.count.total_cmp(&b.count))
                .map(|e| e.reading.to_vec())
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
                    if self.has_entries(id) {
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
