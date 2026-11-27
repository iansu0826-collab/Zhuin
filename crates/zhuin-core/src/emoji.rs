//! Emoji suggestions: keyword -> emoji, from Unicode CLDR zh-Hant annotations plus colloquial words
//! (see tools/build_emoji.py). The table is embedded in the binary.

use std::collections::HashMap;
use std::sync::OnceLock;

static DATA: &str = include_str!("../data/emoji_zh_tw.tsv");

fn index() -> &'static HashMap<&'static str, Vec<&'static str>> {
    static INDEX: OnceLock<HashMap<&'static str, Vec<&'static str>>> = OnceLock::new();
    INDEX.get_or_init(|| {
        DATA.lines()
            .filter(|l| !l.is_empty() && !l.starts_with('#'))
            .filter_map(|l| l.split_once('\t'))
            .map(|(k, v)| (k, v.split(' ').filter(|e| !e.is_empty()).collect()))
            .collect()
    })
}

/// Emoji for a word (best first); empty if none.
pub fn lookup(word: &str) -> &'static [&'static str] {
    let idx = index();
    if let Some(v) = idx.get(word) {
        return v.as_slice();
    }
    if word.contains('臺') {
        let norm = word.replace('臺', "台");
        if let Some(v) = idx.get(norm.as_str()) {
            return v.as_slice();
        }
    }
    &[]
}

#[cfg(test)]
mod tests {
    #[test]
    fn colloquial_and_cldr_keywords() {
        assert_eq!(&super::lookup("哈")[..2], &["😂", "🤣"]);
        assert!(super::lookup("謝謝").contains(&"🙏"));
        assert!(super::lookup("臉").is_empty()); // too generic, filtered out
        assert!(super::lookup("不存在的詞").is_empty());
    }
}
