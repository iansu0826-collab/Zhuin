//! Bopomofo (注音) syllable representation and parsing.

use std::fmt;

pub const INITIALS: [char; 21] = [
    'ㄅ', 'ㄆ', 'ㄇ', 'ㄈ', 'ㄉ', 'ㄊ', 'ㄋ', 'ㄌ', 'ㄍ', 'ㄎ', 'ㄏ', 'ㄐ', 'ㄑ', 'ㄒ', 'ㄓ', 'ㄔ',
    'ㄕ', 'ㄖ', 'ㄗ', 'ㄘ', 'ㄙ',
];
pub const MEDIALS: [char; 3] = ['ㄧ', 'ㄨ', 'ㄩ'];
pub const FINALS: [char; 13] = [
    'ㄚ', 'ㄛ', 'ㄜ', 'ㄝ', 'ㄞ', 'ㄟ', 'ㄠ', 'ㄡ', 'ㄢ', 'ㄣ', 'ㄤ', 'ㄥ', 'ㄦ',
];

pub const TONE2: char = '\u{02CA}'; // ˊ
pub const TONE3: char = '\u{02C7}'; // ˇ
pub const TONE4: char = '\u{02CB}'; // ˋ
pub const TONE5: char = '\u{02D9}'; // ˙ (light tone)

/// A Bopomofo syllable packed into 14 bits.
///
/// Layout: `initial(5) | medial(2) | final(4) | tone(3)`.
/// Tone: `0` = unspecified (user has not typed a tone), `1` = first tone
/// (no mark / space), `2..=4` = marked tones, `5` = light tone.
#[derive(Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord, Debug, Default)]
pub struct Syllable(u16);

impl Syllable {
    pub fn from_parts(initial: u8, medial: u8, final_: u8, tone: u8) -> Self {
        Syllable(
            ((initial as u16) << 9) | ((medial as u16) << 7) | ((final_ as u16) << 3) | tone as u16,
        )
    }
    pub fn from_raw(v: u16) -> Self {
        Syllable(v)
    }
    /// Validate and construct a `Syllable` from untrusted serialized bits.
    pub fn try_from_raw(v: u16) -> Option<Self> {
        let s = Syllable(v);
        if (v >> 14) != 0
            || s.initial() as usize > INITIALS.len()
            || s.medial() as usize > MEDIALS.len()
            || s.final_() as usize > FINALS.len()
            || s.tone() > 5
        {
            return None;
        }
        Some(s)
    }
    pub fn raw(self) -> u16 {
        self.0
    }
    pub fn initial(self) -> u8 {
        ((self.0 >> 9) & 0x1f) as u8
    }
    pub fn medial(self) -> u8 {
        ((self.0 >> 7) & 0x3) as u8
    }
    pub fn final_(self) -> u8 {
        ((self.0 >> 3) & 0xf) as u8
    }
    pub fn tone(self) -> u8 {
        (self.0 & 0x7) as u8
    }
    pub fn toneless(self) -> Syllable {
        Syllable(self.0 & !0x7)
    }
    pub fn with_tone(self, tone: u8) -> Syllable {
        Syllable(self.toneless().0 | tone as u16)
    }
}

impl fmt::Display for Syllable {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        if self.tone() == 5 {
            write!(f, "{}", TONE5)?;
        }
        if let Some(c) = self.initial().checked_sub(1).and_then(|i| INITIALS.get(i as usize)) {
            write!(f, "{}", c)?;
        }
        if let Some(c) = self.medial().checked_sub(1).and_then(|i| MEDIALS.get(i as usize)) {
            write!(f, "{}", c)?;
        }
        if let Some(c) = self.final_().checked_sub(1).and_then(|i| FINALS.get(i as usize)) {
            write!(f, "{}", c)?;
        }
        match self.tone() {
            2 => write!(f, "{}", TONE2),
            3 => write!(f, "{}", TONE3),
            4 => write!(f, "{}", TONE4),
            _ => Ok(()),
        }
    }
}

/// Classification of a single Bopomofo symbol character.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum BopomofoSym {
    /// Body symbol: `(slot, value)` where `slot` is `0` (initial), `1` (medial), or `2` (final),
    /// and `value` is 1-based into [`INITIALS`] / [`MEDIALS`] / [`FINALS`].
    Body(u8, u8),
    /// Marked tone `2..=5` (`ˊ`, `ˇ`, `ˋ`, `˙`).
    Tone(u8),
    /// Whitespace (first tone / syllable boundary).
    Space,
}

/// Classify a Bopomofo Unicode symbol (body, tone mark, or whitespace).
pub fn classify_sym(c: char) -> Option<BopomofoSym> {
    if let Some(i) = INITIALS.iter().position(|&x| x == c) {
        return Some(BopomofoSym::Body(0, i as u8 + 1));
    }
    if let Some(i) = MEDIALS.iter().position(|&x| x == c) {
        return Some(BopomofoSym::Body(1, i as u8 + 1));
    }
    if let Some(i) = FINALS.iter().position(|&x| x == c) {
        return Some(BopomofoSym::Body(2, i as u8 + 1));
    }
    match c {
        TONE2 => Some(BopomofoSym::Tone(2)),
        TONE3 => Some(BopomofoSym::Tone(3)),
        TONE4 => Some(BopomofoSym::Tone(4)),
        TONE5 => Some(BopomofoSym::Tone(5)),
        c if c.is_whitespace() => Some(BopomofoSym::Space),
        _ => None,
    }
}

/// Convert a `(slot, val)` body symbol back to its Bopomofo character.
pub fn body_char(slot: u8, val: u8) -> Option<char> {
    let idx = (val as usize).checked_sub(1)?;
    match slot {
        0 => INITIALS.get(idx).copied(),
        1 => MEDIALS.get(idx).copied(),
        2 => FINALS.get(idx).copied(),
        _ => None,
    }
}

#[derive(Default)]
struct Builder {
    parts: [u8; 3],
    last_slot: i8,
    has_body: bool,
    tone: u8,
}

impl Builder {
    fn new() -> Self {
        Builder { last_slot: -1, ..Default::default() }
    }
    fn flush(&mut self, out: &mut Vec<Syllable>, unset_tone: u8) {
        if self.has_body {
            let tone = if self.tone == 0 { unset_tone } else { self.tone };
            out.push(Syllable::from_parts(self.parts[0], self.parts[1], self.parts[2], tone));
        }
        *self = Builder::new();
    }
}

/// Parse a stream of Bopomofo symbols into syllables.
///
/// * A tone mark (`ˊˇˋ˙`) ends a syllable; `˙` may also precede a syllable.
/// * Whitespace ends a syllable and, if no tone was given, marks it first tone.
/// * A symbol that cannot extend the current syllable (slot order
///   initial < medial < final) starts a new one.
/// * Syllables that end without any tone get `unset_tone`
///   (`0` while typing, `1` when reading dictionary data).
pub fn parse_stream(s: &str, unset_tone: u8) -> Vec<Syllable> {
    let mut out = Vec::new();
    let mut cur = Builder::new();
    for c in s.chars() {
        match classify_sym(c) {
            None => {}
            Some(BopomofoSym::Body(slot, v)) => {
                if cur.has_body && (slot as i8) <= cur.last_slot {
                    cur.flush(&mut out, unset_tone);
                }
                cur.parts[slot as usize] = v;
                cur.last_slot = slot as i8;
                cur.has_body = true;
            }
            Some(BopomofoSym::Tone(t)) => {
                if cur.has_body {
                    cur.tone = t;
                    cur.flush(&mut out, unset_tone);
                } else if t == 5 {
                    cur.tone = 5; // prefix light tone
                }
            }
            Some(BopomofoSym::Space) => {
                if cur.has_body {
                    if cur.tone == 0 {
                        cur.tone = 1;
                    }
                    cur.flush(&mut out, unset_tone);
                }
            }
        }
    }
    cur.flush(&mut out, unset_tone);
    out
}

/// Parse dictionary-style readings (`ㄋㄧˇ ㄏㄠˇ`, first tone unmarked).
pub fn parse_reading(s: &str) -> Vec<Syllable> {
    parse_stream(s, 1)
}

pub fn format_reading(r: &[Syllable]) -> String {
    r.iter().map(|s| s.to_string()).collect::<Vec<_>>().join(" ")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parse_basic() {
        let r = parse_reading("ㄋㄧˇ ㄏㄠˇ");
        assert_eq!(r.len(), 2);
        assert_eq!(r[0].tone(), 3);
        assert_eq!(format_reading(&r), "ㄋㄧˇ ㄏㄠˇ");
    }

    #[test]
    fn first_tone_and_light_tone() {
        let r = parse_reading("ㄊㄚ ˙ㄇㄣ");
        assert_eq!(r[0].tone(), 1);
        assert_eq!(r[1].tone(), 5);
        assert_eq!(format_reading(&r), "ㄊㄚ ˙ㄇㄣ");
        // suffix form is accepted too
        assert_eq!(parse_reading("ㄇㄣ˙")[0], r[1]);
    }

    #[test]
    fn typing_stream_without_tones() {
        let r = parse_stream("ㄋㄧㄏㄠ", 0);
        assert_eq!(r.len(), 2);
        assert_eq!(r[0].tone(), 0);
        assert_eq!(r[1].toneless(), r[1]);
    }

    #[test]
    fn syllable_without_initial() {
        let r = parse_reading("ㄧˋ ㄑㄧˇ");
        assert_eq!(r.len(), 2);
        assert_eq!(r[0].initial(), 0);
    }
}
