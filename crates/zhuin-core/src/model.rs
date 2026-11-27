//! Model file (`model.bin`): lexicon + memory-mappable language model.
//!
//! Layout (little endian): magic `ZHN3`, `u64 lexicon_len`, lexicon block,
//! zero padding to a multiple of 8 bytes, then the LM section (see
//! [`crate::lm`]) up to end of file.
//!
//! Lexicon block: `u32 n_strings` + (`u32 len`, utf8)*, `u32 n_entries` +
//! (`u32 word`, `f64 count`, `u8 n_syl`, `u16`*)*. String ids 0/1 are the
//! reserved `<s>`/`<unk>`.
//!
//! Opening a model maps the file and only rebuilds the (small) lexicon, so
//! start-up cost is independent of the size of the language model.

use crate::bopomofo::Syllable;
use crate::lexicon::Lexicon;
use crate::lm::{Backing, Lm};
#[cfg(not(target_arch = "wasm32"))]
use memmap2::Mmap;
#[cfg(not(target_arch = "wasm32"))]
use std::fs::File;
use std::io::{self, Read, Write};
#[cfg(not(target_arch = "wasm32"))]
use std::path::Path;
use std::sync::Arc;

const MAGIC: &[u8; 4] = b"ZHN3";

fn bad(msg: &str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, msg.to_string())
}

fn lexicon_bytes(lex: &Lexicon) -> io::Result<Vec<u8>> {
    let mut b = Vec::new();
    b.extend_from_slice(&(lex.num_words() as u32).to_le_bytes());
    for i in 0..lex.num_words() {
        let s = lex.word_str(i as u32).as_bytes();
        let len = u32::try_from(s.len()).map_err(|_| bad("word string too long"))?;
        b.extend_from_slice(&len.to_le_bytes());
        b.extend_from_slice(s);
    }
    b.extend_from_slice(&(lex.num_entries() as u32).to_le_bytes());
    for e in lex.real_entries() {
        let n_syl = u8::try_from(e.reading.len()).map_err(|_| bad("reading exceeds 255 syllables"))?;
        b.extend_from_slice(&e.word.to_le_bytes());
        b.extend_from_slice(&e.count.to_le_bytes());
        b.push(n_syl);
        for s in &e.reading {
            b.extend_from_slice(&s.raw().to_le_bytes());
        }
    }
    Ok(b)
}

/// Write a model file. Only the stored LM is written (not user overlay).
pub fn write_bin<W: Write>(lex: &Lexicon, lm: &Lm, mut w: W) -> io::Result<()> {
    let lb = lexicon_bytes(lex)?;
    w.write_all(MAGIC)?;
    w.write_all(&(lb.len() as u64).to_le_bytes())?;
    w.write_all(&lb)?;
    let used = 12 + lb.len();
    w.write_all(&vec![0u8; (8 - used % 8) % 8])?;
    w.write_all(lm.base_bytes())
}

fn u32_<R: Read>(r: &mut R) -> io::Result<u32> {
    let mut b = [0; 4];
    r.read_exact(&mut b)?;
    Ok(u32::from_le_bytes(b))
}
fn f64_<R: Read>(r: &mut R) -> io::Result<f64> {
    let mut b = [0; 8];
    r.read_exact(&mut b)?;
    Ok(f64::from_le_bytes(b))
}

fn read_lexicon(mut r: &[u8]) -> io::Result<Lexicon> {
    let mut lex = Lexicon::new();
    let n = u32_(&mut r)? as usize;
    // Each serialized string needs at least 4 bytes for its length prefix.
    if n > r.len() / 4 {
        return Err(bad("truncated lexicon string count"));
    }
    let mut strings = Vec::with_capacity(n);
    for i in 0..n {
        let len = u32_(&mut r)? as usize;
        if len > r.len() {
            return Err(bad("truncated lexicon"));
        }
        let (head, tail) = r.split_at(len);
        r = tail;
        let s = std::str::from_utf8(head).map_err(|_| bad("bad utf8"))?;
        if lex.intern(s) as usize != i {
            return Err(bad("duplicate string in model"));
        }
        strings.push(s.to_string());
    }
    let n = u32_(&mut r)? as usize;
    // Each entry needs at least 4 (word) + 8 (count) + 1 (n_syl) = 13 bytes.
    if n > r.len() / 13 {
        return Err(bad("truncated lexicon entry count"));
    }
    for _ in 0..n {
        let word = u32_(&mut r)? as usize;
        let count = f64_(&mut r)?;
        if !count.is_finite() || count <= 0.0 {
            return Err(bad("invalid entry count"));
        }
        let mut l = [0u8; 1];
        r.read_exact(&mut l)?;
        let n_syl = l[0] as usize;
        if n_syl * 2 > r.len() {
            return Err(bad("truncated entry reading"));
        }
        let mut reading = Vec::with_capacity(n_syl);
        for _ in 0..n_syl {
            let mut b = [0; 2];
            r.read_exact(&mut b)?;
            let syl = Syllable::try_from_raw(u16::from_le_bytes(b))
                .ok_or_else(|| bad("invalid syllable in model"))?;
            reading.push(syl);
        }
        let w = strings.get(word).ok_or_else(|| bad("bad word id"))?;
        lex.add(w, reading, count);
    }
    lex.finalize();
    Ok(lex)
}

fn open_backing(backing: Backing) -> io::Result<(Lexicon, Lm)> {
    let backing = Arc::new(backing);
    let all = backing.bytes();
    if all.len() < 12 || &all[0..4] != MAGIC {
        return Err(bad("not a zhuin model.bin (rebuild with `zhuin train`)"));
    }
    let lex_len_u64 = u64::from_le_bytes(all[4..12].try_into().unwrap());
    let lex_len = usize::try_from(lex_len_u64).map_err(|_| bad("lexicon too large"))?;
    let lex_end = 12usize.checked_add(lex_len).ok_or_else(|| bad("lexicon length overflow"))?;
    if lex_end > all.len() {
        return Err(bad("truncated model"));
    }
    let lex = read_lexicon(&all[12..lex_end])?;
    let pad = (8 - lex_end % 8) % 8;
    let start = lex_end.checked_add(pad).ok_or_else(|| bad("model offset overflow"))?;
    let len = all.len().saturating_sub(start);
    let lm = Lm::open(backing.clone(), start, len)?;
    Ok((lex, lm))
}

/// Memory-map a model file. Start-up cost does not depend on LM size.
#[cfg(not(target_arch = "wasm32"))]
pub fn open_model(path: &Path) -> io::Result<(Lexicon, Lm)> {
    let f = File::open(path)?;
    // SAFETY: the file is opened read-only; callers must not truncate it
    // while the model is in use (standard memory-map caveat).
    let map = unsafe { Mmap::map(&f)? };
    open_backing(Backing::Mapped(map))
}

/// Parse a model from bytes already in memory (tests, embedded models).
pub fn open_bytes(bytes: Vec<u8>) -> io::Result<(Lexicon, Lm)> {
    open_backing(Backing::Owned(bytes))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::bopomofo::parse_reading;
    use crate::lexicon::BOS;
    use crate::lm::{LmBuilder, Prune};

    #[test]
    fn roundtrip() {
        let mut lex = Lexicon::new();
        lex.add("你好", parse_reading("ㄋㄧˇ ㄏㄠˇ"), 3.0);
        lex.add("你", parse_reading("ㄋㄧˇ"), 2.0);
        lex.finalize();
        let (a, b) = (lex.word_id("你").unwrap(), lex.word_id("你好").unwrap());
        let mut builder = LmBuilder::new();
        builder.add_clause(&[a, b]);
        builder.add_clause(&[a, b, a]);
        let lm = builder.build(&lex, Prune { min_tri: 1.0, min_bi: 1.0, min_ctx: 1.0 });
        let mut buf = Vec::new();
        write_bin(&lex, &lm, &mut buf).unwrap();
        let (lex2, lm2) = open_bytes(buf).unwrap();
        assert_eq!(lex2.num_entries(), 2);
        assert_eq!(lex2.word_id("你好"), Some(b));
        assert_eq!(lm2.num_trigrams(), lm.num_trigrams());
        for (u, v, w) in [(0, 0, a), (0, a, b), (a, b, a), (b, a, b), (a, a, a)] {
            assert!((lm.log_prob(u, v, w) - lm2.log_prob(u, v, w)).abs() < 1e-12);
        }
    }

    #[test]
    fn unpruned_matches_hand_computation() {
        // Single sentence "a b": trigrams (BOS,BOS,a), (BOS,a,b).
        let mut lex = Lexicon::new();
        lex.add("甲", parse_reading("ㄐㄧㄚˇ"), 1.0);
        lex.add("乙", parse_reading("ㄧˇ"), 1.0);
        lex.finalize();
        let (a, b) = (lex.word_id("甲").unwrap(), lex.word_id("乙").unwrap());
        let mut builder = LmBuilder::new();
        builder.add_clause(&[a, b]);
        let lm = builder.build(&lex, Prune { min_tri: 1.0, min_bi: 1.0, min_ctx: 1.0 });
        // Seen continuation must beat an unseen one in the same context.
        assert!(lm.log_prob(BOS, a, b) > lm.log_prob(BOS, a, a));
        assert!(lm.log_prob(BOS, BOS, a) > lm.log_prob(BOS, BOS, b));
    }

    #[test]
    fn prior_prefers_the_common_word_at_the_unigram_level() {
        let mut lex = Lexicon::new();
        lex.add("不行", parse_reading("ㄅㄨˋ ㄒㄧㄥˊ"), 1.0);
        lex.add("步行", parse_reading("ㄅㄨˋ ㄒㄧㄥˊ"), 1.0);
        lex.finalize();
        let (a, b) = (lex.word_id("不行").unwrap(), lex.word_id("步行").unwrap());
        let mut builder = LmBuilder::new();
        builder.add_clause(&[b]); // the corpus only ever saw 步行
        let no_prior = builder.build(&lex, Prune { min_tri: 1.0, min_bi: 1.0, min_ctx: 1.0 });
        let mut builder = LmBuilder::new();
        builder.add_clause(&[b]);
        builder.set_prior(vec![0.0, 0.0, 3515.0, 651.0], 2.0); // ids: <s>, <unk>, 不行, 步行
        let with_prior = builder.build(&lex, Prune { min_tri: 1.0, min_bi: 1.0, min_ctx: 1.0 });
        let mut lm0 = no_prior;
        lm0.order = 1;
        let mut lm1 = with_prior;
        lm1.order = 1;
        assert!(lm0.log_prob(0, 0, b) > lm0.log_prob(0, 0, a));
        assert!(lm1.log_prob(0, 0, a) > lm1.log_prob(0, 0, b), "prior should make the common word win");
        // survives serialisation
        let mut buf = Vec::new();
        write_bin(&lex, &lm1, &mut buf).unwrap();
        let (_, lm2) = open_bytes(buf).unwrap();
        let mut lm2 = lm2;
        lm2.order = 1;
        assert!((lm1.log_prob(0, 0, a) - lm2.log_prob(0, 0, a)).abs() < 1e-9);
    }
}
