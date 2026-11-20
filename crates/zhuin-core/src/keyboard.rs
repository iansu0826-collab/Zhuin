//! Keyboard layouts mapping physical keys to Bopomofo symbols.

use crate::bopomofo::{parse_stream, Syllable};

/// Standard (大千) layout.
pub fn dachen_key(c: char) -> Option<char> {
    Some(match c.to_ascii_lowercase() {
        '1' => 'ㄅ',
        'q' => 'ㄆ',
        'a' => 'ㄇ',
        'z' => 'ㄈ',
        '2' => 'ㄉ',
        'w' => 'ㄊ',
        's' => 'ㄋ',
        'x' => 'ㄌ',
        '3' => '\u{02C7}',
        'e' => 'ㄍ',
        'd' => 'ㄎ',
        'c' => 'ㄏ',
        '4' => '\u{02CB}',
        'r' => 'ㄐ',
        'f' => 'ㄑ',
        'v' => 'ㄒ',
        '5' => 'ㄓ',
        't' => 'ㄔ',
        'g' => 'ㄕ',
        'b' => 'ㄖ',
        '6' => '\u{02CA}',
        'y' => 'ㄗ',
        'h' => 'ㄘ',
        'n' => 'ㄙ',
        '7' => '\u{02D9}',
        'u' => 'ㄧ',
        'j' => 'ㄨ',
        'm' => 'ㄩ',
        '8' => 'ㄚ',
        'i' => 'ㄛ',
        'k' => 'ㄜ',
        ',' => 'ㄝ',
        '9' => 'ㄞ',
        'o' => 'ㄟ',
        'l' => 'ㄠ',
        '.' => 'ㄡ',
        '0' => 'ㄢ',
        'p' => 'ㄣ',
        ';' => 'ㄤ',
        '/' => 'ㄥ',
        '-' => 'ㄦ',
        ' ' => ' ',
        _ => return None,
    })
}

/// Convert raw keystrokes (Dachen layout) to Bopomofo text.
pub fn keys_to_bopomofo(keys: &str) -> String {
    keys.chars().filter_map(dachen_key).collect()
}

/// Convert raw keystrokes to syllables. Syllables lacking a tone key are
/// left with tone `0` (unspecified), so the engine may match any tone.
pub fn keys_to_syllables(keys: &str) -> Vec<Syllable> {
    parse_stream(&keys_to_bopomofo(keys), 0)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::bopomofo::format_reading;

    #[test]
    fn nihao() {
        // 你好: ㄋㄧˇ ㄏㄠˇ -> s u 3 c l 3
        let r = keys_to_syllables("su3cl3");
        assert_eq!(format_reading(&r), "ㄋㄧˇ ㄏㄠˇ");
    }

    #[test]
    fn space_is_first_tone() {
        let r = keys_to_syllables("g8 ");
        assert_eq!(r[0].tone(), 1);
    }
}

/// The Dachen keys that type `syl` (the inverse of [`dachen_key`]): Space for the first tone,
/// 6 3 4 for the marked tones, 7 for the light tone.
pub fn syllable_keys(syl: Syllable) -> String {
    const KEYS: &str = "1qaz2wsxedcrfv5tgbyhnujm8ik,9ol.0p;/-";
    let shown = syl.with_tone(1).to_string(); // the symbols without a tone mark
    let mut out = String::new();
    for sym in shown.chars() {
        if let Some(k) = KEYS.chars().find(|&k| dachen_key(k) == Some(sym)) {
            out.push(k);
        }
    }
    out.push(match syl.tone() {
        2 => '6',
        3 => '3',
        4 => '4',
        5 => '7',
        _ => ' ',
    });
    out
}

