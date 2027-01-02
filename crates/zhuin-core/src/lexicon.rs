//! Lexicon: words with Bopomofo readings and counts.
//!
//! TSV format (one entry per line, `#` starts a comment):
//! `word<TAB>reading<TAB>count` — reading is space separated Bopomofo with the
//! first tone unmarked (`ㄋㄧˇ ㄏㄠˇ`); `count` is optional (default 1).

use crate::bopomofo::{format_reading, parse_reading, Syllable};
use crate::fxhash::FastMap;
use crate::lm::Backing;
use std::borrow::Cow;
use std::collections::HashMap;
use std::ops::Range;
use std::io::{self, BufRead, Write};
use std::sync::Arc;

const ZLX_MAGIC: &[u8; 4] = b"ZLX1";
const ZLX_HEADER: usize = 128;
const ZLX_ENTRY_BYTES: usize = 32;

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


fn bad_lex(msg: &str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, msg.to_string())
}

#[inline]
fn rd_u16(b: &[u8], o: usize) -> u16 {
    u16::from_le_bytes(b[o..o + 2].try_into().unwrap())
}
#[inline]
fn rd_u32(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}
#[inline]
fn rd_u64(b: &[u8], o: usize) -> u64 {
    u64::from_le_bytes(b[o..o + 8].try_into().unwrap())
}
#[inline]
fn rd_f64(b: &[u8], o: usize) -> f64 {
    f64::from_le_bytes(b[o..o + 8].try_into().unwrap())
}

/// Zero-copy read-only `ZLX1` lexicon section backed by an `Arc<Backing>` (mmap or owned bytes).
struct MappedLex {
    backing: Arc<Backing>,
    start: usize,
    len: usize,
    n_words: u32,
    n_entries: u32,
    n_alias: u32,
    table_len: u32,
    max_len: usize,
    n_syls: u32,
    blob_len: u32,
    n_valid_syl: u32,
    off_blob: usize,
    off_str_end: usize,
    off_table: usize,
    off_first: usize,
    off_word_tot: usize,
    off_entries: usize,
    off_readings: usize,
    off_sorted: usize,
    off_valid_syl: usize,
}

impl MappedLex {
    fn open(backing: Arc<Backing>, start: usize, len: usize) -> io::Result<Self> {
        let all = backing.bytes();
        let end = start.checked_add(len).ok_or_else(|| bad_lex("lexicon offset overflow"))?;
        if end > all.len() || len < ZLX_HEADER {
            return Err(bad_lex("truncated ZLX1 lexicon"));
        }
        let b = &all[start..end];
        if &b[0..4] != ZLX_MAGIC {
            return Err(bad_lex("bad ZLX1 magic"));
        }
        let n_words = rd_u32(b, 4);
        let n_entries = rd_u32(b, 8);
        let n_alias = rd_u32(b, 12);
        let table_len = rd_u32(b, 16);
        let max_len = rd_u32(b, 20) as usize;
        let n_syls = rd_u32(b, 24);
        let blob_len = rd_u32(b, 28);
        if n_words < 2 || n_alias > n_entries || !table_len.is_power_of_two() || table_len <= n_words {
            return Err(bad_lex("invalid ZLX1 header counts"));
        }
        let check = |off_u64: u64, count: u32, stride: usize| -> io::Result<usize> {
            let off = usize::try_from(off_u64).map_err(|_| bad_lex("ZLX1 offset overflow"))?;
            let bytes = (count as usize).checked_mul(stride).ok_or_else(|| bad_lex("ZLX1 size overflow"))?;
            let sec_end = off.checked_add(bytes).ok_or_else(|| bad_lex("ZLX1 section overflow"))?;
            if off < ZLX_HEADER || sec_end > len {
                return Err(bad_lex("truncated ZLX1 section"));
            }
            Ok(off)
        };
        let n_valid_syl = rd_u32(b, 104);
        let off_blob = check(rd_u64(b, 32), blob_len, 1)?;
        let off_str_end = check(rd_u64(b, 40), n_words, 4)?;
        let off_table = check(rd_u64(b, 48), table_len, 4)?;
        let off_first = check(rd_u64(b, 56), n_words, 4)?;
        let off_word_tot = check(rd_u64(b, 64), n_words, 8)?;
        let off_entries = check(rd_u64(b, 72), n_entries, ZLX_ENTRY_BYTES)?;
        let off_readings = check(rd_u64(b, 80), n_syls, 2)?;
        let off_sorted = check(rd_u64(b, 88), n_entries, 4)?;
        let off_valid_syl = check(rd_u64(b, 96), n_valid_syl, 2)?;
        Ok(MappedLex {
            backing,
            start,
            len,
            n_words,
            n_entries,
            n_alias,
            table_len,
            max_len,
            n_syls,
            blob_len,
            n_valid_syl,
            off_blob,
            off_str_end,
            off_table,
            off_first,
            off_word_tot,
            off_entries,
            off_readings,
            off_sorted,
            off_valid_syl,
        })
    }

    #[inline]
    fn bytes(&self) -> &[u8] {
        &self.backing.bytes()[self.start..self.start + self.len]
    }
    #[inline]
    fn str_at(&self, id: u32) -> &str {
        let b = self.bytes();
        let s = if id == 0 { 0 } else { rd_u32(b, self.off_str_end + (id as usize - 1) * 4) as usize };
        let e = rd_u32(b, self.off_str_end + id as usize * 4) as usize;
        if s <= e && e <= self.blob_len as usize {
            std::str::from_utf8(&b[self.off_blob + s..self.off_blob + e]).unwrap_or("")
        } else {
            ""
        }
    }
    #[inline]
    fn lookup_word(&self, s: &str) -> Option<u32> {
        let b = self.bytes();
        let mask = self.table_len as usize - 1;
        let mut i = str_hash(s) as usize & mask;
        loop {
            let v = rd_u32(b, self.off_table + i * 4);
            if v == 0 {
                return None;
            }
            let id = v - 1;
            if id < self.n_words && self.str_at(id) == s {
                return Some(id);
            }
            i = (i + 1) & mask;
        }
    }
    #[inline]
    fn first_entry(&self, word: u32) -> u32 {
        rd_u32(self.bytes(), self.off_first + word as usize * 4)
    }
    #[inline]
    fn word_total(&self, word: u32) -> f64 {
        rd_f64(self.bytes(), self.off_word_tot + word as usize * 8)
    }
    #[inline]
    fn entry_off(&self, eid: u32) -> usize {
        self.off_entries + eid as usize * ZLX_ENTRY_BYTES
    }
    #[inline]
    fn entry_alias_of(&self, eid: u32) -> u32 {
        rd_u32(self.bytes(), self.entry_off(eid) + 4)
    }
    #[inline]
    fn entry_next(&self, eid: u32) -> u32 {
        rd_u32(self.bytes(), self.entry_off(eid) + 8)
    }
    #[inline]
    fn entry_read_span(&self, eid: u32) -> (usize, usize) {
        let pack = rd_u32(self.bytes(), self.entry_off(eid) + 12);
        ((pack & 0x00FF_FFFF) as usize, (pack >> 24) as usize)
    }
    #[inline]
    fn entry_count(&self, eid: u32) -> f64 {
        rd_f64(self.bytes(), self.entry_off(eid) + 16)
    }
    #[inline]
    fn entry_lp(&self, eid: u32) -> f64 {
        rd_f64(self.bytes(), self.entry_off(eid) + 24)
    }
    #[inline]
    fn entry_toneless_at(&self, eid: u32, pos: usize) -> Option<u16> {
        let (off, len) = self.entry_read_span(eid);
        if pos >= len || off + pos >= self.n_syls as usize {
            return None;
        }
        Some(rd_u16(self.bytes(), self.off_readings + (off + pos) * 2) & !0x7)
    }
    #[inline]
    fn entry_reading_len(&self, eid: u32) -> usize {
        self.entry_read_span(eid).1
    }
    fn entry_reading_eq(&self, eid: u32, r: &[Syllable]) -> bool {
        let (off, len) = self.entry_read_span(eid);
        if len != r.len() || off + len > self.n_syls as usize {
            return false;
        }
        let b = self.bytes();
        for (i, s) in r.iter().enumerate() {
            if rd_u16(b, self.off_readings + (off + i) * 2) != s.raw() {
                return false;
            }
        }
        true
    }
    fn entry(&self, eid: u32) -> Entry {
        let b = self.bytes();
        let o = self.entry_off(eid);
        let word = rd_u32(b, o);
        let alias_of = rd_u32(b, o + 4);
        let next = rd_u32(b, o + 8);
        let (off, len) = self.entry_read_span(eid);
        let count = rd_f64(b, o + 16);
        let lp_reading = rd_f64(b, o + 24);
        let reading = if len <= 7 && off + len <= self.n_syls as usize {
            let mut a = [Syllable::default(); 7];
            for i in 0..len {
                let raw = rd_u16(b, self.off_readings + (off + i) * 2);
                a[i] = Syllable::try_from_raw(raw).unwrap_or_default();
            }
            Reading::Inline(len as u8, a)
        } else {
            let mut v = Vec::with_capacity(len);
            let lim = (off + len).min(self.n_syls as usize);
            for i in off..lim {
                let raw = rd_u16(b, self.off_readings + i * 2);
                v.push(Syllable::try_from_raw(raw).unwrap_or_default());
            }
            Reading::Heap(v.into_boxed_slice())
        };
        Entry { word, reading, count, lp_reading, alias_of, next }
    }
    #[inline]
    fn sorted_at(&self, idx: usize) -> u32 {
        rd_u32(self.bytes(), self.off_sorted + idx * 4)
    }
    fn valid_toneless_syllables(&self) -> Vec<u16> {
        let b = self.bytes();
        (0..self.n_valid_syl as usize)
            .map(|i| rd_u16(b, self.off_valid_syl + i * 2))
            .collect()
    }
}

/// Words, their readings and counts. Backed either by a zero-copy `mmap` (`ZLX1`) plus a tiny
/// in-memory delta overlay for built-in tweaks and user words, or entirely in memory when training.
#[derive(Default)]
pub struct Lexicon {
    base: Option<MappedLex>,
    base_n_words: u32,
    base_n_entries: u32,
    /// All delta word strings, back to back; `str_end[i]` is where word `base_n_words + i` ends.
    blob: String,
    str_end: Vec<u32>,
    /// Open addressing for delta words: local index + 1, 0 = empty slot.
    table: Vec<u32>,
    /// Delta entries (`eid = base_n_entries + local_idx`).
    entries: Vec<Entry>,
    /// Entry ids sorted by toneless reading (full when `base.is_none()`, delta-only when `base.is_some()`).
    sorted: Vec<u32>,
    /// Delta entries added since the last `finalize` (looked up linearly).
    pending: Vec<u32>,
    /// First entry of each delta word (`NONE` if it has none); real entries and aliases.
    first_entry: Vec<u32>,
    word_total: Vec<f64>,
    /// Tiny overlays for base words/entries mutated after `open` (e.g. `extra_readings.tsv`, user words).
    base_first_override: FastMap<u32, u32>,
    base_word_total_override: FastMap<u32, f64>,
    base_entry_count_override: FastMap<u32, f64>,
    base_entry_lp_override: FastMap<u32, f64>,
    dirty_base_words: Vec<u32>,
    /// First toneless syllable of every delta entry (O(1) fast filter for `ZLX1` narrow/exact).
    delta_first_syls: FastMap<u16, ()>,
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

    /// Open a zero-copy `ZLX1` lexicon section from `backing[start..start+len]`.
    pub fn open_zlx1(backing: Arc<Backing>, start: usize, len: usize) -> io::Result<Self> {
        let m = MappedLex::open(backing, start, len)?;
        let base_n_words = m.n_words;
        let base_n_entries = m.n_entries;
        let max_len = m.max_len;
        let n_alias = m.n_alias as usize;
        Ok(Lexicon {
            base: Some(m),
            base_n_words,
            base_n_entries,
            max_len,
            n_alias,
            variants_done: base_n_entries as usize,
            ..Lexicon::default()
        })
    }

    /// Serialize this lexicon into a zero-copy `ZLX1` byte block.
    pub fn to_zlx1_bytes(&self) -> io::Result<Vec<u8>> {
        if let Some(b) = &self.base {
            if self.str_end.is_empty()
                && self.entries.is_empty()
                && self.base_first_override.is_empty()
                && self.base_entry_count_override.is_empty()
            {
                return Ok(b.bytes().to_vec());
            }
        }
        let n_words = self.num_words();
        let n_entries = self.base_n_entries as usize + self.entries.len();
        if n_words < 2 || n_words > u32::MAX as usize || n_entries > u32::MAX as usize {
            return Err(bad_lex("lexicon exceeds u32 limits"));
        }
        let mut blob = Vec::new();
        let mut str_end = Vec::with_capacity(n_words);
        for id in 0..n_words {
            blob.extend_from_slice(self.word_str(id as u32).as_bytes());
            str_end.push(u32::try_from(blob.len()).map_err(|_| bad_lex("lexicon blob > 4GB"))?);
        }
        let table_len = (n_words * 2).next_power_of_two().max(1024);
        let mask = table_len - 1;
        let mut table = vec![0u32; table_len];
        for id in 0..n_words {
            let mut i = str_hash(self.word_str(id as u32)) as usize & mask;
            while table[i] != 0 {
                i = (i + 1) & mask;
            }
            table[i] = id as u32 + 1;
        }
        let mut readings: Vec<u16> = Vec::new();
        let mut entry_recs = Vec::with_capacity(n_entries * ZLX_ENTRY_BYTES);
        let mut valid_set = std::collections::BTreeSet::new();
        for eid in 0..n_entries as u32 {
            let e = self.entry(eid);
            let rlen = u8::try_from(e.reading.len()).map_err(|_| bad_lex("reading > 255 syllables"))?;
            let roff = readings.len();
            if roff > 0x00FF_FFFF {
                return Err(bad_lex("total reading syllables exceed 24-bit limit"));
            }
            for &s in &e.reading {
                readings.push(s.raw());
                if !e.is_alias() {
                    valid_set.insert(s.toneless().raw());
                }
            }
            let pack = (roff as u32) | ((rlen as u32) << 24);
            entry_recs.extend_from_slice(&e.word.to_le_bytes());
            entry_recs.extend_from_slice(&e.alias_of.to_le_bytes());
            entry_recs.extend_from_slice(&e.next.to_le_bytes());
            entry_recs.extend_from_slice(&pack.to_le_bytes());
            entry_recs.extend_from_slice(&e.count.to_le_bytes());
            entry_recs.extend_from_slice(&e.lp_reading.to_le_bytes());
        }
        // Build full sorted index if needed.
        let sorted: Vec<u32> = if self.base.is_none() && self.pending.is_empty() && self.sorted.len() == n_entries {
            self.sorted.clone()
        } else {
            let mut all: Vec<u32> = (0..n_entries as u32).collect();
            all.sort_by(|&a, &b| {
                let ea = self.entry(a);
                let eb = self.entry(b);
                ea.reading
                    .iter()
                    .map(|s| s.toneless().raw())
                    .cmp(eb.reading.iter().map(|s| s.toneless().raw()))
                    .then(a.cmp(&b))
            });
            all
        };
        let valid_syls: Vec<u16> = valid_set.into_iter().collect();

        let mut out = vec![0u8; ZLX_HEADER];
        let pad8 = |buf: &mut Vec<u8>| {
            let rem = buf.len() % 8;
            if rem != 0 {
                buf.resize(buf.len() + (8 - rem), 0);
            }
        };
        let off_blob = out.len() as u64;
        out.extend_from_slice(&blob);
        pad8(&mut out);
        let off_str_end = out.len() as u64;
        for v in &str_end {
            out.extend_from_slice(&v.to_le_bytes());
        }
        pad8(&mut out);
        let off_table = out.len() as u64;
        for v in &table {
            out.extend_from_slice(&v.to_le_bytes());
        }
        pad8(&mut out);
        let off_first = out.len() as u64;
        for id in 0..n_words as u32 {
            out.extend_from_slice(&self.first_of(id).to_le_bytes());
        }
        pad8(&mut out);
        let off_word_tot = out.len() as u64;
        for id in 0..n_words as u32 {
            out.extend_from_slice(&self.word_total(id).to_le_bytes());
        }
        pad8(&mut out);
        let off_entries = out.len() as u64;
        out.extend_from_slice(&entry_recs);
        pad8(&mut out);
        let off_readings = out.len() as u64;
        for v in &readings {
            out.extend_from_slice(&v.to_le_bytes());
        }
        pad8(&mut out);
        let off_sorted = out.len() as u64;
        for v in &sorted {
            out.extend_from_slice(&v.to_le_bytes());
        }
        pad8(&mut out);
        let off_valid_syl = out.len() as u64;
        for v in &valid_syls {
            out.extend_from_slice(&v.to_le_bytes());
        }

        // Write header
        out[0..4].copy_from_slice(ZLX_MAGIC);
        out[4..8].copy_from_slice(&(n_words as u32).to_le_bytes());
        out[8..12].copy_from_slice(&(n_entries as u32).to_le_bytes());
        out[12..16].copy_from_slice(&(self.n_alias as u32).to_le_bytes());
        out[16..20].copy_from_slice(&(table_len as u32).to_le_bytes());
        out[20..24].copy_from_slice(&(self.max_len as u32).to_le_bytes());
        out[24..28].copy_from_slice(&(readings.len() as u32).to_le_bytes());
        out[28..32].copy_from_slice(&(blob.len() as u32).to_le_bytes());
        out[32..40].copy_from_slice(&off_blob.to_le_bytes());
        out[40..48].copy_from_slice(&off_str_end.to_le_bytes());
        out[48..56].copy_from_slice(&off_table.to_le_bytes());
        out[56..64].copy_from_slice(&off_first.to_le_bytes());
        out[64..72].copy_from_slice(&off_word_tot.to_le_bytes());
        out[72..80].copy_from_slice(&off_entries.to_le_bytes());
        out[80..88].copy_from_slice(&off_readings.to_le_bytes());
        out[88..96].copy_from_slice(&off_sorted.to_le_bytes());
        out[96..104].copy_from_slice(&off_valid_syl.to_le_bytes());
        out[104..108].copy_from_slice(&(valid_syls.len() as u32).to_le_bytes());
        Ok(out)
    }

    fn delta_str_at(&self, local: usize) -> &str {
        let start = if local == 0 { 0 } else { self.str_end[local - 1] as usize };
        &self.blob[start..self.str_end[local] as usize]
    }

    fn str_at(&self, id: usize) -> &str {
        if (id as u32) < self.base_n_words {
            self.base.as_ref().unwrap().str_at(id as u32)
        } else {
            self.delta_str_at(id - self.base_n_words as usize)
        }
    }

    fn delta_slot_of(&self, s: &str) -> (usize, Option<u32>) {
        let mask = self.table.len() - 1;
        let mut i = str_hash(s) as usize & mask;
        loop {
            match self.table[i] {
                0 => return (i, None),
                v if self.delta_str_at(v as usize - 1) == s => return (i, Some(self.base_n_words + v - 1)),
                _ => i = (i + 1) & mask,
            }
        }
    }

    fn grow_table(&mut self) {
        let size = (self.str_end.len() * 2 + 2).next_power_of_two().max(256);
        self.table = vec![0; size];
        let mask = size - 1;
        for local in 0..self.str_end.len() {
            let mut i = str_hash(self.delta_str_at(local)) as usize & mask;
            while self.table[i] != 0 {
                i = (i + 1) & mask;
            }
            self.table[i] = local as u32 + 1;
        }
    }

    #[inline]
    fn first_of(&self, word: u32) -> u32 {
        if word < self.base_n_words {
            self.base_first_override
                .get(&word)
                .copied()
                .unwrap_or_else(|| self.base.as_ref().unwrap().first_entry(word))
        } else {
            self.first_entry.get((word - self.base_n_words) as usize).copied().unwrap_or(NONE)
        }
    }
    #[inline]
    fn set_first_of(&mut self, word: u32, eid: u32) {
        if word < self.base_n_words {
            self.base_first_override.insert(word, eid);
        } else {
            self.first_entry[(word - self.base_n_words) as usize] = eid;
        }
    }
    #[inline]
    fn entry_next(&self, eid: u32) -> u32 {
        if eid < self.base_n_entries {
            self.base.as_ref().unwrap().entry_next(eid)
        } else {
            self.entries[(eid - self.base_n_entries) as usize].next
        }
    }
    #[inline]
    fn entry_is_alias(&self, eid: u32) -> bool {
        if eid < self.base_n_entries {
            self.base.as_ref().unwrap().entry_alias_of(eid) != NO_ALIAS
        } else {
            self.entries[(eid - self.base_n_entries) as usize].is_alias()
        }
    }
    #[inline]
    fn entry_reading_eq(&self, eid: u32, r: &[Syllable]) -> bool {
        if eid < self.base_n_entries {
            self.base.as_ref().unwrap().entry_reading_eq(eid, r)
        } else {
            *self.entries[(eid - self.base_n_entries) as usize].reading == *r
        }
    }
    #[inline]
    fn entry_count_val(&self, eid: u32) -> f64 {
        if eid < self.base_n_entries {
            self.base_entry_count_override
                .get(&eid)
                .copied()
                .unwrap_or_else(|| self.base.as_ref().unwrap().entry_count(eid))
        } else {
            self.entries[(eid - self.base_n_entries) as usize].count
        }
    }
    #[inline]
    fn entry_lp_val(&self, eid: u32) -> f64 {
        if eid < self.base_n_entries {
            self.base_entry_lp_override
                .get(&eid)
                .copied()
                .unwrap_or_else(|| self.base.as_ref().unwrap().entry_lp(eid))
        } else {
            self.entries[(eid - self.base_n_entries) as usize].lp_reading
        }
    }
    #[inline]
    fn set_entry_lp(&mut self, eid: u32, lp: f64) {
        if eid < self.base_n_entries {
            self.base_entry_lp_override.insert(eid, lp);
        } else {
            self.entries[(eid - self.base_n_entries) as usize].lp_reading = lp;
        }
    }
    #[inline]
    fn entry_alias_of(&self, eid: u32) -> u32 {
        if eid < self.base_n_entries {
            self.base.as_ref().unwrap().entry_alias_of(eid)
        } else {
            self.entries[(eid - self.base_n_entries) as usize].alias_of
        }
    }

    /// Register a word string (ids are assigned in call order).
    pub fn intern(&mut self, s: &str) -> u32 {
        if let Some(id) = self.exact_word_id(s) {
            return id;
        }
        if (self.str_end.len() + 1) * 2 > self.table.len() {
            self.grow_table();
        }
        let (slot, found) = self.delta_slot_of(s);
        if let Some(id) = found {
            return id;
        }
        let local = self.str_end.len() as u32;
        let id = self.base_n_words + local;
        self.blob.push_str(s);
        self.str_end.push(self.blob.len() as u32);
        self.table[slot] = local + 1;
        self.first_entry.push(NONE);
        id
    }

    /// The id of word `s` exactly as written (no 台／臺 fallback, see [`Lexicon::word_id`]).
    pub fn exact_word_id(&self, s: &str) -> Option<u32> {
        if let Some(b) = &self.base {
            if let Some(id) = b.lookup_word(s) {
                return Some(id);
            }
        }
        if self.table.is_empty() {
            return None;
        }
        self.delta_slot_of(s).1
    }

    /// The id of word `s`. A word written with 台 that the lexicon only has with 臺 (台灣 → 臺灣),
    /// or the other way round (臺北 → 台北), finds that form: text people typed or committed
    /// with either form (see `session::Options::tai`) still counts as the dictionary word.
    pub fn word_id(&self, s: &str) -> Option<u32> {
        let found = self.exact_word_id(s);
        if found.is_some() {
            return found;
        }
        if s.contains('台') {
            self.exact_word_id(&s.replace('台', "臺"))
        } else if s.contains('臺') {
            self.exact_word_id(&s.replace('臺', "台"))
        } else {
            None
        }
    }
    /// Entry ids of word `id` (real entries, not tone-sandhi aliases).
    pub fn word_entry_ids(&self, id: u32) -> impl Iterator<Item = u32> + '_ {
        let mut e = self.first_of(id);
        std::iter::from_fn(move || {
            while e != NONE {
                let cur = e;
                e = self.entry_next(cur);
                if !self.entry_is_alias(cur) {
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
        self.base_n_words as usize + self.str_end.len()
    }
    /// All dictionary entries (generated tone-sandhi aliases are excluded).
    pub fn real_entries(&self) -> impl Iterator<Item = Entry> + '_ {
        let total = self.base_n_entries + self.entries.len() as u32;
        (0..total).filter(|&id| !self.entry_is_alias(id)).map(|id| self.entry(id))
    }
    /// Distinct toneless syllables present in real entries (O(1) on `ZLX1` mmap models).
    pub fn valid_toneless_syllables(&self) -> Vec<u16> {
        let mut out = if let Some(b) = &self.base {
            b.valid_toneless_syllables()
        } else {
            Vec::new()
        };
        for e in self.entries.iter().filter(|e| !e.is_alias()) {
            for s in &e.reading {
                out.push(s.toneless().raw());
            }
        }
        out
    }
    /// Number of dictionary entries (aliases excluded).
    pub fn num_entries(&self) -> usize {
        self.base_n_entries as usize + self.entries.len() - self.n_alias
    }
    pub fn max_len(&self) -> usize {
        self.max_len
    }
    pub fn word_total(&self, id: u32) -> f64 {
        if id < self.base_n_words {
            self.base_word_total_override
                .get(&id)
                .copied()
                .unwrap_or_else(|| self.base.as_ref().unwrap().word_total(id))
        } else {
            self.word_total.get((id - self.base_n_words) as usize).copied().unwrap_or(0.0)
        }
    }
    pub fn word_totals(&self) -> Cow<'_, [f64]> {
        if self.base.is_none() {
            Cow::Borrowed(&self.word_total)
        } else {
            Cow::Owned((0..self.num_words()).map(|id| self.word_total(id as u32)).collect())
        }
    }
    pub fn entry(&self, id: u32) -> Entry {
        if id < self.base_n_entries {
            let mut e = self.base.as_ref().unwrap().entry(id);
            if let Some(&c) = self.base_entry_count_override.get(&id) {
                e.count = c;
            }
            if let Some(&lp) = self.base_entry_lp_override.get(&id) {
                e.lp_reading = lp;
            }
            e
        } else {
            self.entries[(id - self.base_n_entries) as usize].clone()
        }
    }

    /// The entry for `word` read `reading`, if there is one.
    pub fn find_entry(&self, word: u32, reading: &[Syllable]) -> Option<u32> {
        self.word_entry_ids(word).find(|&e| self.entry_reading_eq(e, reading))
    }

    /// Where every indexed reading is, to start [`Lexicon::narrow`] from.
    pub fn all(&self) -> Range<usize> {
        if let Some(b) = &self.base {
            0..b.n_entries as usize
        } else {
            0..self.sorted.len()
        }
    }

    fn delta_range(&self, key: &[u16]) -> Range<usize> {
        if self.sorted.is_empty() {
            return 0..0;
        }
        let cmp_prefix = |&eid: &u32| {
            let r = &self.entries[(eid - self.base_n_entries) as usize].reading;
            r.iter().map(|s| s.toneless().raw()).take(key.len()).cmp(key.iter().copied())
        };
        let lo = self.sorted.partition_point(|e| cmp_prefix(e) == std::cmp::Ordering::Less);
        let hi = lo + self.sorted[lo..].partition_point(|e| cmp_prefix(e) == std::cmp::Ordering::Equal);
        lo..hi
    }

    /// The readings that start with `key` (toneless), given where those are that start with all of
    /// it but the last syllable: growing a key syllable by syllable only ever searches what is
    /// left. None if no entry starts with `key`.
    pub fn narrow(&self, within: &Range<usize>, key: &[u16]) -> Option<Range<usize>> {
        let last = key.len() - 1;
        let starts_delta = |&eid: &u32| {
            let r = &self.entries[(eid - self.base_n_entries) as usize].reading;
            r.len() >= key.len() && r.iter().zip(key).all(|(s, &k)| s.toneless().raw() == k)
        };
        if let Some(b) = &self.base {
            let mut lo = within.start;
            let mut hi = within.end;
            let want = Some(key[last]);
            // partition_point for < want
            let mut l = lo;
            let mut r = hi;
            while l < r {
                let mid = l + (r - l) / 2;
                if b.entry_toneless_at(b.sorted_at(mid), last) < want {
                    l = mid + 1;
                } else {
                    r = mid;
                }
            }
            lo = l;
            // partition_point for == want
            let mut r = hi;
            while l < r {
                let mid = l + (r - l) / 2;
                if b.entry_toneless_at(b.sorted_at(mid), last) == want {
                    l = mid + 1;
                } else {
                    r = mid;
                }
            }
            hi = l;
            if lo < hi {
                return Some(lo..hi);
            }
            if !self.delta_first_syls.contains_key(&key[0]) {
                return None;
            }
            let dr = self.delta_range(key);
            let has_delta = dr.start < dr.end || self.pending.iter().any(starts_delta);
            return has_delta.then(|| lo..hi);
        }
        let at = |&e: &u32| self.entries[e as usize].reading.get(last).map(|s| s.toneless().raw());
        let part = &self.sorted[within.clone()];
        let lo = part.partition_point(|e| at(e) < Some(key[last]));
        let hi = lo + part[lo..].partition_point(|e| at(e) == Some(key[last]));
        (lo < hi || self.pending.iter().any(starts_delta)).then(|| within.start + lo..within.start + hi)
    }

    /// The entries whose toneless reading is `key`, given where those are that start with it (see
    /// [`Lexicon::narrow`]). Borrowed unless entries were added since the last `finalize`.
    pub fn exact(&self, within: &Range<usize>, key: &[u16]) -> Cow<'_, [u32]> {
        let is_key_delta = |&eid: &u32| {
            self.entries[(eid - self.base_n_entries) as usize]
                .reading
                .iter()
                .map(|s| s.toneless().raw())
                .eq(key.iter().copied())
        };
        if let Some(b) = &self.base {
            let mut l = within.start;
            let mut r = within.end;
            while l < r {
                let mid = l + (r - l) / 2;
                if b.entry_reading_len(b.sorted_at(mid)) == key.len() {
                    l = mid + 1;
                } else {
                    r = mid;
                }
            }
            let n_base = l - within.start;
            let check_delta = !key.is_empty() && self.delta_first_syls.contains_key(&key[0]);
            let (dpart, n_delta) = if check_delta {
                let dr = self.delta_range(key);
                let dp = &self.sorted[dr];
                let nd = dp.partition_point(|&eid| self.entries[(eid - self.base_n_entries) as usize].reading.len() == key.len());
                (dp, nd)
            } else {
                (&self.sorted[0..0], 0)
            };
            let has_pending = check_delta && !self.pending.is_empty();
            if n_base == 0 && n_delta == 0 && !has_pending {
                return Cow::Borrowed(&[]);
            }
            #[cfg(target_endian = "little")]
            if n_delta == 0 && !has_pending {
                let bytes = &b.bytes()[b.off_sorted + within.start * 4..b.off_sorted + l * 4];
                if bytes.as_ptr().align_offset(std::mem::align_of::<u32>()) == 0 {
                    // SAFETY: little-endian, 4-byte aligned, length is `n_base * 4`.
                    let slice = unsafe { std::slice::from_raw_parts(bytes.as_ptr() as *const u32, n_base) };
                    return Cow::Borrowed(slice);
                }
            }
            let mut out = Vec::with_capacity(n_base + n_delta);
            for i in within.start..l {
                out.push(b.sorted_at(i));
            }
            out.extend_from_slice(&dpart[..n_delta]);
            if has_pending {
                out.extend(self.pending.iter().copied().filter(is_key_delta));
            }
            return Cow::Owned(out);
        }
        let part = &self.sorted[within.clone()];
        // The shortest readings, which are the key itself, sort first.
        let found = &part[..part.partition_point(|&e| self.entries[e as usize].reading.len() == key.len())];
        if self.pending.is_empty() {
            return Cow::Borrowed(found);
        }
        found.iter().copied().chain(self.pending.iter().copied().filter(is_key_delta)).collect()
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
        let eid = self.base_n_entries + self.entries.len() as u32;
        self.max_len = self.max_len.max(reading.len());
        let next = self.first_of(word);
        self.entries.push(Entry { word, reading: Reading::new(reading), count, lp_reading: 0.0, alias_of, next });
        self.set_first_of(word, eid);
        self.pending.push(eid);
        if let Some(&first) = reading.first() {
            self.delta_first_syls.insert(first.toneless().raw(), ());
        }
        if word < self.base_n_words {
            self.dirty_base_words.push(word);
        }
        eid
    }

    /// Add (or merge) an entry. Call [`Lexicon::finalize`] when done.
    pub fn add(&mut self, word: &str, reading: Vec<Syllable>, count: f64) {
        if reading.is_empty() || word.is_empty() || !count.is_finite() || count <= 0.0 {
            return;
        }
        let wid = self.intern(word);
        if let Some(eid) = self.find_entry(wid, &reading) {
            if eid < self.base_n_entries {
                let cur = self.entry_count_val(eid);
                self.base_entry_count_override.insert(eid, cur + count);
                self.dirty_base_words.push(wid);
            } else {
                self.entries[(eid - self.base_n_entries) as usize].count += count;
                if wid < self.base_n_words {
                    self.dirty_base_words.push(wid);
                }
            }
            return;
        }
        self.push_entry(wid, &reading, count, NO_ALIAS);
    }

    /// Recompute per-word totals and reading probabilities, (re)generate tone-sandhi aliases for
    /// any entries added since the last call, and sort the reading index.
    pub fn finalize(&mut self) {
        if self.base.is_none() {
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
                all.sort_by(|&a, &b| {
                    let ka = entries[a as usize].reading.iter().map(|s| s.toneless().raw());
                    let kb = entries[b as usize].reading.iter().map(|s| s.toneless().raw());
                    ka.cmp(kb).then(a.cmp(&b))
                });
                self.sorted = all;
            }
            return;
        }
        // Incremental O(delta) finalize for mmap-backed ZLX1 lexicon.
        self.add_variants();
        self.word_total.resize(self.str_end.len(), 0.0);
        let mut affected = std::mem::take(&mut self.dirty_base_words);
        for local in 0..self.str_end.len() {
            affected.push(self.base_n_words + local as u32);
        }
        affected.sort_unstable();
        affected.dedup();
        for w in affected {
            let mut tot = 0.0;
            let mut e = self.first_of(w);
            let mut all_eids = Vec::new();
            while e != NONE {
                all_eids.push(e);
                if !self.entry_is_alias(e) {
                    tot += self.entry_count_val(e);
                }
                e = self.entry_next(e);
            }
            if w < self.base_n_words {
                self.base_word_total_override.insert(w, tot);
            } else {
                self.word_total[(w - self.base_n_words) as usize] = tot;
            }
            if tot > 0.0 {
                for &eid in &all_eids {
                    if !self.entry_is_alias(eid) {
                        let lp = (self.entry_count_val(eid) / tot).ln();
                        self.set_entry_lp(eid, lp);
                    }
                }
                for &eid in &all_eids {
                    if self.entry_is_alias(eid) {
                        let src = self.entry_alias_of(eid);
                        let lp = self.entry_lp_val(src) + ALIAS_PENALTY;
                        self.set_entry_lp(eid, lp);
                    }
                }
            }
        }
        if !self.pending.is_empty() {
            let mut all = std::mem::take(&mut self.sorted);
            all.append(&mut self.pending);
            let base_n = self.base_n_entries;
            let entries = &self.entries;
            all.sort_by(|&a, &b| {
                let ka = entries[(a - base_n) as usize].reading.iter().map(|s| s.toneless().raw());
                let kb = entries[(b - base_n) as usize].reading.iter().map(|s| s.toneless().raw());
                ka.cmp(kb).then(a.cmp(&b))
            });
            self.sorted = all;
        }
    }

    fn add_variants(&mut self) {
        let end = self.base_n_entries as usize + self.entries.len();
        for eid_usize in self.variants_done..end {
            let eid = eid_usize as u32;
            if self.entry_is_alias(eid) {
                continue;
            }
            let (word, reading) = {
                let e = self.entry(eid);
                (e.word, e.reading.to_vec())
            };
            let variants = sandhi_variants(self.word_str(word), &reading);
            for v in variants {
                let mut e = self.first_of(word);
                let mut exists = false;
                while e != NONE {
                    if self.entry_reading_eq(e, &v) {
                        exists = true;
                        break;
                    }
                    e = self.entry_next(e);
                }
                if exists {
                    continue;
                }
                self.push_entry(word, &v, 0.0, eid);
                self.n_alias += 1;
            }
        }
        self.variants_done = self.base_n_entries as usize + self.entries.len();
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
        let total = self.base_n_entries + self.entries.len() as u32;
        let mut ids: Vec<u32> = (0..total).filter(|&i| !self.entry_is_alias(i)).collect();
        ids.sort_by(|&a, &b| {
            let (ea, eb) = (self.entry(a), self.entry(b));
            self.word_str(ea.word)
                .cmp(self.word_str(eb.word))
                .then_with(|| (*ea.reading).cmp(&*eb.reading))
        });
        for i in ids {
            let e = self.entry(i);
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
                .map(|e| self.entry(e))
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
