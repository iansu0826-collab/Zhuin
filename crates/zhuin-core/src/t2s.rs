//! Traditional (Taiwan standard) to Simplified Chinese, with OpenCC's tw2s tables:
//! Taiwan variants first, then Traditional to Simplified, each phrase by phrase (longest match)
//! and then character by character.

use std::collections::HashMap;
use std::sync::OnceLock;

struct Table {
    map: HashMap<String, String>,
    max_len: usize, // in characters
}

impl Table {
    fn new(sources: &[&str]) -> Table {
        let mut map = HashMap::new();
        let mut max_len = 1;
        for src in sources {
            for line in src.lines() {
                let Some((from, to)) = line.split_once('\t') else { continue };
                let to = to.split(' ').next().unwrap_or("");
                if from.is_empty() || to.is_empty() {
                    continue;
                }
                max_len = max_len.max(from.chars().count());
                map.entry(from.to_string()).or_insert_with(|| to.to_string());
            }
        }
        Table { map, max_len }
    }

    fn convert(&self, text: &str) -> String {
        let chars: Vec<char> = text.chars().collect();
        let mut out = String::with_capacity(text.len());
        let mut i = 0;
        while i < chars.len() {
            let mut done = false;
            for len in (1..=self.max_len.min(chars.len() - i)).rev() {
                let piece: String = chars[i..i + len].iter().collect();
                if let Some(to) = self.map.get(&piece) {
                    out.push_str(to);
                    i += len;
                    done = true;
                    break;
                }
            }
            if !done {
                out.push(chars[i]);
                i += 1;
            }
        }
        out
    }
}

fn tables() -> &'static (Table, Table) {
    static T: OnceLock<(Table, Table)> = OnceLock::new();
    T.get_or_init(|| {
        (
            Table::new(&[include_str!("../data/t2s/TWVariantsRevPhrases.txt"), include_str!("../data/t2s/TWVariantsRev.txt")]),
            Table::new(&[include_str!("../data/t2s/TSPhrases.txt"), include_str!("../data/t2s/TSCharacters.txt")]),
        )
    })
}

/// Simplified Chinese for `text` (anything that is not Traditional Chinese is kept).
pub fn to_simplified(text: &str) -> String {
    let (variants, ts) = tables();
    ts.convert(&variants.convert(text))
}

#[cfg(test)]
mod tests {
    use super::to_simplified;

    #[test]
    fn converts_characters_and_phrases() {
        assert_eq!(to_simplified("這個軟體很好用"), "这个软体很好用"); // characters, not vocabulary
        assert_eq!(to_simplified("一目瞭然"), "一目了然");
        assert_eq!(to_simplified("台灣 iPhone 123，。"), "台湾 iPhone 123，。");
    }
}
