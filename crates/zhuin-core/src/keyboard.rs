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

/// Static lookup table of keys adjacent to `k` on the standard keyboard.
pub fn adjacent_keys_slice(k: char) -> &'static [char] {
    match k.to_ascii_lowercase() {
        '1' => &['2', 'q'],
        '2' => &['1', '3', 'q', 'w'],
        '3' => &['2', '4', 'w', 'e'],
        '4' => &['3', '5', 'e', 'r'],
        '5' => &['4', '6', 'r', 't'],
        '6' => &['5', '7', 't', 'y'],
        '7' => &['6', '8', 'y', 'u'],
        '8' => &['7', '9', 'u', 'i'],
        '9' => &['8', '0', 'i', 'o'],
        '0' => &['9', '-', 'o', 'p'],
        '-' => &['0', 'p'],
        'q' => &['w', '1', '2', 'a'],
        'w' => &['q', 'e', '2', '3', 'a', 's'],
        'e' => &['w', 'r', '3', '4', 's', 'd'],
        'r' => &['e', 't', '4', '5', 'd', 'f'],
        't' => &['r', 'y', '5', '6', 'f', 'g'],
        'y' => &['t', 'u', '6', '7', 'g', 'h'],
        'u' => &['y', 'i', '7', '8', 'h', 'j'],
        'i' => &['u', 'o', '8', '9', 'j', 'k'],
        'o' => &['i', 'p', '9', '0', 'k', 'l'],
        'p' => &['o', '0', '-', 'l', ';'],
        'a' => &['s', 'q', 'w', 'z'],
        's' => &['a', 'd', 'w', 'e', 'z', 'x'],
        'd' => &['s', 'f', 'e', 'r', 'x', 'c'],
        'f' => &['d', 'g', 'r', 't', 'c', 'v'],
        'g' => &['f', 'h', 't', 'y', 'v', 'b'],
        'h' => &['g', 'j', 'y', 'u', 'b', 'n'],
        'j' => &['h', 'k', 'u', 'i', 'n', 'm'],
        'k' => &['j', 'l', 'i', 'o', 'm', ','],
        'l' => &['k', ';', 'o', 'p', ',', '.'],
        ';' => &['l', 'p', '.', '/'],
        'z' => &['x', 'a', 's'],
        'x' => &['z', 'c', 's', 'd'],
        'c' => &['x', 'v', 'd', 'f'],
        'v' => &['c', 'b', 'f', 'g'],
        'b' => &['v', 'n', 'g', 'h'],
        'n' => &['b', 'm', 'h', 'j'],
        'm' => &['n', ',', 'j', 'k'],
        ',' => &['m', '.', 'k', 'l'],
        '.' => &[',', '/', 'l', ';'],
        '/' => &['.', ';'],
        _ => &[],
    }
}

/// Keys next to `k` on the keyboard (left, right, and the two touching it above and below).
pub fn adjacent_keys(k: char) -> Vec<char> {
    adjacent_keys_slice(k).to_vec()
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
    fn adjacent() {
        let mut s = adjacent_keys('s');
        s.sort();
        assert_eq!(s, vec!['a', 'd', 'e', 'w', 'x', 'z']);
        assert_eq!(adjacent_keys('1'), vec!['2', 'q']); // nothing left or above
        assert!(adjacent_keys('/').contains(&';'));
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

