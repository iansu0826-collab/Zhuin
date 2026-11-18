//! Compact binary model (`model.bin`): lexicon + bigrams in one file.
//!
//! Layout (little endian): magic `ZHN1`, then
//! `u32 n_strings` + (`u32 len`, utf8)*, `u32 n_entries` + (`u32 word`, `f64 count`,
//! `u8 n_syl`, `u16`*)*, `u32 n_bigrams` + (`u32 a`, `u32 b`, `f64 count`)*.
//! String ids 0/1 are the reserved `<s>`/`<unk>`.

use crate::bopomofo::Syllable;
use crate::lexicon::Lexicon;
use crate::lm::Lm;
use std::io::{self, Read, Write};

const MAGIC: &[u8; 4] = b"ZHN1";

fn bad(msg: &str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, msg.to_string())
}

pub fn write_bin<W: Write>(lex: &Lexicon, lm: &Lm, mut w: W) -> io::Result<()> {
    w.write_all(MAGIC)?;
    w.write_all(&(lex.num_words() as u32).to_le_bytes())?;
    for i in 0..lex.num_words() {
        let s = lex.word_str(i as u32).as_bytes();
        w.write_all(&(s.len() as u32).to_le_bytes())?;
        w.write_all(s)?;
    }
    w.write_all(&(lex.num_entries() as u32).to_le_bytes())?;
    for e in lex.entries() {
        w.write_all(&e.word.to_le_bytes())?;
        w.write_all(&e.count.to_le_bytes())?;
        w.write_all(&[e.reading.len() as u8])?;
        for s in &e.reading {
            w.write_all(&s.raw().to_le_bytes())?;
        }
    }
    w.write_all(&(lm.num_bigrams() as u32).to_le_bytes())?;
    for (a, b, c) in lm.bigrams() {
        w.write_all(&a.to_le_bytes())?;
        w.write_all(&b.to_le_bytes())?;
        w.write_all(&c.to_le_bytes())?;
    }
    Ok(())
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

pub fn read_bin<R: Read>(mut r: R) -> io::Result<(Lexicon, Lm)> {
    let mut magic = [0; 4];
    r.read_exact(&mut magic)?;
    if &magic != MAGIC {
        return Err(bad("not a zhuin model.bin"));
    }
    let mut lex = Lexicon::new();
    let n = u32_(&mut r)?;
    let mut strings = Vec::with_capacity(n as usize);
    for i in 0..n {
        let len = u32_(&mut r)? as usize;
        let mut buf = vec![0; len];
        r.read_exact(&mut buf)?;
        let s = String::from_utf8(buf).map_err(|_| bad("bad utf8"))?;
        if lex.intern(&s) != i {
            return Err(bad("duplicate string in model"));
        }
        strings.push(s);
    }
    let n = u32_(&mut r)?;
    for _ in 0..n {
        let word = u32_(&mut r)? as usize;
        let count = f64_(&mut r)?;
        let mut l = [0u8; 1];
        r.read_exact(&mut l)?;
        let mut reading = Vec::with_capacity(l[0] as usize);
        for _ in 0..l[0] {
            let mut b = [0; 2];
            r.read_exact(&mut b)?;
            reading.push(syllable_from_raw(u16::from_le_bytes(b)));
        }
        let w = strings.get(word).ok_or_else(|| bad("bad word id"))?;
        lex.add(w, reading, count);
    }
    lex.finalize();
    let mut lm = Lm::from_lexicon(&lex);
    let n = u32_(&mut r)?;
    for _ in 0..n {
        let (a, b, c) = (u32_(&mut r)?, u32_(&mut r)?, f64_(&mut r)?);
        lm.add_bigram(a, b, c);
    }
    Ok((lex, lm))
}

fn syllable_from_raw(v: u16) -> Syllable {
    Syllable::from_parts(((v >> 9) & 0x1f) as u8, ((v >> 7) & 3) as u8, ((v >> 3) & 0xf) as u8, (v & 7) as u8)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::bopomofo::parse_reading;

    #[test]
    fn roundtrip() {
        let mut lex = Lexicon::new();
        lex.add("你好", parse_reading("ㄋㄧˇ ㄏㄠˇ"), 3.0);
        lex.add("你", parse_reading("ㄋㄧˇ"), 2.0);
        lex.finalize();
        let mut lm = Lm::from_lexicon(&lex);
        let (a, b) = (lex.word_id("你").unwrap(), lex.word_id("你好").unwrap());
        lm.add_bigram(a, b, 4.0);
        let mut buf = Vec::new();
        write_bin(&lex, &lm, &mut buf).unwrap();
        let (lex2, lm2) = read_bin(buf.as_slice()).unwrap();
        assert_eq!(lex2.num_entries(), 2);
        assert_eq!(lex2.word_id("你好"), Some(b));
        assert_eq!(lm2.num_bigrams(), 1);
        assert!((lm.log_prob(a, b) - lm2.log_prob(a, b)).abs() < 1e-12);
    }
}
