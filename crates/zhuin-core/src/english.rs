//! Embedded English word-frequency lexicon for mixed Chinese-English detection (A1).
//!
//! Backed by a sorted ASCII table (`crates/zhuin-core/data/english_words.txt`, built by
//! `tools/build_english_lexicon.py` from FrequencyWords OpenSubtitles 2018 + curated tech/brand
//! terms). Lookups binary-search the static read-only byte slice directly: zero heap allocation,
//! zero startup cost, and shared `.rdata` pages across processes.

use std::cmp::Ordering;

/// Sorted lines of `<lowercase_word> <tier>\n`, where `<tier>` is ASCII `'1'..='9'`.
static DATA: &[u8] = include_bytes!("../data/english_words.txt");

/// Quantized 27^3 (19,683-byte) character trigram LM (A3): alphabet `0` = word boundary,
/// `1..=26` = `'a'..='z'`. Each byte holds `clamp(round(-ln(P(c | a, b)) * 25.0), 0, 255)`.
static TRIGRAMS: &[u8; 27 * 27 * 27] = include_bytes!("../data/english_trigrams.bin");

/// Average character-trigram log-probability threshold above which an OOV ASCII word looks
/// strongly English-like (protects OOV tech/brand terms from B1 missed-tone Chinese rescue).
pub const CHAR_LM_OOV_THRESHOLD: f32 = -2.90;

/// Maximum word length stored in the lexicon.
const MAX_WORD_LEN: usize = 24;

/// Minimum tier for a short word colliding with Bopomofo to be offered as an English candidate
/// (or auto-recognized when the syllable has no real first-tone Chinese character).
pub const SHORT_CAND_MIN_TIER: u8 = 5;

/// Frequency tier (`1..=9`, higher = more common) of `word` (case-insensitive ASCII letters),
/// or `None` if not in the English lexicon.
pub fn tier(word: &str) -> Option<u8> {
    let bytes = word.as_bytes();
    if bytes.is_empty() || bytes.len() > MAX_WORD_LEN {
        return None;
    }
    let mut buf = [0u8; MAX_WORD_LEN];
    for (dst, &b) in buf.iter_mut().zip(bytes) {
        if !b.is_ascii_alphabetic() {
            return None;
        }
        *dst = b.to_ascii_lowercase();
    }
    let key = &buf[..bytes.len()];

    let mut lo = 0usize;
    let mut hi = DATA.len();
    while lo < hi {
        let mid = lo + (hi - lo) / 2;
        let mut s = mid;
        while s > lo && DATA[s - 1] != b'\n' {
            s -= 1;
        }
        let mut e = mid;
        while e < hi && DATA[e] != b'\n' {
            e += 1;
        }
        if s >= e {
            break;
        }
        let line = &DATA[s..e];
        let line = line.strip_suffix(b"\r").unwrap_or(line);
        let Some(sp) = line.iter().position(|&b| b == b' ') else {
            break;
        };
        match line[..sp].cmp(key) {
            Ordering::Equal => {
                let t = line.get(sp + 1).copied().filter(|&b| (b'1'..=b'9').contains(&b))?;
                return Some(t - b'0');
            }
            Ordering::Less => {
                lo = (e + 1).min(hi);
            }
            Ordering::Greater => {
                hi = s;
            }
        }
    }
    None
}

/// True when `word` is present in the embedded English lexicon (case-insensitive).
pub fn is_word(word: &str) -> bool {
    tier(word).is_some()
}

/// True when `word` is in the English lexicon with frequency tier `>= min_tier`.
pub fn is_common_word(word: &str, min_tier: u8) -> bool {
    tier(word).is_some_and(|t| t >= min_tier)
}

/// True when `word` is a short (1–4 letter) high-frequency English word or common acronym that
/// should be offered in candidate lists when it collides with a valid Bopomofo syllable.
pub fn is_short_candidate(word: &str) -> bool {
    word.len() <= 4 && is_common_word(word, SHORT_CAND_MIN_TIER)
}

/// If `word` ends with one or more ASCII digits after a prefix of length >= 2, return that prefix
/// (e.g. `"win10"` -> `Some("win")`, `"gpt4"` -> `Some("gpt")`).
pub fn strip_trailing_digits(word: &str) -> Option<&str> {
    let bytes = word.as_bytes();
    let mut split = bytes.len();
    while split > 0 && bytes[split - 1].is_ascii_digit() {
        split -= 1;
    }
    if split == bytes.len() || split < 2 {
        return None;
    }
    Some(&word[..split])
}

/// Average character-trigram log-probability (ln) of `word` under the embedded English character
/// LM (A3). Higher (closer to 0) means more English-like. Returns `-10.0` for empty or
/// non-ASCII-alphabetic strings.
pub fn char_lm_score(word: &str) -> f32 {
    let bytes = word.as_bytes();
    if bytes.is_empty() {
        return -10.0;
    }
    let mut a = 0usize;
    let mut b = 0usize;
    let mut neg_sum = 0u32;
    for &ch in bytes {
        if !ch.is_ascii_alphabetic() {
            return -10.0;
        }
        let c = (ch.to_ascii_lowercase() - b'a' + 1) as usize;
        neg_sum += TRIGRAMS[a * 729 + b * 27 + c] as u32;
        a = b;
        b = c;
    }
    neg_sum += TRIGRAMS[a * 729 + b * 27] as u32; // closing word boundary '$'
    -(neg_sum as f32) / (25.0 * (bytes.len() + 1) as f32)
}

/// True when an OOV lowercase ASCII string looks strongly English-like under the A3 character LM.
pub fn looks_like_english_oov(word: &str) -> bool {
    !word.is_empty() && word.bytes().all(|b| b.is_ascii_alphabetic()) && char_lm_score(word) >= CHAR_LM_OOV_THRESHOLD
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn binary_search_finds_every_entry_with_exact_tier() {
        let text = std::str::from_utf8(DATA).expect("ASCII data");
        let mut prev: Option<&str> = None;
        let mut count = 0usize;
        for line in text.lines() {
            let (w, t) = line.split_once(' ').expect("word<space>tier");
            let t: u8 = t.parse().expect("digit tier");
            if let Some(p) = prev {
                assert!(p < w, "not strictly sorted: {p} >= {w}");
            }
            prev = Some(w);
            assert_eq!(tier(w), Some(t), "word={w}");
            count += 1;
        }
        assert!(count > 40_000, "unexpectedly small lexicon: {count}");
    }

    #[test]
    fn lookups_and_helpers() {
        assert!(is_word("hello"));
        assert!(is_word("Hello"));
        assert!(is_word("iPhone"));
        assert!(is_word("beautiful"));
        assert!(is_word("syrup"));
        assert!(is_word("gpt"));
        assert!(is_word("pixel"));
        assert!(is_word("rustup"));
        assert!(!is_word(""));
        assert!(!is_word("hellogj"));
        assert!(!is_word("sucl"));
        assert!(!is_word("ck")); // filtered 2-letter subtitle noise
        assert!(!is_word("nk"));

        assert!(is_short_candidate("so"));
        assert!(is_short_candidate("go"));
        assert!(is_short_candidate("no"));
        assert!(is_short_candidate("up"));
        assert!(is_short_candidate("ai"));
        assert!(is_short_candidate("ui"));
        assert!(is_short_candidate("vm"));
        assert!(is_short_candidate("i"));
        assert!(!is_short_candidate("ck"));
        assert!(!is_short_candidate("hello")); // len 5

        let is_word_plus_digits = |w: &str| strip_trailing_digits(w).is_some_and(is_word);
        assert!(is_word_plus_digits("gpt4"));
        assert!(is_word_plus_digits("win10"));
        assert!(is_word_plus_digits("note8"));
        assert!(is_word_plus_digits("covid19"));
        assert!(is_word_plus_digits("iPhone16"));
        assert!(!is_word_plus_digits("hello"));
        assert!(!is_word_plus_digits("1234"));
        assert!(!is_word_plus_digits("hellowu0"));

        // A3 character trigram LM separates English OOV words from missed-tone Bopomofo keys.
        assert!(looks_like_english_oov("starlink"), "starlink={}", char_lm_score("starlink"));
        assert!(looks_like_english_oov("antigravity"), "antigravity={}", char_lm_score("antigravity"));
        assert!(looks_like_english_oov("hypervisor"), "hypervisor={}", char_lm_score("hypervisor"));
        assert!(looks_like_english_oov("pydantic"), "pydantic={}", char_lm_score("pydantic"));
        assert!(!looks_like_english_oov("sucl"), "sucl={}", char_lm_score("sucl"));
        assert!(!looks_like_english_oov("elvu"), "elvu={}", char_lm_score("elvu"));
        assert!(!looks_like_english_oov("ckgjo"), "ckgjo={}", char_lm_score("ckgjo"));
        assert!(!looks_like_english_oov("5kek"));
        assert!(char_lm_score("starlink") > char_lm_score("sucl") + 0.8);
    }
}
