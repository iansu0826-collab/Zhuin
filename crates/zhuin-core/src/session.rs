//! Interactive input session: the editing buffer behind an IME.
//!
//! A [`Session`] receives key events (already translated to US-QWERTY base
//! characters + a shift flag, or special keys) and maintains:
//!
//! * a buffer of typed syllables and punctuation with a **cursor**,
//! * the best converted sentence for that buffer (shown as the preedit),
//! * optional **per-word selections** ("pins") made from the candidate list,
//! * a **candidate list** for the word at the cursor, with paging,
//! * text that is ready to be **committed** to the application.
//!
//! Keeping all of this in Rust (rather than in the Windows shell) makes the
//! behaviour unit-testable on any platform.

use crate::bopomofo::{parse_stream, Syllable, FINALS, INITIALS, MEDIALS};
use crate::engine::is_han;
use crate::engine::{bopomofo_to_stream_tokens, Engine, Segment, StreamToken};
use crate::keyboard::{dachen_key, keys_to_bopomofo};
use crate::lexicon::UNK;

/// Escape a string as a JSON string literal (including surrounding quotes).
pub fn json_esc(s: &str) -> String {
    let mut out = String::with_capacity(s.len() + 2);
    out.push('"');
    for c in s.chars() {
        match c {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c if (c as u32) < 0x20 => {
                let _ = std::fmt::Write::write_fmt(&mut out, format_args!("\\u{:04x}", c as u32));
            }
            c => out.push(c),
        }
    }
    out.push('"');
    out
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Key {
    /// Printable key as on a US keyboard *without* Shift (letters lowercase).
    Char(char),
    Enter,
    Esc,
    Backspace,
    Delete,
    Left,
    Right,
    Up,
    Down,
    Home,
    End,
    PageUp,
    PageDown,
    Tab,
}

#[derive(Clone, Debug)]
pub struct Options {
    /// Keys that choose candidates on the current page, in order.
    pub select_keys: Vec<char>,
    /// Candidates per page (capped by `select_keys.len()`).
    pub per_page: usize,
    /// Commit the buffer together with a typed punctuation mark.
    pub commit_on_punct: bool,
    /// Type Chinese punctuation (full-width) instead of passing keys through.
    pub chinese_punct: bool,
    /// Maximum syllables/punctuation in the buffer.
    pub max_items: usize,
    /// Full-width (true) or half-width (false, default) Chinese mode.
    /// In full-width mode every printable character (Space, symbols, punctuation,
    /// Shift+letters, mixed English and numbers) is full-width.
    pub full_width: bool,
    /// Keep Ctrl Chinese punctuation (and the Ctrl+[ / Ctrl+] list) full-width even in
    /// half-width mode (true by default). When false, Ctrl punctuation follows `full_width`.
    pub half_width_full_punct: bool,
    /// Offer emoji related to the word at the cursor in the candidate list.
    pub emoji: bool,
    /// Mixed Chinese/English: letters that cannot be Bopomofo typed without tones become English.
    pub mixed_english: bool,
    /// Number keys type digits where they cannot be Bopomofo (2025, a lone 3, 5 + Enter).
    pub numbers: bool,
    /// When `numbers` is on, standalone top-row digits followed by Space (e.g. `5 `, `10 `, `20 `)
    /// default to digits instead of first-tone Chinese characters (still offered via Down);
    /// digits typed after Chinese syllables (e.g. 上班 `g;410 `) remain Chinese. Off by default.
    pub numbers_first: bool,
    /// Until keys form a character, a lone letter key (needs `mixed_english`), digit keys (need
    /// `numbers`) or a lone punctuation key show and commit as typed: `s` + Enter = s; Up still
    /// commits ㄋ. When false they are Bopomofo: `s` + Enter = ㄋ, `5` + Enter = 之, and `.` shows ㄡ
    /// (Enter still commits the mark). Space, the first-tone key, is not affected.
    pub alnum_first: bool,
    /// After a word is committed, offer the words that usually follow it (picked with Shift+key).
    pub assoc: bool,
    /// Typing an opening bracket also adds the closing one, with the cursor between them.
    pub auto_pair: bool,
    /// Shift+Left / Shift+Right select characters while composing; Enter adds the selection to
    /// the user words (its typed reading). Off by default.
    pub select_to_word: bool,
    /// Show and type Simplified Chinese (converted from the Traditional result).
    pub simplified: bool,
    /// Show and type 台 for 臺 (台灣, 舞台): how most people write it. The lexicon keeps the
    /// dictionary form 臺; this is applied wherever text is shown or committed. On by default.
    pub tai: bool,
    /// Emoji in the candidate list take no select key: the keys number the words only, and an
    /// emoji is picked with the arrow keys or the mouse. Off by default (the shell turns it on).
    pub emoji_unnumbered: bool,
    /// Toneless Zhuyin mode: users can type continuous Bopomofo without tone keys (optional tone
    /// keys and Space still lock tones/boundaries), decoded jointly via a symbol-level lattice.
    /// Disables lowercase auto-English while keeping Shift+letter uppercase English. Off by default.
    pub toneless: bool,
}

impl Default for Options {
    fn default() -> Self {
        Options {
            select_keys: "123456789".chars().collect(),
            per_page: 9,
            commit_on_punct: true,
            chinese_punct: true,
            max_items: 200,
            full_width: false,
            half_width_full_punct: true,
            emoji: true,
            mixed_english: true,
            numbers: true,
            numbers_first: false,
            alnum_first: true,
            assoc: false, // off by default (switched on in the settings)
            auto_pair: true,
            select_to_word: false,
            simplified: false,
            tai: true,
            emoji_unnumbered: false,
            toneless: false,
        }
    }
}

#[derive(Clone, Debug)]
enum Item {
    /// Typed keys of one finished syllable, e.g. `"su3"`.
    Syl(String),
    /// One Bopomofo body key in toneless mode (optionally with prefix `'7'` or suffix tone/Space),
    /// e.g. `"g"`, `"j"`, `"g4"`, `"u "`, `"7a"`. Adjacent `Sym` items are jointly segmented and
    /// decoded via the engine's symbol-level lattice.
    Sym(String),
    Punct(String),
    /// English typed in Chinese mode (mixed input), shown and committed as is.
    Eng(String),
}

#[derive(Clone, Debug)]
struct Pin {
    start: usize,
    end: usize,
    text: String,
    /// True for initial pins created by `Session::reconvert` so committing unedited reconverted
    /// words does not pollute `last_words` / `last_choice`.
    from_reconvert: bool,
}

#[derive(Clone, Debug)]
pub struct Cand {
    pub text: String,
    /// Number of syllables the word covers.
    pub len: usize,
    /// An English word or raw typed number: choosing it replaces the syllables with `Item::Eng`.
    pub english: bool,
    /// A derived number form (Chinese numerals, grouped or full-width digits): choosing it
    /// replaces the syllables with `Item::Punct` and groups it under `GROUP_NUMBER`.
    pub number_form: bool,
    /// An emoji suggestion inserted from `crate::emoji`.
    pub emoji: bool,
    /// Syllables before the list's first syllable where this candidate starts (a user word that
    /// covers the word at the cursor but begins earlier, e.g. 選字 listed on 自).
    pub back: usize,
}

#[derive(Debug)]
struct Choosing {
    cands: Vec<Cand>,
    page: usize,
    sel: usize,
    /// Global item index where the candidates' words start.
    first_item: usize,
    /// Expanded into a grid (Tab): pages of `grid_cols() * GRID_ROWS` candidates.
    expanded: bool,
    /// Bopomofo of the word being replaced, e.g. "ㄍㄜˋ" (shown above the list).
    reading: String,
    /// The candidate that reads the digit keys the other way (10個 / 半個), if any.
    reread: Option<Reread>,
}

/// The other reading of digit keys and the syllable after them (`10ek4` = 10個 or 半個), offered as
/// candidate `idx`: choosing it replaces items `start..end` with `items`.
#[derive(Debug)]
struct Reread {
    idx: usize,
    text: String,
    start: usize,
    end: usize,
    items: Vec<Item>,
    /// Items right after `end` that are part of the candidate too (they stay as they are).
    tail: usize,
    /// To remember: the keys without the tone, and whether they mean the number.
    pref: Option<(String, bool)>,
}

/// Rows of the expanded candidate grid.
const GRID_ROWS: usize = 6;

/// The texts of a quick-text code typed as English item `item`.
#[derive(Debug)]
struct QuickMenu {
    item: usize,
    code: String,
    cands: Vec<String>,
    sel: usize,
}

/// Associated phrases offered after a commit.
#[derive(Debug)]
struct Assoc {
    cands: Vec<String>,
    page: usize,
}

/// Kinds of candidates, for grouping in the window (see [`Session::page_info`]).
pub const GROUP_OTHER: u32 = 0;
pub const GROUP_WORD: u32 = 1;
pub const GROUP_CHAR: u32 = 2;
pub const GROUP_EMOJI: u32 = 3;
pub const GROUP_ENGLISH: u32 = 4;
pub const GROUP_NUMBER: u32 = 5;
/// Flag: one of the user's own words.
pub const FLAG_USER_WORD: u32 = 0x100;
/// Flag: picked by the user before (learning).
pub const FLAG_LEARNED: u32 = 0x200;

#[derive(Clone, PartialEq, Eq)]
struct EngineRenderSig {
    fuzzy: u8,
    typo: bool,
    light_tone_lenient: bool,
    learning: bool,
    use_rerank: bool,
    has_rerank: bool,
    use_last_words: bool,
    mutation_gen: u64,
}

impl EngineRenderSig {
    /// The same settings; what was learned in between may differ.
    fn same_settings(&self, o: &Self) -> bool {
        Self { mutation_gen: 0, ..self.clone() } == Self { mutation_gen: 0, ..o.clone() }
    }
    fn of(eng: &Engine) -> Self {
        Self {
            fuzzy: eng.opts.fuzzy,
            typo: eng.opts.typo,
            light_tone_lenient: eng.opts.light_tone_lenient,
            learning: eng.learning(),
            use_rerank: eng.use_rerank,
            has_rerank: eng.rerank.get().is_some(),
            use_last_words: eng.use_last_words,
            mutation_gen: eng.mutation_gen(),
        }
    }
}

/// Everything the conversion of a run of `U` (syllables, or tokens of a toneless stream) depends on.
#[derive(Clone, PartialEq, Eq)]
struct RunCacheKey<U> {
    units: Vec<U>,
    pins: Vec<RunPin>,
    after_number: bool,
    ctx_u: u32,
    ctx_v: u32,
    ctx_neural: String,
    eng: EngineRenderSig,
}

/// How a long run is decoded piece by piece, so that a key never costs more than decoding a short
/// composition. Runs of up to `whole` units are decoded at once. A longer one is cut at a word
/// boundary `cut` units into each `window`; a piece before the cut keeps its words until one of
/// its own keys or picks changes.
struct Pieces {
    whole: usize,
    window: usize,
    cut: std::ops::RangeInclusive<usize>,
}
/// Units are syllables.
const SYL_PIECES: Pieces = Pieces { whole: 40, window: 30, cut: 14..=20 };
/// Units are toneless Bopomofo symbols (two to three per syllable).
const SYM_PIECES: Pieces = Pieces { whole: 90, window: 66, cut: 30..=44 };
/// Windows remembered between keys: the one a growing run is cut in was decoded some keys ago.
const DECODED_KEPT: usize = 64;

/// Words before a cut that the next piece continues.
const CONTEXT_WORDS: usize = 8;

type RunPin = (usize, usize, String);

/// Move a word from a piece starting at `from` to one starting at `to`.
fn shift(w: &mut Segment, from: usize, to: usize) {
    for x in [&mut w.start, &mut w.end].into_iter().chain(&mut w.syl_ends) {
        *x = *x - from + to;
    }
}

/// The pins inside `[from, to)`, relative to `from`.
fn pins_within(pins: &[RunPin], from: usize, to: usize) -> Vec<RunPin> {
    pins.iter().filter(|p| p.0 >= from && p.1 <= to).map(|p| (p.0 - from, p.1 - from, p.2.clone())).collect()
}

/// A run as it was decoded for the previous key.
struct Before<'a, U> {
    units: &'a [U],
    pins: &'a [RunPin],
    best: &'a [Segment],
    /// Where its pieces end (the last one at the end of the run).
    cuts: &'a [usize],
}

/// Decode a run longer than `size.whole`, keeping the pieces of `before` that did not change.
/// `decode(from, to, words so far)` decodes `units[from..to]`. Returns the words and the cuts.
fn decode_pieces<U: PartialEq>(
    size: &Pieces,
    units: &[U],
    pins: &[RunPin],
    before: Option<Before<U>>,
    mut decode: impl FnMut(usize, usize, &[Segment]) -> Vec<Segment>,
) -> (Vec<Segment>, Vec<usize>) {
    let n = units.len();
    let mut out: Vec<Segment> = Vec::new();
    let mut cuts: Vec<usize> = Vec::new();
    // Pieces kept after the changed part: (start in the old run, end in the old run).
    let mut tail: Vec<(usize, usize)> = Vec::new();
    let (mut from, mut to) = (0, n);
    if let Some(b) = &before {
        let m = b.units.len();
        let max = n.min(m);
        let same_head = (0..max).take_while(|&i| units[i] == b.units[i]).count();
        let same_tail = (0..max - same_head).take_while(|&i| units[n - 1 - i] == b.units[m - 1 - i]).count();
        // No pin, old or new, differs in the piece or crosses its ends.
        let same_pins = |s: usize, e: usize, s2: usize, e2: usize| {
            let crosses = |pins: &[RunPin], s: usize, e: usize| pins.iter().any(|p| (p.0 < s && s < p.1) || (p.0 < e && e < p.1));
            !crosses(b.pins, s, e) && !crosses(pins, s2, e2) && pins_within(b.pins, s, e) == pins_within(pins, s2, e2)
        };
        let old: Vec<(usize, usize)> =
            b.cuts.iter().scan(0, |s, &e| Some((std::mem::replace(s, e), e))).collect();
        let mut head = old.iter().take_while(|&&(s, e)| e <= same_head && same_pins(s, e, s, e)).count();
        let keep = old[head..]
            .iter()
            .rev()
            .take_while(|&&(s, e)| m - s <= same_tail && same_pins(s, e, n - (m - s), n - (m - e)))
            .count();
        let mut first_tail = old.len() - keep;
        let at = |i: usize| if i < old.len() { n - (m - old[i].0) } else { n };
        from = if head == 0 { 0 } else { old[head - 1].1 };
        to = at(first_tail);
        // A change next to a cut may form a word across it: decode short remains with a neighbour.
        if from < to && to - from < *size.cut.start() {
            if head > 0 && to - old[head - 1].0 <= size.window {
                head -= 1;
                from = old[head].0;
            }
            if first_tail < old.len() && at(first_tail + 1) - from <= size.window {
                first_tail += 1;
                to = at(first_tail);
            }
        }
        cuts.extend(old[..head].iter().map(|p| p.1));
        out.extend(b.best.iter().filter(|w| w.end <= from).cloned());
        tail = old[first_tail..].to_vec();
    }
    while from < to {
        let mut end = to;
        let mut words = if to - from > size.whole { decode(from, from + size.window, &out) } else { Vec::new() };
        if !words.is_empty() {
            let free = |e: usize| !pins.iter().any(|p| p.0 < from + e && from + e < p.1);
            let ends = || words.iter().map(|w| w.end).filter(|&e| e < size.window && free(e));
            let cut = ends().filter(|e| size.cut.contains(e)).max().or_else(|| ends().min_by_key(|e| e.abs_diff(*size.cut.end())));
            match cut {
                Some(c) => {
                    words.retain(|w| w.end <= c);
                    end = from + c;
                }
                None => words.clear(),
            }
        }
        if words.is_empty() {
            words = decode(from, to, &out);
        }
        words.iter_mut().for_each(|w| shift(w, 0, from));
        out.extend(words);
        cuts.push(end);
        from = end;
    }
    if let Some(b) = &before {
        let m = b.units.len();
        for (s, e) in tail {
            out.extend(b.best.iter().filter(|w| w.start >= s && w.end <= e).cloned().map(|mut w| {
                shift(&mut w, s, n - (m - s));
                w
            }));
            cuts.push(n - (m - e));
        }
    }
    (out, cuts)
}

/// What the words of a piece continue: the run's own context, or the words before the piece.
fn piece_context(eng: &Engine, run: &crate::engine::Context, from: usize, before: &[Segment]) -> crate::engine::Context {
    if from == 0 {
        return run.clone();
    }
    let text: String = before[before.len().saturating_sub(CONTEXT_WORDS)..].iter().map(|w| w.text.as_str()).collect();
    eng.context_of(&text)
}

/// The last decoded windows, newest last.
struct Decoded<K, V>(std::collections::VecDeque<(K, V)>);

impl<K, V> Default for Decoded<K, V> {
    fn default() -> Self {
        Decoded(Default::default())
    }
}

impl<K: PartialEq, V: Clone> Decoded<K, V> {
    fn get_or(&mut self, key: K, decode: impl FnOnce() -> V) -> V {
        if let Some((_, v)) = self.0.iter().rev().find(|(k, _)| *k == key) {
            return v.clone();
        }
        let v = decode();
        if self.0.len() >= DECODED_KEPT {
            self.0.pop_front();
        }
        self.0.push_back((key, v.clone()));
        v
    }
}

/// A run of syllables (`U` = [`Syllable`]) or toneless symbols ([`StreamToken`]) as converted.
struct RunView<U> {
    first: usize,
    best: Vec<Segment>,
    /// Where the pieces of `best` end (see [`Pieces`]).
    cuts: Vec<usize>,
    /// Standalone untoned digits or a lone letter (toneless mode), shown as typed in the preedit.
    raw_text: Option<String>,
    /// What it was converted from; `key.units` is the input.
    key: RunCacheKey<U>,
}

impl<U> RunView<U> {
    /// The item after its last one.
    fn end(&self) -> usize {
        self.first + self.key.units.len()
    }
    fn has(&self, item: usize) -> bool {
        self.first <= item && item < self.end()
    }
}

struct Unit {
    start: usize,
    end: usize,
    text: String,
    /// Exclusive item-index end of each character in `text` (one per char for Chinese words).
    syl_ends: Vec<usize>,
}

struct View {
    text: String,
    cursor_u16: usize,
    runs: Vec<RunView<Syllable>>,
    stream_runs: Vec<RunView<StreamToken>>,
    /// Display units in item order.
    units: Vec<Unit>,
    /// Sorted item indices corresponding to decoded character boundaries (for 1-char cursor steps).
    char_stops: Vec<usize>,
}

/// The list opened by Ctrl+[ / Ctrl+]: the default bracket is already in the buffer at `item`;
/// picking another one replaces it.
#[derive(Debug)]
struct PunctMenu {
    item: usize,
    cands: Vec<String>,
    page: usize,
    sel: usize,
    /// For an English/number item: (index in `cands`, raw keys) of the Bopomofo conversion choice.
    english_keys: Option<(usize, String)>,
    /// For an English word that ends with keys spelling Chinese: (index of that choice in `cands`,
    /// byte position where the Chinese starts) — release + ru = release雞, carplay + 103 = carplay版.
    english_split: Option<(usize, usize)>,
}

/// Actions offered by right-clicking a candidate.
#[derive(Clone, Copy, Debug, PartialEq)]
enum CandAction {
    Use,
    Pin,
    Unpin,
    Forget,
    Copy,
}

impl CandAction {
    fn label(self) -> &'static str {
        match self {
            CandAction::Use => "選用",
            CandAction::Pin => "加入自訂詞彙（固定優先）",
            CandAction::Unpin => "從自訂詞彙刪除",
            CandAction::Forget => "清除學習紀錄",
            CandAction::Copy => "複製",
        }
    }
}

/// The action list for one candidate; the candidate list it came from is kept to return to.
#[derive(Debug)]
struct CandMenu {
    back: Choosing,
    idx: usize,
    actions: Vec<CandAction>,
    sel: usize,
}

/// The `` ` `` menu: first the list of categories (`cat` = None), then a grid of symbols.
#[derive(Debug, Default)]
struct SymbolMenu {
    cat: Option<usize>,
    page: usize,
    sel: usize,
}

#[derive(Default)]
pub struct Session {
    /// Index of the English item being typed, if any.
    eng_item: Option<usize>,
    /// The English item whose end is not settled yet: the user has only typed on since, see
    /// [`Session::settle_english_tail`].
    eng_tail: Option<usize>,
    punct_menu: Option<PunctMenu>,
    symbols: Option<SymbolMenu>,
    quick_text: Vec<String>,
    /// Quick-text codes (lower case) and their texts: typing a code as an English word offers them.
    quick_codes: Vec<(String, String)>,
    quick: Option<QuickMenu>,
    /// A code whose list the user closed with Esc (not offered again until the word changes).
    quick_dismissed: Option<String>,
    opts: Options,
    items: Vec<Item>,
    pending: String,
    cursor: usize,
    pins: Vec<Pin>,
    /// Items made from keys first shown as English: (first item, end, the keys as typed). Offered in
    /// the candidate list to turn them back.
    raw_keys: Vec<(usize, usize, String)>,
    choosing: Option<Choosing>,
    cand_menu: Option<CandMenu>,
    assoc: Option<Assoc>,
    /// The last word of a commit, to offer associated phrases for once the buffer is empty.
    assoc_from: Option<String>,
    commit: String,
    view: Option<View>,
    /// Windows decoded for recent keys, for cutting long runs.
    decoded: std::cell::RefCell<Decoded<RunCacheKey<Syllable>, Vec<Segment>>>,
    decoded_stream: std::cell::RefCell<Decoded<RunCacheKey<StreamToken>, Vec<Segment>>>,
    /// Text the user asked to copy (the shell puts it on the clipboard).
    clipboard: Option<String>,
    /// `word<TAB>reading` the user asked to add to the user word list.
    new_user_word: Option<String>,
    /// Where the caret goes after the commit: < 0 = that many UTF-16 units before its end (inside
    /// a bracket pair still open); > 0 = the commit is a closing bracket that may instead step
    /// over the same character right after the caret. See [`Session::take_caret_move`].
    caret_move: i32,
    /// A closing bracket committed after the caret (the composition ended inside the pair):
    /// typing it next steps over it.
    outside_close: Option<String>,
    /// Shift+arrow selection while composing: the item where it started (the other end is the
    /// cursor).
    sel_anchor: Option<usize>,
    /// "已加入自訂詞彙：…" after Enter added the selection (taken by the caller).
    notice: Option<String>,
    /// A user word deleted from the candidate actions, for the caller to remove from user_words.tsv.
    removed_user_word: Option<String>,
    /// Index of a closing bracket added automatically (typing it again steps over it).
    auto_close: Option<usize>,
    /// The last two words before the composition (from the document, or what was just
    /// committed): the context the first words are converted in.
    context: crate::engine::Context,
    /// Rolling paragraph history (up to 64 chars) before the caret, synced from the document when
    /// available and appended on commits/associated picks for 64-char neural context & prediction.
    history: String,
    /// The text put back into the composition by [`Session::reconvert`]: Esc gives it back
    /// unchanged instead of deleting it.
    reconverted: Option<String>,
}

/// Chinese punctuation typed with Ctrl (+ Shift), matching ASUS Smart Input / Microsoft New Phonetic:
/// `Ctrl+,` ， `Ctrl+.` 。 `Ctrl+'` 、 `Ctrl+;` ； `Ctrl+[` 「 `Ctrl+]` 」 and with Shift:
/// `:` ： `?` ？ `!` ！ `{` 『 `}` 』 `(` （ `)` ） `_` —.
/// `c` is the key as on a US keyboard *without* Shift (so `?` is `/` + shift).
pub fn ctrl_punct_for(c: char, shift: bool) -> Option<&'static str> {
    Some(match (c, shift) {
        (',', false) => "，",
        ('.', false) => "。",
        ('\'', false) => "、",
        (';', false) => "；",
        (';', true) => "：",
        ('/', true) => "？",
        ('1', true) => "！",
        ('[', false) => "「",
        (']', false) => "」",
        ('[', true) => "『",
        (']', true) => "』",
        ('9', true) => "（",
        ('0', true) => "）",
        ('-', true) => "—",
        _ => return None,
    })
}

/// Half-width form of punctuation / symbols (used in half-width mode).
/// Chinese punctuation becomes ordinary ASCII punctuation; full-width ASCII variants
/// (U+FF01..U+FF5E) become ASCII; anything without a half-width form is unchanged.
pub fn to_half(s: &str) -> String {
    s.chars()
        .map(|c| match c {
            '，' | '、' => ',',
            '。' => '.',
            '；' => ';',
            '：' => ':',
            '？' => '?',
            '！' => '!',
            '「' | '」' | '“' | '”' => '"',
            '『' | '』' | '‘' | '’' => '\'',
            '（' => '(',
            '）' => ')',
            '—' => '-',
            '～' => '~',
            '　' => ' ',
            '\u{FF01}'..='\u{FF5E}' => char::from_u32(c as u32 - 0xFEE0).unwrap_or(c),
            _ => c,
        })
        .collect()
}

/// Full-width form of a printable ASCII character.
pub fn to_full(c: char) -> char {
    match c {
        ' ' => '　',
        '!'..='~' => char::from_u32(c as u32 + 0xFEE0).unwrap_or(c),
        _ => c,
    }
}

/// Full-width form of every printable ASCII character in `s`.
pub fn to_full_str(s: &str) -> String {
    s.chars().map(to_full).collect()
}

/// Mixed input rule: Chinese syllables are always ended by a tone key or Space, so keys typed in
/// a row that split into two or more syllables, or into a syllable that does not exist, are English.
/// `complete`: the run has ended (Space), so a partial syllable (ㄍ alone) counts as invalid too.
fn looks_english(eng: &Engine, keys: &str, complete: bool) -> bool {
    let syl = parse_stream(&keys_to_bopomofo(keys), 0);
    match syl.as_slice() {
        [] => false,
        // With adjacent-key typos on, a syllable one key away from a real one (ㄎㄧ for ㄋㄧ) stays
        // Bopomofo while typing: its tone key decides (Space still ends an English word).
        [s] => !eng.is_valid_syllable(*s) && (complete || !(eng.is_syllable_prefix(*s) || eng.typo_fixable(*s))),
        _ => true,
    }
}

/// Typed keys as Bopomofo text with tone marks, syllable by syllable: "cl3" -> "ㄏㄠˇ", "cc" -> "ㄏㄏ".
fn keys_as_bopomofo(keys: &str) -> String {
    let syl = parse_stream(&keys_to_bopomofo(keys), 0);
    if syl.is_empty() {
        return keys_to_bopomofo(keys).replace(' ', "");
    }
    syl.iter().map(|s| s.to_string()).collect()
}

/// Only Bopomofo keys (lowercase letters, digits and , . / ; -), so the text can be read as Bopomofo.
fn is_bopomofo_keys(t: &str) -> bool {
    !t.is_empty() && t.chars().all(|c| dachen_key(c).is_some() && c != ' ')
}

/// Split Bopomofo keys into one key string per syllable (same rule as typing).
fn split_syllable_keys(keys: &str) -> Vec<String> {
    let mut out = Vec::new();
    let mut cur = String::new();
    for c in keys.chars() {
        let mut test = cur.clone();
        test.push(c);
        if !cur.is_empty() && parse_stream(&keys_to_bopomofo(&test), 0).len() >= 2 {
            out.push(std::mem::take(&mut cur));
            cur.push(c);
        } else {
            cur = test;
        }
    }
    if !cur.is_empty() {
        out.push(cur);
    }
    out
}

/// The keys (ending with a tone key or Space) spell exactly one syllable that a real word has,
/// with that tone.
fn real_syllable(eng: &Engine, keys: &str) -> bool {
    if keys.chars().any(|c| dachen_key(c).is_none()) {
        return false; // a symbol among them would be lost (C#正)
    }
    let syl = parse_stream(&keys_to_bopomofo(keys), 0);
    let [one] = syl.as_slice() else { return false };
    eng.lex.lookup(&[one.toneless().raw()]).iter().any(|&id| {
        let e = eng.lex.entry(id);
        !e.is_alias() && e.reading.first().map(|r| r.tone()) == Some(one.tone())
    })
}

/// Slot of a lowercase Bopomofo key in a syllable: 0 initial, 1 medial, 2 final.
fn key_slot(c: char) -> Option<usize> {
    if c.is_ascii_uppercase() {
        return None; // a capital is typed on purpose: English
    }
    let b = dachen_key(c)?;
    if INITIALS.contains(&b) {
        Some(0)
    } else if MEDIALS.contains(&b) {
        Some(1)
    } else if FINALS.contains(&b) {
        Some(2)
    } else {
        None
    }
}

/// The keys of one syllable typed out of order, put back in order (us = ㄧㄋ -> su = ㄋㄧ).
/// Each slot (initial, medial, final) holds at most one key, so the order is never in doubt.
/// None when the keys are already in order, repeat a slot, or are not all Bopomofo letters
/// (tone keys, digits only).
fn reordered_syllable_keys(keys: &str) -> Option<String> {
    if keys.chars().count() < 2 || is_digits(keys) {
        return None;
    }
    let mut slots: [Option<char>; 3] = [None; 3];
    let mut prev = 0;
    let mut in_order = true;
    for (n, c) in keys.chars().enumerate() {
        let s = key_slot(c)?;
        if slots[s].is_some() {
            return None;
        }
        if n > 0 && s < prev {
            in_order = false;
        }
        prev = s;
        slots[s] = Some(c);
    }
    if in_order {
        return None;
    }
    Some(slots.iter().flatten().collect())
}

/// The end of `word` typed as one syllable out of order before tone key `tone`: where those keys
/// start and the syllable's keys in order with the tone (us + 3 -> su3 = ㄋㄧˇ). The longest
/// such run wins; it may be the whole word.
fn trailing_reordered_syllable(eng: &Engine, word: &str, tone: char) -> Option<(usize, String)> {
    let mut best = None;
    for (i, _) in word.char_indices().rev() {
        let suffix = &word[i..];
        if suffix.chars().count() > 3 {
            break;
        }
        if let Some(keys) = reordered_syllable_keys(suffix) {
            let keys = format!("{keys}{tone}");
            if real_syllable(eng, &keys) {
                best = Some((i, keys));
            }
        }
    }
    best
}

/// Only digits 0-9.
fn is_digits(t: &str) -> bool {
    !t.is_empty() && t.chars().all(|c| c.is_ascii_digit())
}

/// An emoji candidate (explicitly flagged when inserted from `crate::emoji`).
fn is_emoji_cand(c: &Cand) -> bool {
    c.emoji
}

/// A number typed in Chinese mode (digits, with . or , inside: 3.14, 1,000).
fn is_number_word(t: &str) -> bool {
    t.starts_with(|c: char| c.is_ascii_digit()) && t.chars().all(|c| c.is_ascii_digit() || c == '.' || c == ',')
}

/// True when `t` is a Chinese numeral or full-width number (e.g. 十, 一百二十三, 壹拾, １０).
fn is_chinese_number_word(t: &str) -> bool {
    if t.is_empty() || t == "點" {
        return false;
    }
    t.chars().all(|c| {
        matches!(
            c,
            '零' | '一' | '二' | '三' | '四' | '五' | '六' | '七' | '八' | '九'
                | '十' | '百' | '千' | '萬' | '億' | '兆' | '兩' | '點'
                | '壹' | '貳' | '參' | '肆' | '伍' | '陸' | '柒' | '捌' | '玖'
                | '拾' | '佰' | '仟'
                | '０'..='９' | '．' | '，'
        )
    }) && t.chars().any(|c| c != '點' && c != '．' && c != '，')
}

/// True when `item` represents a typed or converted number (ASCII, full-width, or Chinese numeral)
/// so following measure words (個, 年, 天, 塊 ...) receive the `after_number` boost.
fn item_is_number(item: &Item) -> bool {
    match item {
        Item::Eng(t) => is_number_word(t.trim_end()),
        Item::Punct(t) => {
            let s = t.trim_end();
            is_number_word(s) || is_chinese_number_word(s)
        }
        _ => false,
    }
}

/// True when `keys` (consisting of digits with optional `.` or `,`) cannot be a single valid
/// Bopomofo syllable or syllable prefix (ignoring adjacent-key typo tolerance so `1.` / `1,`
/// are not intercepted as Bopomofo typos).
fn is_non_syllable_number(eng: &Engine, keys: &str) -> bool {
    if !is_number_word(keys) {
        return false;
    }
    let syl = parse_stream(&keys_to_bopomofo(keys), 0);
    match syl.as_slice() {
        [] => false,
        [s] => !eng.is_valid_syllable(*s) && !eng.is_syllable_prefix(*s),
        _ => true,
    }
}

/// A whole number (at most 16 digits) in Chinese: everyday (一百二十三) or formal (壹佰貳拾參).
fn chinese_number(n: u64, formal: bool) -> String {
    let digits: [&str; 10] = if formal {
        ["零", "壹", "貳", "參", "肆", "伍", "陸", "柒", "捌", "玖"]
    } else {
        ["零", "一", "二", "三", "四", "五", "六", "七", "八", "九"]
    };
    let small: [&str; 4] = if formal { ["仟", "佰", "拾", ""] } else { ["千", "百", "十", ""] };
    let big = ["", "萬", "億", "兆"];
    if n == 0 {
        return digits[0].to_string();
    }
    // groups of four digits, highest first
    let mut groups = Vec::new();
    let mut m = n;
    while m > 0 {
        groups.push((m % 10000) as u32);
        m /= 10000;
    }
    let mut out = String::new();
    let mut zero = false; // a 零 is owed before the next digit
    for (gi, &g) in groups.iter().enumerate().rev() {
        if g == 0 {
            zero = !out.is_empty();
            continue;
        }
        if !out.is_empty() && g < 1000 {
            zero = true;
        }
        for (k, p) in [1000u32, 100, 10, 1].iter().enumerate() {
            let d = (g / p % 10) as usize;
            if d == 0 {
                if !out.is_empty() {
                    zero = true;
                }
                continue;
            }
            if zero {
                out.push_str(digits[0]);
                zero = false;
            }
            out.push_str(digits[d]);
            out.push_str(small[k]);
        }
        out.push_str(big[gi]);
        zero = false;
    }
    // everyday style: 十, 十五, 十萬 rather than 一十 ...
    if !formal && out.starts_with("一十") {
        out = out["一".len()..].to_string();
    }
    out
}

/// Other ways to write a typed number: 一百二十三, 壹佰貳拾參, 1,234 and full-width digits.
fn number_forms(word: &str) -> Vec<String> {
    let plain: String = word.chars().filter(|&c| c != ',').collect();
    let mut out = Vec::new();
    let (int, frac) = match plain.split_once('.') {
        Some((a, b)) => (a, Some(b)),
        None => (plain.as_str(), None),
    };
    if int.is_empty() || int.len() > 16 || !is_digits(int) || frac.is_some_and(|f| !is_digits(f) || f.is_empty()) {
        return out;
    }
    let n: u64 = int.parse().unwrap_or(0);
    let daily = ["零", "一", "二", "三", "四", "五", "六", "七", "八", "九"];
    match frac {
        Some(f) => {
            let tail: String = f.chars().map(|c| daily[c as usize - '0' as usize]).collect();
            out.push(format!("{}點{}", chinese_number(n, false), tail));
        }
        None => {
            out.push(chinese_number(n, false));
            out.push(chinese_number(n, true));
            if int.len() >= 4 && !word.contains(',') {
                // 1234567 -> 1,234,567
                let mut grouped = String::new();
                for (i, c) in int.chars().enumerate() {
                    if i > 0 && (int.len() - i) % 3 == 0 {
                        grouped.push(',');
                    }
                    grouped.push(c);
                }
                out.push(grouped);
            }
        }
    }
    out.push(word.chars().map(|c| char::from_u32(c as u32 + 0xFEE0).filter(|_| c.is_ascii_graphic()).unwrap_or(c)).collect());
    out.dedup();
    out
}

/// Candidate strings obtained by removing 1 key that is physically adjacent on the Dachen
/// keyboard to an immediate neighbor (handles non-duplicate extra keystrokes like `sdu` -> `su`,
/// `uji` -> `ji`, `qa/` -> `q/`).
fn drop_one_adjacent_key_candidates(word: &str) -> Vec<String> {
    let bytes = word.as_bytes();
    if bytes.len() < 2 || !word.is_ascii() {
        return Vec::new();
    }
    let mut out = Vec::new();
    for i in 0..bytes.len() {
        let cur = bytes[i] as char;
        let adj = crate::keyboard::adjacent_keys(cur);
        let adj_prev = i > 0 && adj.contains(&(bytes[i - 1] as char));
        let adj_next = i + 1 < bytes.len() && adj.contains(&(bytes[i + 1] as char));
        if !adj_prev && !adj_next {
            continue;
        }
        let mut s = String::with_capacity(bytes.len() - 1);
        s.push_str(&word[..i]);
        s.push_str(&word[i + 1..]);
        if !out.contains(&s) {
            out.push(s);
        }
    }
    out
}

/// Collapse runs of consecutive identical keys in `word` (e.g. `"jji"` -> `"ji"`,
/// `"uu."` -> `"u."`, `"cll"` -> `"cl"`). Returns `None` if no adjacent duplicate exists.
fn collapse_consecutive_dups(word: &str) -> Option<String> {
    let mut out = String::with_capacity(word.len());
    let mut prev: Option<char> = None;
    let mut changed = false;
    for c in word.chars() {
        if prev == Some(c) {
            changed = true;
            continue;
        }
        out.push(c);
        prev = Some(c);
    }
    changed.then_some(out)
}

enum DuplicateResolution {
    Replace(Vec<String>),
    Split(usize, String),
}

/// True when `prefix` looks like a standalone English word (built-in, learned, `<word><digits>`,
/// or a strongly English-like OOV word under the A3 char trigram LM) that should stay English
/// rather than being merged into a missed-tone Chinese rescue.
fn is_strong_english_prefix(eng: &Engine, prefix: &str) -> bool {
    (prefix.len() >= 3 && (eng.is_common_english(prefix, 4) || eng.is_english_plus_digits(prefix)))
        || (prefix.len() >= 4 && crate::english::looks_like_english_oov(prefix))
}

/// A number followed by a measure word, typed in one go and ended by a tone key or Space `end`
/// (`10ek` + 4 = 10個, `2.5ek` + 4 = 2.5個, `51o` + Space = 5杯): where the syllable starts. The digits
/// are Bopomofo keys too, so without this `10` would be taken for ㄅㄢ with its tone left out (半個).
/// After any other syllable the missed tone is likelier (`52l4` = 知道), unless the user chose the
/// number for these keys before; keys the user chose the Chinese for are left alone.
fn number_measure_split(eng: &Engine, word: &str, end: char) -> Option<usize> {
    if is_number_word(word) || word.chars().any(|c| c.is_ascii_uppercase()) {
        return None;
    }
    let b = word.as_bytes();
    let run = |from: usize| b[from.min(b.len())..].iter().take_while(|c| c.is_ascii_digit()).count();
    let mut head = run(0);
    if head == 0 {
        return None;
    }
    if b.get(head) == Some(&b'.') && run(head + 1) > 0 {
        head += 1 + run(head + 1);
    }
    let pref = eng.mixed_pref(word);
    if pref == Some(false) || !is_bopomofo_keys(&word[head..]) {
        return None;
    }
    for at in [head, head - 1] {
        if at < head {
            // The last digit may be the first key of the syllable (5 + 1o = 5杯).
            let last = b[at] as char;
            if at == 0 || !b[at - 1].is_ascii_digit() || is_terminator(last) || last == '7' {
                break;
            }
        }
        if end == ' ' && word.len() - at < 2 {
            continue; // a unit: 5g, 4k
        }
        let keys = format!("{}{end}", &word[at..]);
        if real_syllable(eng, &keys) && (pref == Some(true) || eng.starts_measure_word(item_syllable(&keys))) {
            return Some(at);
        }
    }
    None
}

/// B1 missed-tone Chinese recovery: when a tone key or Space terminates an active `Item::Eng`
/// run that is not a known English word and does not split after a strong English prefix, check
/// whether the whole key sequence (plus `terminator`) spells a high-probability Chinese word/phrase
/// with omitted tone(s) (e.g. `sucl3` -> 你好, `rupwu0 ` -> 今天, `5kek7` -> 這個).
fn rescue_missed_tone(eng: &Engine, word: &str, terminator: char, on_tone_key: bool) -> Option<Vec<String>> {
    if word.len() < 3
        || is_number_word(word)
        || word.chars().any(|c| c.is_ascii_uppercase())
        || !is_bopomofo_keys(word)
        || word.bytes().all(|b| b == word.as_bytes()[0])
    {
        return None;
    }
    if eng.is_known_english(word) || eng.is_english_plus_digits(word) {
        return None;
    }
    let user_prefers_zh = eng.mixed_pref(word) == Some(false);
    let has_non_alpha = word.bytes().any(|b| !b.is_ascii_alphabetic());
    // On Space, an unknown pure-alpha word may be an OOV English word (e.g. starlink, coolify):
    // gate with the A3 character trigram LM so English-like OOV words stay English.
    if !on_tone_key && !user_prefers_zh && !has_non_alpha && crate::english::looks_like_english_oov(word) {
        return None;
    }
    let whole = format!("{word}{terminator}");
    let syls = parse_stream(&keys_to_bopomofo(&whole), 0);
    if syls.len() < 2 || syls.len() > 6 || !syls.iter().all(|&s| eng.is_valid_syllable(s)) {
        return None;
    }
    let parts = split_syllable_keys(&whole);
    if parts.len() != syls.len() || !parts.last().is_some_and(|last| real_syllable(eng, last)) {
        return None;
    }
    let cand = eng.convert(&syls, 1).into_iter().next()?;
    if cand.segments.is_empty() || cand.segments.iter().any(|s| s.unk) {
        return None;
    }
    let single_multi_word = cand.segments.len() == 1 && cand.segments[0].end == syls.len();
    // A common English word of two letters, unless the keys make one Chinese word (ai所以, but 模式).
    if !user_prefers_zh && !single_multi_word && parts[0].len() == 2 && eng.is_common_english(&parts[0], 6) {
        return None;
    }
    let avg_score = cand.score / syls.len() as f64;
    let accept = user_prefers_zh
        || (single_multi_word && avg_score > -12.5)
        || (has_non_alpha && avg_score > -10.5)
        || (on_tone_key
            && !has_non_alpha
            && crate::english::char_lm_score(word) < -3.5
            && avg_score > -10.5);
    accept.then_some(parts)
}

/// Keys that type a punctuation mark outside Chinese mode but are Bopomofo on the Dachen layout.
fn is_punct_key(c: char) -> bool {
    matches!(c, ',' | '.' | '/' | ';' | '-')
}

/// Pending keys that are only such punctuation and digits, with at least one punctuation mark: typed
/// without a tone they mean themselves (`.` + Enter is a full stop, not ㄡ = 歐).
fn is_literal_punct(keys: &str) -> bool {
    keys.chars().any(is_punct_key) && keys.chars().all(|c| is_punct_key(c) || c.is_ascii_digit())
}

/// Where the keys after the last symbol of a number or code start (`100+su` -> 4). The symbol ends
/// it, so these keys may be Bopomofo. Marks that are Bopomofo keys (`2025/12-3`) do not count.
fn after_number_symbol(word: &str) -> Option<usize> {
    if !word.starts_with(|c: char| c.is_ascii_digit()) && code_head(word) == 0 {
        return None;
    }
    word.rfind(|c: char| c.is_ascii_punctuation() && dachen_key(c).is_none()).map(|i| i + 1)
}

/// `word` ends with `-` and digits after a number or English (0912-3, gpt-): `-` is a hyphen, so a
/// tone key is the next digit, not 耳 二 而.
fn hyphen_number(word: &str) -> bool {
    word.rfind('-').is_some_and(|p| p > 0 && word[p + 1..].chars().all(|c| c.is_ascii_digit()))
}

/// The keys of two syllables spell a word with these tones (`-4` + `gi3` = 二手).
fn is_two_syllable_word(eng: &Engine, a: &str, b: &str) -> bool {
    let syl = parse_stream(&keys_to_bopomofo(&format!("{a}{b}")), 0);
    let [x, y] = syl.as_slice() else { return false };
    eng.lex.lookup(&[x.toneless().raw(), y.toneless().raw()]).iter().any(|&id| {
        let e = eng.lex.entry(id);
        !e.is_alias() && e.reading.iter().map(|r| r.tone()).eq([x.tone(), y.tone()])
    })
}

/// `front` is a number that is no syllable, a code or an English word: what follows can be a mark.
fn number_or_english(eng: &Engine, front: &str) -> bool {
    if is_number_word(front) {
        return is_non_syllable_number(eng, front);
    }
    hyphen_number(front)
        || code_head(front) == front.len() && !front.is_empty()
        || front.len() >= 3 && (eng.is_known_english(front) || eng.is_english_plus_digits(front))
}

/// A mark that is also a Bopomofo key between a number, code or English word and a whole syllable:
/// 100-你, 100/我, hello-你, gpt-4你. After a number, digits stay a date (2025/5/4); one key is a
/// unit or a model (100/m3, sony-a7). After English, `-3` `-4` begin a word when there is one
/// (iphone耳機), but gpt-4是 is far more likely than 二是; `-6` before Chinese is 而 (app而這).
fn chinese_after_mark(eng: &Engine, word: &str, end: char) -> Option<(usize, Vec<String>)> {
    word.match_indices(is_punct_key).find_map(|(p, mark)| {
        let (front, after) = (&word[..p], &word[p + 1..]);
        if after.contains(|c: char| c.is_ascii_uppercase()) {
            return None;
        }
        let number = is_number_word(front) || hyphen_number(front);
        if mark == "-" && !number && after.starts_with(['3', '4', '6']) && after.len() >= 2 && !is_digits(after) {
            let (two, next) = (&word[p..p + 2], format!("{}{end}", &after[1..]));
            if two.to_owned() + &next != "-4g4" && real_syllable(eng, &next) && (two == "-6" || is_two_syllable_word(eng, two, &next)) {
                return Some((p, vec![two.to_string(), next]));
            }
        }
        // Digits that do not begin the syllable belong to the number: gpt-4你, 0912-345-678你.
        let digits = after.bytes().take_while(u8::is_ascii_digit).count();
        let whole = !after.starts_with(|c| is_terminator(c) || c == '7') && real_syllable(eng, &format!("{after}{end}"));
        let skip = if whole { 0 } else { digits };
        let rest = &after[skip..];
        let one_key = skip > 0 && end != ' ' && matches!(rest, "g" | "u"); // gpt-4是, 也
        let keys = format!("{rest}{end}");
        ((number_or_english(eng, front) || skip > 0 && mark == "-" && p > 0)
            && (rest.len() >= 2 || one_key)
            && !is_digits(rest)
            && (!number || rest.contains(|c: char| c.is_ascii_lowercase()))
            && !(end == ' ' && eng.is_known_english(rest))
            && real_syllable(eng, &keys))
        .then(|| (p + 1 + skip, vec![keys]))
    })
}

/// Chinese typed after `100+`: `rest` and the tone key (or Space) `end`. None when it is no Chinese.
fn chinese_after_symbol(eng: &Engine, word: &str, at: usize, end: char) -> Option<(usize, Vec<String>)> {
    let keys = format!("{}{end}", &word[at..]);
    if real_syllable(eng, &keys) && !keys.contains(|c: char| c.is_ascii_uppercase()) {
        return Some((at, vec![keys]));
    }
    // 100+200你, 100+10個: another number first.
    let digits = word[at..].bytes().take_while(u8::is_ascii_digit).count();
    let keys = format!("{}{end}", &word[at + digits..]);
    if digits > 0 && real_syllable(eng, &keys) && !keys.contains(|c: char| c.is_ascii_uppercase()) {
        return Some((at + digits, vec![keys]));
    }
    chinese_after_code(eng, word, at, end)
}

/// Length of the code at the start of `word`: letters and at least three digits (a student number
/// b12345678, room204, 41047a001), or a number with at least three digits. 0 when there is none.
/// Its characters are never read as Bopomofo.
fn code_head(word: &str) -> usize {
    let b = word.as_bytes();
    let run = |from: usize, f: fn(&u8) -> bool| b[from.min(b.len())..].iter().take_while(|c| f(c)).count();
    let letters = run(0, u8::is_ascii_alphabetic);
    let mut end = letters + run(letters, u8::is_ascii_digit);
    let mut digits = end - letters;
    if letters == 0 {
        // 1,000 / 3.14
        while digits > 0 && matches!(b.get(end), Some(b'.' | b',')) && run(end + 1, u8::is_ascii_digit) > 0 {
            let n = run(end + 1, u8::is_ascii_digit);
            end += 1 + n;
            digits += n;
        }
    }
    if digits < 2 {
        return 0;
    }
    // one more group: 41047a001, b11ee001
    let l2 = run(end, u8::is_ascii_alphabetic);
    let d2 = run(end + l2, u8::is_ascii_digit);
    if (1..=2).contains(&l2) && d2 >= 3 {
        return end + l2 + d2;
    }
    if digits >= 3 { end } else { 0 }
}

/// How much likelier (natural log) the reading that takes the last digit of a code or number must be.
const DIGIT_STEAL_MARGIN: f64 = 2.0;

/// `word[at..]` + `end` is a Chinese syllable after a digit. When that digit is itself a Bopomofo key
/// that makes a much likelier syllable with it (md + 2;3 = md檔, not md2 + ;3), start there instead.
fn digit_boundary(eng: &Engine, word: &str, at: usize, end: char) -> usize {
    let b = word.as_bytes();
    if at < 2 || !b[at - 1].is_ascii_digit() || is_terminator(b[at - 1] as char) || b[at - 1] == b'7' {
        return at;
    }
    let long = format!("{}{end}", &word[at - 1..]);
    if !real_syllable(eng, &long) {
        return at;
    }
    let short = format!("{}{end}", &word[at..]);
    if !real_syllable(eng, &short) {
        return at - 1;
    }
    let score = |k: &str| eng.convert(&[item_syllable(k)], 1).first().map_or(f64::NEG_INFINITY, |c| c.score);
    let margin = if b[at - 2].is_ascii_digit() { DIGIT_STEAL_MARGIN } else { 0.0 };
    if score(&long) > score(&short) + margin { at - 1 } else { at }
}

/// Keys typed after a code or number (see [`code_head`]) and ended by a tone key or Space: where the
/// Chinese starts and its syllables.
fn chinese_after_code(eng: &Engine, word: &str, head: usize, end: char) -> Option<(usize, Vec<String>)> {
    let rest = &word[head..];
    if rest.is_empty() || !is_bopomofo_keys(rest) || rest.chars().any(|c| c.is_ascii_uppercase()) {
        return None;
    }
    let space = end == ' ';
    if space && rest.len() < 2 {
        return None; // a unit: 722k, 100g
    }
    for at in [head, head - 1] {
        let b = word.as_bytes()[at];
        if at < head && (!b.is_ascii_digit() || is_terminator(b as char) || b == b'7') {
            break;
        }
        let keys = format!("{}{end}", &word[at..]);
        if real_syllable(eng, &keys) {
            let at = if at == head { digit_boundary(eng, word, at, end) } else { at };
            let last = format!("{}{end}", &word[at..]);
            // An English word and digits that are one syllable with its tone: Chinese after all
            // (app + 283 + 1j4 = app打不), unlike the digits of a code.
            let letters = word.bytes().take_while(u8::is_ascii_alphabetic).count();
            let digits = &word[letters..at];
            let syllable = digits.len() == 3 && !is_terminator(digits.as_bytes()[0] as char) && digits.ends_with(is_terminator);
            if letters >= 3 && syllable && eng.is_known_english(&word[..letters]) && real_syllable(eng, digits) {
                return Some((letters, vec![digits.to_string(), last]));
            }
            return Some((at, vec![last]));
        }
    }
    if let Some(keys) = (!space).then(|| reordered_syllable_keys(rest)).flatten().map(|k| format!("{k}{end}")) {
        if real_syllable(eng, &keys) {
            return Some((head, vec![keys]));
        }
    }
    rescue_missed_tone(eng, rest, end, !space).map(|parts| (head, parts))
}

/// The end of an English word as a first-tone Chinese syllable: where the best run of at least
/// `min_keys` lowercase Bopomofo keys (not the whole word) that spells a real first-tone syllable
/// starts. When `auto` is true (splitting automatically on Space), known English words and
/// `<word><digits>` tokens are preserved whole; 2-key splits require a known English prefix, and
/// splits that leave a known English prefix win over longer splits that chop a letter off the word.
fn first_tone_split(eng: &Engine, word: &str, min_keys: usize, auto: bool) -> Option<usize> {
    let word = word.trim_end();
    if auto && (eng.is_known_english(word) || eng.is_english_plus_digits(word)) {
        return None;
    }
    let mut best: Option<(bool, usize, usize)> = None; // (known_prefix, suffix_len, split_at)
    for (i, _) in word.char_indices().rev() {
        if i == 0 {
            break;
        }
        let suffix = &word[i..];
        if !suffix
            .chars()
            .all(|c| !c.is_ascii_uppercase() && dachen_key(c).is_some() && !is_terminator(c) && c != '7')
        {
            break;
        }
        if suffix.len() < min_keys {
            continue;
        }
        let prefix = &word[..i];
        // Never split digits / decimal point / comma off an active number (e.g. 3.3, 1,300, 10204).
        if is_number_word(word) && suffix.chars().all(|c| c.is_ascii_digit() || c == '.' || c == ',') {
            continue;
        }
        let known_prefix = prefix.len() >= 2
            && (eng.is_common_english(prefix, 4) || eng.is_english_plus_digits(prefix));
        if auto {
            if is_digits(suffix) {
                continue; // win10, a18, s20: trailing digits after English stay alphanumeric
            }
            if suffix.len() == 2 && !known_prefix {
                continue;
            }
            if suffix.len() >= 3
                && word.chars().all(|c| c.is_ascii_alphabetic())
                && ["ful", "aul"].contains(&suffix)
            {
                continue; // fallback guard for OOV -ful / -aul English words (e.g. bucketful)
            }
        }
        if real_syllable(eng, &format!("{suffix} ")) {
            let cand = (known_prefix, suffix.len(), i);
            if best.is_none_or(|b| (cand.0, cand.1) > (b.0, b.1)) {
                best = Some(cand);
            }
        }
    }
    best.map(|(_, _, i)| if auto { digit_boundary(eng, word, i, ' ') } else { i })
}

/// A tone key typed at the end of an English word: if the keys just before it spell one Chinese
/// syllable with that tone (release + 2jo4 = release對, hello + g4 = hello是), return where those
/// keys start. Known English words stay intact (`pixel4`, `link4`, `gpt4`). Single-letter suffixes
/// (`g4` = 是, `u6` = 一) split only after a known English prefix of length >= 3; single non-letter
/// keys (`iPhone-4` = iPhone二) always split. Splits preserving a known English prefix beat longer
/// splits that steal a trailing letter from the English word (`docker` + `u3` over `docke` + `ru3`).
fn trailing_syllable_start(eng: &Engine, word: &str, tone: char) -> Option<usize> {
    if eng.is_known_english(word) {
        return None;
    }
    let mut best: Option<(bool, usize, usize)> = None; // (known_prefix, suffix_len, split_at)
    for (i, _) in word.char_indices().rev() {
        if i == 0 {
            break; // the whole word would be Chinese: keep it as typed
        }
        let suffix = &word[i..];
        if !suffix
            .chars()
            .all(|c| !c.is_ascii_uppercase() && dachen_key(c).is_some() && !is_terminator(c) && c != '7')
        {
            break;
        }
        let prefix = &word[..i];
        // Never split digits / decimal point / comma off an active number (e.g. 3.3, 1,300, 10204).
        if is_number_word(word) && suffix.chars().all(|c| c.is_ascii_digit() || c == '.' || c == ',') {
            continue;
        }
        let known_prefix = prefix.len() >= 2
            && (eng.is_common_english(prefix, 4) || eng.is_english_plus_digits(prefix));
        // One key is not enough when it is a digit (1994, 2004), or a letter without a known
        // English prefix of length >= 3 (mp3, tab4 stay English; hello + g4 -> hello是).
        let single_alnum = suffix.len() == 1 && suffix.chars().all(|c| c.is_ascii_alphanumeric());
        if single_alnum {
            let allow_single_letter = suffix.chars().all(|c| c.is_ascii_alphabetic())
                && (is_number_word(prefix) || (prefix.len() >= 3 && known_prefix));
            if !allow_single_letter {
                continue;
            }
        }
        if real_syllable(eng, &format!("{suffix}{tone}")) {
            let cand = (known_prefix, suffix.len(), i);
            if best.is_none_or(|b| (cand.0, cand.1) > (b.0, b.1)) {
                best = Some(cand);
            }
        }
    }
    best.map(|(known, _, i)| if known { digit_boundary(eng, word, i, tone) } else { i })
}

/// A key that ends a syllable: a tone key or Space.
fn is_tone_key(c: char) -> bool {
    is_terminator(c) || c == '7'
}

/// How many syllables typed right after an English run may still move where the English ends.
const TAIL_SYLLABLES: usize = 4;

/// Words usually followed by a number with three digits (room204), which is then not a syllable.
const CODE_WORDS: &[&str] = &["room", "rm", "no", "class", "gate", "unit", "bus", "route", "floor", "lab", "page", "vol", "ep", "ch"];

// Weights of `english_head_score` (natural log), tuned with `eval-mixed --after-english` on the PTT
// clauses and checked on the other two sets.
const SPELLING_WEIGHT: f64 = 1.3;
/// A known word scores its frequency tier (1-9) minus this, whatever its spelling.
const KNOWN_WORD_COST: f64 = 10.0;
/// A number after a word, and each of its digits (ln 10).
const NUMBER_COST: f64 = 8.0;
const DIGIT_COST: f64 = 2.3;
/// Three digits or more after one of `CODE_WORDS`, or after one or two letters (b103).
const CODE_WORD_BONUS: f64 = 26.0;
const SHORT_CODE_BONUS: f64 = 12.0;
const SPACE_COST: f64 = 2.0;
const SYMBOL_COST: f64 = 6.0;

/// Natural-log likelihood of typing `head` as English, a version or a code, on the scale of the
/// language model's scores, so that every way to cut the same keys can be compared.
fn english_head_score(eng: &Engine, head: &str) -> f64 {
    let mut score = 0.0;
    let mut rest = head;
    let mut last_word = "";
    while let Some(c) = rest.chars().next() {
        let kind = |c: char| (c.is_ascii_alphabetic(), c.is_ascii_digit());
        let len = rest.find(|x| kind(x) != kind(c)).unwrap_or(rest.len());
        let (run, tail) = rest.split_at(len);
        if c.is_ascii_alphabetic() {
            let spelled = SPELLING_WEIGHT * f64::from(crate::english::char_lm_score(run)) * (len + 1) as f64;
            let known = match eng.mixed_pref(&run.to_ascii_lowercase()) {
                Some(true) => 9,
                _ => crate::english::tier(run).unwrap_or(0),
            };
            score += if known > 0 && len >= 2 { spelled.max(f64::from(known) - KNOWN_WORD_COST) } else { spelled };
            last_word = run;
        } else if c.is_ascii_digit() {
            score -= NUMBER_COST + DIGIT_COST * len as f64;
            if len >= 3 {
                if CODE_WORDS.contains(&last_word.to_ascii_lowercase().as_str()) {
                    score += CODE_WORD_BONUS;
                } else if last_word.len() <= 2 {
                    score += SHORT_CODE_BONUS;
                }
            }
        } else {
            score -= run.chars().map(|c| if c == ' ' { SPACE_COST } else { SYMBOL_COST }).sum::<f64>();
        }
        rest = tail;
    }
    score
}

/// `keys` start with English and end with a finished syllable: the likeliest byte position where the
/// Chinese starts. Every syllable ends with a tone key or Space, so only the first one is in doubt;
/// those from `typed` on are syllables already.
fn english_tail_cut(eng: &Engine, keys: &str, typed: usize) -> Option<usize> {
    let mut cuts: Vec<(f64, usize, Vec<Syllable>)> = Vec::new(); // score of the English, start, syllables
    let mut syls: Vec<Syllable> = Vec::new(); // of `keys[end..]`
    let mut end = keys.len();
    while end > 0 {
        let start = keys[..end - 1].rfind(is_tone_key).map_or(0, |i| i + 1);
        let mut whole = false;
        for at in (start.max(1)..end - 1).rev() {
            let k = &keys[at..end];
            if !k.chars().all(|c| !c.is_ascii_uppercase() && dachen_key(c).is_some()) {
                break;
            }
            // Keys out of order (p53 for 5p3) are a syllable too, but not one to take from a word.
            let slots: Vec<_> = k.chars().filter_map(key_slot).collect();
            let good = (at >= typed && at == start) || (slots.is_sorted_by(|a, b| a < b) && real_syllable(eng, k));
            if good {
                cuts.push((english_head_score(eng, &keys[..at]), at, std::iter::once(item_syllable(k)).chain(syls.iter().copied()).collect()));
            }
            whole = good && at == start;
        }
        if !whole {
            break;
        }
        syls.insert(0, item_syllable(&keys[start..end]));
        end = start;
    }
    // Decoding is the slow part, and it only lowers a score: stop when the English alone is worse.
    cuts.sort_by(|a, b| b.0.total_cmp(&a.0));
    let mut best: Option<(f64, usize)> = None;
    for (head, at, syls) in cuts {
        if best.is_some_and(|b| head <= b.0) {
            break;
        }
        let Some(zh) = eng.convert(&syls, 1).into_iter().next() else { continue };
        if best.is_none_or(|b| head + zh.score > b.0) {
            best = Some((head + zh.score, at));
        }
    }
    best.map(|b| b.1)
}

/// The character a US-layout key produces with Shift.
fn shifted(c: char) -> char {
    match c {
        '1' => '!', '2' => '@', '3' => '#', '4' => '$', '5' => '%', '6' => '^', '7' => '&', '8' => '*',
        '9' => '(', '0' => ')', '-' => '_', '=' => '+', '[' => '{', ']' => '}', '\\' => '|', ';' => ':',
        '\'' => '"', ',' => '<', '.' => '>', '/' => '?', '`' => '~',
        c => c.to_ascii_uppercase(),
    }
}

/// The symbol a key types in Chinese mode when it is not a Bopomofo key (`None` for letters,
/// space and the `` ` `` menu key). In full-width mode these are typed as full-width symbols.
fn symbol_key(c: char, shift: bool) -> Option<char> {
    let ch = if shift { shifted(c) } else { c };
    if ch.is_ascii_punctuation() && !(ch == '`' && !shift) {
        Some(ch)
    } else {
        None
    }
}

/// Choices offered after Ctrl+[ (opening brackets) and Ctrl+] (closing brackets); the rest of the
/// Chinese punctuation follows the brackets in both lists.
const OPEN_BRACKETS: &[&str] = &["「", "『", "《", "〈", "（", "【", "〔", "〖", "｛", "［", "“", "‘", "﹁", "﹃"];
const CLOSE_BRACKETS: &[&str] = &["」", "』", "》", "〉", "）", "】", "〕", "〗", "｝", "］", "”", "’", "﹂", "﹄"];
const OTHER_PUNCT: &[&str] = &["，", "。", "、", "；", "：", "？", "！", "…", "—", "～", "·", "‧", "﹏"];

/// Brackets that are closed automatically (when auto-pairing is on): (opening, closing).
/// The longest selection Enter adds as a user word.
pub const MAX_SELECTION_WORD: usize = 12;

const PAIRS: &[(&str, &str)] = &[
    ("「", "」"), ("『", "』"), ("（", "）"), ("《", "》"), ("〈", "〉"), ("【", "】"), ("〔", "〕"), ("〖", "〗"),
    ("｛", "｝"), ("［", "］"), ("“", "”"), ("‘", "’"), ("﹁", "﹂"), ("﹃", "﹄"), ("(", ")"), ("[", "]"), ("{", "}"),
    ("＂", "＂"), ("＇", "＇"), ("\"", "\""), ("'", "'"),
];

/// Half-width symbol keys typed by the IME itself when auto-pairing is on (the other half-width
/// symbols are left to the application): opening brackets and quotes, which get their closing
/// partner, and the closing ones, which step over a partner added automatically.
fn half_pair_key(ch: char) -> bool {
    matches!(ch, '(' | '[' | '{' | '"' | '\'' | ')' | ']' | '}')
}

fn closer_for(open: &str) -> Option<&'static str> {
    PAIRS.iter().find(|(o, _)| *o == open).map(|(_, c)| *c)
}

/// Symbol categories of the `` ` `` menu: (title, symbols).
const SYMBOL_CATEGORIES: &[(&str, &[&str])] = &[
    ("常用標點", &["，", "。", "、", "；", "：", "？", "！", "…", "—", "～", "·", "‧", "﹏", "＿", "／", "＼", "｜", "＆", "＠", "＃", "＊"]),
    ("括號", &["「", "」", "『", "』", "（", "）", "【", "】", "〔", "〕", "《", "》", "〈", "〉", "｛", "｝", "［", "］", "〖", "〗", "﹁", "﹂", "“", "”", "‘", "’"]),
    ("數學", &["＋", "－", "×", "÷", "＝", "≠", "≒", "≈", "＜", "＞", "≦", "≧", "±", "∞", "√", "∑", "∏", "∫", "∠", "⊥", "∥", "∽", "≡", "∴", "∵", "％", "‰", "°", "′", "″"]),
    ("工程符號", &[
        "Ω", "℧", "µ", "°", "′", "″", "‰", "‱", "∠", "∡", "⊥", "∥", "∆", "∇", "∂", "∫", "∬", "∮", "∑", "∏", "√", "∛", "∜", "∞",
        "∝", "≈", "≅", "≡", "≠", "≤", "≥", "≪", "≫", "±", "∓", "×", "÷", "⋅", "∘", "⊕", "⊗", "∈", "∉", "⊂", "⊃", "⊆", "⊇", "∪",
        "∩", "∀", "∃", "¬", "∧", "∨", "∅", "ℏ", "ℓ", "Å", "ℝ", "ℕ", "ℤ", "ℚ", "ℂ", "⌀", "⏚", "∿",
    ]),
    ("希臘字母", &[
        "α", "β", "γ", "δ", "ε", "ζ", "η", "θ", "ι", "κ", "λ", "μ", "ν", "ξ", "ο", "π", "ρ", "σ", "τ", "υ", "φ", "χ", "ψ", "ω",
        "Α", "Β", "Γ", "Δ", "Ε", "Ζ", "Η", "Θ", "Ι", "Κ", "Λ", "Μ", "Ν", "Ξ", "Ο", "Π", "Ρ", "Σ", "Τ", "Υ", "Φ", "Χ", "Ψ", "Ω",
    ]),
    ("上下標與分數", &[
        "⁰", "¹", "²", "³", "⁴", "⁵", "⁶", "⁷", "⁸", "⁹", "⁺", "⁻", "⁼", "⁽", "⁾", "ⁿ", "ⁱ", "₀", "₁", "₂", "₃", "₄", "₅", "₆",
        "₇", "₈", "₉", "₊", "₋", "₌", "₍", "₎", "ₓ", "½", "⅓", "⅔", "¼", "¾", "⅕", "⅛", "⅜", "⅝", "⅞",
    ]),
    ("單位貨幣", &["℃", "℉", "㎝", "㎜", "㎞", "㎡", "㎏", "㎎", "㏄", "㎖", "㎳", "Ω", "μ", "NT$", "$", "¥", "€", "£", "¢", "㏕"]),
    ("箭頭", &["←", "↑", "→", "↓", "↖", "↗", "↘", "↙", "↔", "↕", "⇐", "⇒", "⇔", "⇧", "⇩", "▲", "▼", "◀", "▶"]),
    ("圖形", &["○", "●", "◎", "□", "■", "△", "▲", "▽", "▼", "◇", "◆", "☆", "★", "♀", "♂", "♠", "♣", "♥", "♦", "♪", "♫", "☎", "☏", "☺", "☻", "☼", "✓", "✗"]),
    ("序號", &["①", "②", "③", "④", "⑤", "⑥", "⑦", "⑧", "⑨", "⑩", "⑴", "⑵", "⑶", "⑷", "⑸", "Ⅰ", "Ⅱ", "Ⅲ", "Ⅳ", "Ⅴ", "Ⅵ", "Ⅶ", "Ⅷ", "Ⅸ", "Ⅹ", "㈠", "㈡", "㈢", "㈣", "㈤"]),
    ("注音符號", &[
        "ㄅ", "ㄆ", "ㄇ", "ㄈ", "ㄉ", "ㄊ", "ㄋ", "ㄌ", "ㄍ", "ㄎ", "ㄏ", "ㄐ", "ㄑ", "ㄒ", "ㄓ", "ㄔ", "ㄕ", "ㄖ", "ㄗ", "ㄘ", "ㄙ",
        "ㄧ", "ㄨ", "ㄩ", "ㄚ", "ㄛ", "ㄜ", "ㄝ", "ㄞ", "ㄟ", "ㄠ", "ㄡ", "ㄢ", "ㄣ", "ㄤ", "ㄥ", "ㄦ", "ˉ", "ˊ", "ˇ", "ˋ", "˙",
    ]),
];

/// The symbols of a category are shown in a grid of this size.
const SYM_COLS: usize = 6;
const SYM_ROWS: usize = 6;

fn is_terminator(c: char) -> bool {
    matches!(c, ' ' | '3' | '4' | '6')
}

/// What [`Reread`] remembers a choice under: digits and the syllable after them, without its tone.
fn reread_pref_key(digits: &str, syllable: &str) -> String {
    format!("{digits}{}", syllable.trim_end_matches(|c| is_terminator(c) || c == '7'))
}

fn item_syllable(keys: &str) -> Syllable {
    parse_stream(&keys_to_bopomofo(keys), 0).first().copied().unwrap_or_default()
}

fn sym_has_suffix_tone(keys: &str) -> bool {
    keys.ends_with([' ', '3', '4', '6', '7'])
}

fn sym_to_token(keys: &str) -> Option<StreamToken> {
    bopomofo_to_stream_tokens(&keys_to_bopomofo(keys)).into_iter().next()
}

fn sym_body_char(keys: &str) -> Option<char> {
    keys.chars().find(|&c| !matches!(c, ' ' | '3' | '4' | '6' | '7'))
}

fn sym_is_digit_untoned(keys: &str) -> bool {
    if keys.starts_with('7') {
        keys.len() >= 2 && keys.chars().all(|c| c.is_ascii_digit())
    } else {
        !sym_has_suffix_tone(keys) && sym_body_char(keys).is_some_and(|c| c.is_ascii_digit())
    }
}

fn sym_digit_str(keys: &str) -> Option<&str> {
    if sym_is_digit_untoned(keys) && keys.chars().all(|c| c.is_ascii_digit()) {
        Some(keys)
    } else {
        None
    }
}

fn static_symbol_categories(full_width: bool) -> &'static [(&'static str, Vec<String>)] {
    static FULL: std::sync::OnceLock<Vec<(&'static str, Vec<String>)>> = std::sync::OnceLock::new();
    static HALF: std::sync::OnceLock<Vec<(&'static str, Vec<String>)>> = std::sync::OnceLock::new();
    if full_width {
        FULL.get_or_init(|| {
            SYMBOL_CATEGORIES
                .iter()
                .map(|(t, syms)| (*t, syms.iter().map(|s| (*s).to_string()).collect()))
                .collect()
        })
    } else {
        HALF.get_or_init(|| {
            SYMBOL_CATEGORIES
                .iter()
                .map(|(t, syms)| (*t, syms.iter().map(|s| to_half(s)).collect()))
                .collect()
        })
    }
}

impl Session {
    pub fn new() -> Self {
        Session { opts: Options::default(), ..Default::default() }
    }

    /// Reconversion: put committed `text` (selected in the document) back into the composition,
    /// so its words can be chosen again.
    ///
    /// * When `text` contains Chinese characters (up to 40 chars): each word is pinned to how it
    ///   was written so the user can step through and replace any wrong word.
    /// * When `text` contains no Chinese characters (up to 120 chars of Dachen ASCII keys, e.g.
    ///   `"rup wu0 wu0 fu4cp3cl3"` or toneless `"rupwu0wu0fucpcl"` typed while forgetting to
    ///   switch from English to Chinese): decodes the key sequence directly into Chinese.
    ///
    /// Returns false (and changes nothing) if `text` cannot be reconverted or already composing.
    pub fn reconvert(&mut self, eng: &mut Engine, text: &str) -> bool {
        let chars: Vec<char> = text.chars().collect();
        if self.is_composing() || chars.is_empty() {
            return false;
        }
        if !chars.iter().any(|&c| is_han(c)) {
            return self.reconvert_ascii_keys(eng, text);
        }
        if chars.len() > 40 {
            return false;
        }
        self.reset();
        let mut i = 0;
        while i < chars.len() {
            let c = chars[i];
            if is_han(c) {
                let mut j = i;
                while j < chars.len() && is_han(chars[j]) {
                    j += 1;
                }
                let run: String = chars[i..j].iter().collect();
                let mut at = 0; // characters of the run done
                let run_chars: Vec<char> = run.chars().collect();
                for id in eng.lex.segment(&run) {
                    let len = if id == UNK { 1 } else { eng.lex.word_str(id).chars().count() };
                    let word: String = run_chars[at..at + len].iter().collect();
                    at += len;
                    match eng.lex.auto_reading(&word) {
                        Some(reading) if reading.len() == len => {
                            let start = self.items.len();
                            for syl in reading {
                                self.items.push(Item::Syl(crate::keyboard::syllable_keys(syl)));
                            }
                            self.pins.push(Pin { start, end: self.items.len(), text: word, from_reconvert: true });
                        }
                        _ => self.items.push(Item::Punct(word)), // no reading: kept as it is
                    }
                }
                i = j;
            } else if c.is_ascii_alphanumeric() {
                let mut j = i;
                while j < chars.len() && chars[j].is_ascii_alphanumeric() {
                    j += 1;
                }
                let text: String = chars[i..j].iter().collect();
                if self.opts.full_width {
                    self.items.push(Item::Punct(text));
                } else {
                    self.items.push(Item::Eng(text));
                }
                i = j;
            } else {
                self.items.push(Item::Punct(c.to_string()));
                i += 1;
            }
        }
        self.cursor = 0;
        self.reconverted = Some(text.to_string());
        self.refresh(eng);
        true
    }

    /// Rescue a forgotten-to-switch-IME ASCII key sequence directly into a Chinese (or mixed
    /// Chinese-English) composition.
    ///
    /// Two-stage strategy:
    /// 1. **Key-replay stage** (when not in toneless mode): replays the ASCII characters through
    ///    `Session::handle_key` with mixed-English, number, typo-tolerance, and missed-tone rescue
    ///    intact. Mixed-case letters (e.g. `iPhone`, `MacBook`) preserve `Shift` so English words
    ///    stay untouched while surrounding Zhuyin decodes normally (`ji3vu;3ul4a93u w96iPhoneyji4jo6g/ b4xu3j4`
    ///    -> `我想要買一台iPhone作為生日禮物`). Pure ALL-CAPS strings with tone keys (accidental
    ///    Caps Lock like `SU3CL3`) are normalized to lowercase before replay.
    /// 2. **Toneless lattice fallback**: if `opts.toneless` is enabled, or if Stage 1 produced no
    ///    Chinese characters (e.g. toneless `sucl` / `rupwu0wu0fucpcl`) and all characters are
    ///    valid Dachen keys (not a plain known English word), decodes via the symbol-level lattice.
    fn reconvert_ascii_keys(&mut self, eng: &mut Engine, text: &str) -> bool {
        // Keys typed in full-width English mode (`ｓｕ３ｃｌ３`, ideographic space) are the same keys.
        let normalized: String = text
            .chars()
            .map(|c| match c as u32 {
                0xFF01..=0xFF5E => char::from_u32(c as u32 - 0xFEE0).unwrap_or(c),
                0x3000 => ' ',
                _ => c,
            })
            .collect();
        let normalized = undo_auto_capitalization(eng, &normalized);
        let trimmed = normalized.trim_start_matches(' ');
        let chars: Vec<char> = trimmed.chars().collect();
        if chars.is_empty() || chars.len() > 120 {
            return false;
        }
        // Only single-line printable ASCII can be rescued as keyboard input.
        if !chars.iter().all(|&c| c.is_ascii() && !c.is_ascii_control()) {
            return false;
        }
        let is_tone_key = |c: char| matches!(c, '3' | '4' | '6' | '7' | ' ');
        let has_body = chars.iter().any(|&c| dachen_key(c).is_some() && !is_tone_key(c));
        if !has_body {
            return false;
        }
        // Do not hijack a plain known English word (e.g. "hello") that has no marked tone keys.
        let has_marked_tone = chars.iter().any(|&c| matches!(c, '3' | '4' | '6' | '7'));
        if !has_marked_tone {
            let trimmed_word = trimmed.trim_end_matches(' ');
            if trimmed_word.chars().all(|c| c.is_ascii_alphabetic())
                && eng.is_known_english(&trimmed_word.to_ascii_lowercase())
            {
                return false;
            }
        }


        // Detect accidental Caps Lock (e.g. "SU3CL3", "RUP WU0 WU0 FU4CP3CL3"):
        // uppercase letters present, zero lowercase letters -> normalize to lowercase.
        let has_upper = chars.iter().any(|c| c.is_ascii_uppercase());
        let has_lower = chars.iter().any(|c| c.is_ascii_lowercase());
        let is_caps_lock = has_upper && !has_lower;

        // Stage 1: full `Session::handle_key` replay (preserves mixed English like iPhone/iphone,
        // numbers like 16/2025, punctuation, duplicate-key collapse, and missed-tone rescue).
        if !self.opts.toneless {
            let saved_opts = self.opts.clone();
            let saved_learning = eng.learning();
            self.reset();
            self.opts.mixed_english = true;
            self.opts.numbers = true;
            self.opts.commit_on_punct = false;
            self.opts.auto_pair = false;
            self.opts.assoc = false;
            self.opts.max_items = 120;
            eng.set_learning(false);

            for &raw_c in &chars {
                let c = if is_caps_lock { raw_c.to_ascii_lowercase() } else { raw_c };
                if c.is_ascii_uppercase() {
                    if !self.is_composing() {
                        // Capitalized English word at the very start of the rescued text (e.g. "MacBook ...").
                        self.to_english(c.to_string());
                        self.refresh(eng);
                    } else {
                        let _ = self.handle_key(eng, Key::Char(c.to_ascii_lowercase()), true);
                    }
                } else if dachen_key(c).is_some() {
                    if c == ' ' && !self.is_composing() {
                        self.items.insert(self.cursor, Item::Punct(" ".to_string()));
                        self.cursor += 1;
                    } else {
                        let _ = self.handle_key(eng, Key::Char(c), false);
                    }
                } else if self.eng_item.is_some() && matches!(c, '\'' | '_' | '+' | '#') {
                    if let Some(i) = self.eng_item {
                        if let Some(Item::Eng(w)) = self.items.get_mut(i) {
                            w.push(c);
                        }
                    }
                } else {
                    self.finalize_pending();
                    self.eng_item = None;
                    let p = if self.opts.full_width { to_full(c).to_string() } else { c.to_string() };
                    self.items.insert(self.cursor, Item::Punct(p));
                    self.cursor += 1;
                }
            }

            // Close any stray menus/commit buffers produced during replay and restore user options.
            self.choosing = None;
            self.cand_menu = None;
            self.quick = None;
            self.symbols = None;
            self.assoc = None;
            self.commit.clear();
            self.opts = saved_opts;
            eng.set_learning(saved_learning);
            self.cursor = self.items.len();
            self.refresh(eng);

            if !self.items.is_empty() && self.preedit().chars().any(is_han) {
                self.reconverted = Some(text.to_string());
                return true;
            }
            self.reset();
        }

        // Stage 2: toneless symbol-level lattice fallback (for `opts.toneless` or pure toneless
        // Dachen streams like "sucl" / "rupwu0wu0fucpcl").
        if !chars.iter().all(|&c| dachen_key(c).is_some()) {
            return false;
        }
        let bopo = keys_to_bopomofo(trimmed);
        let parsed = parse_stream(&bopo, 0);
        if parsed.is_empty() || parsed.len() > 60 {
            return false;
        }

        self.reset();
        let mut prefix_light = false;
        for &raw_c in &chars {
            let c = raw_c.to_ascii_lowercase();
            if matches!(c, '3' | '4' | '6' | '7' | ' ') {
                if c == '7' {
                    let attach_suffix = self.items.last().is_some_and(|it| {
                        matches!(it, Item::Sym(s) if !sym_has_suffix_tone(s))
                    });
                    if attach_suffix && !prefix_light {
                        if let Some(Item::Sym(s)) = self.items.last_mut() {
                            s.push('7');
                        }
                    } else {
                        prefix_light = true;
                    }
                } else if let Some(Item::Sym(s)) = self.items.last_mut() {
                    if !sym_has_suffix_tone(s) {
                        s.push(c);
                    }
                }
            } else {
                let mut key = String::with_capacity(2);
                if prefix_light {
                    key.push('7');
                    prefix_light = false;
                }
                key.push(c);
                self.items.push(Item::Sym(key));
            }
        }

        if self.items.is_empty() {
            return false;
        }
        self.cursor = self.items.len();
        self.reconverted = Some(text.to_string());
        self.refresh(eng);

        // Require at least one Han character in the decoded preedit so non-Zhuyin garbage fails cleanly.
        if !self.preedit().chars().any(is_han) {
            self.reset();
            return false;
        }
        true
    }

    /// The text before the cursor in the document (when the program lets us read it): the
    /// first words typed are converted as its continuation (up to 64 chars for neural reranking).
    pub fn set_context(&mut self, eng: &Engine, text_before: &str) {
        self.history = crate::engine::trim_neural_prefix(text_before);
        self.context = eng.context_of(&self.history);
    }

    fn append_history(&mut self, eng: &Engine, added: &str) {
        if added.is_empty() {
            return;
        }
        self.history.push_str(added);
        self.history = crate::engine::trim_neural_prefix(&self.history);
        self.context = eng.context_of(&self.history);
    }

    /// Clear rolling document history and reset LM context (e.g., on password fields or focus switch).
    pub fn clear_history(&mut self) {
        self.history.clear();
        self.context = crate::engine::Context::bos();
    }

    /// Produce an X-Ray diagnostic JSON snapshot of the active conversion run:
    /// pure n-gram Top-5 vs `ZLM1` neural reranking Top-5, Rank-1 flip detection,
    /// 64-char neural context, microsecond latency, and active feature tags.
    /// Zero overhead on the normal typing hot path (computed on demand only).
    pub fn inspect_xray_json(&self, eng: &Engine) -> String {
        let tai_norm = |s: &str| -> String {
            let mut t = if self.opts.tai { s.replace('臺', "台") } else { s.to_string() };
            if self.opts.simplified {
                t = crate::t2s::to_simplified(&t);
            }
            t
        };

        // Locate the active Syl or Sym run (at/before cursor, or the last run in items).
        let mut target_idx: Option<usize> = None;
        if self.cursor > 0 && matches!(self.items.get(self.cursor - 1), Some(Item::Syl(_) | Item::Sym(_))) {
            target_idx = Some(self.cursor - 1);
        } else if matches!(self.items.get(self.cursor), Some(Item::Syl(_) | Item::Sym(_))) {
            target_idx = Some(self.cursor);
        } else {
            for i in (0..self.items.len()).rev() {
                if matches!(self.items[i], Item::Syl(_) | Item::Sym(_)) {
                    target_idx = Some(i);
                    break;
                }
            }
        }

        let mut mode = "idle";
        let mut ngram_top: Vec<(String, f64)> = Vec::new();
        let mut neural_top: Vec<(String, f64, f64, f64)> = Vec::new(); // (text, combined, ngram, neural_lp)
        #[allow(unused_mut)]
        let mut latency_us: u64 = 0;
        let mut ctx_used = self.context.neural().to_string();

        if let Some(pos) = target_idx {
            let is_sym = matches!(self.items[pos], Item::Sym(_));
            let mut start = pos;
            while start > 0 && matches!(self.items[start - 1], Item::Sym(_)) == is_sym && matches!(self.items[start - 1], Item::Syl(_) | Item::Sym(_)) {
                start -= 1;
            }
            let mut end = pos + 1;
            while end < self.items.len() && matches!(self.items[end], Item::Sym(_)) == is_sym && matches!(self.items[end], Item::Syl(_) | Item::Sym(_)) {
                end += 1;
            }

            let pins: Vec<(usize, usize, String)> = self
                .pins
                .iter()
                .filter(|p| p.start >= start && p.end <= end)
                .map(|p| (p.start - start, p.end - start, p.text.clone()))
                .collect();
            let after_number = self.opts.numbers
                && start.checked_sub(1).and_then(|j| self.items.get(j)).is_some_and(item_is_number);
            let ctx = if start == 0 { self.context.clone() } else { crate::engine::Context::bos() };
            ctx_used = ctx.neural().to_string();

            #[cfg(not(target_arch = "wasm32"))]
            let t0 = std::time::Instant::now();

            if is_sym {
                mode = "toneless";
                let mut tokens = Vec::with_capacity(end - start);
                for it in &self.items[start..end] {
                    if let Item::Sym(k) = it {
                        if let Some(tok) = sym_to_token(k) {
                            tokens.push(tok);
                        }
                    }
                }
                if !tokens.is_empty() {
                    let cands = eng.convert_stream_in_context(&tokens, 8, &pins, after_number, &ctx);
                    for c in cands.iter().take(5) {
                        ngram_top.push((tai_norm(&c.text), c.score));
                    }
                    if let Some(r) = eng.rerank.get().filter(|_| eng.use_rerank) {
                        if cands.len() >= 2 && cands[0].text.chars().count() >= 2 {
                            let texts: Vec<&str> = cands.iter().take(8).map(|c| c.text.as_str()).collect();
                            if let Some(lps) = r.scorer.logprob_with_prefix(ctx.neural(), &texts) {
                                for (c, lp) in cands.iter().take(8).zip(lps) {
                                    let comb = c.score + r.weight * lp;
                                    neural_top.push((tai_norm(&c.text), comb, c.score, lp));
                                }
                                neural_top.sort_by(|a, b| b.1.total_cmp(&a.1));
                                neural_top.truncate(5);
                            }
                        }
                    }
                }
            } else {
                mode = "toned";
                let mut syls = Vec::with_capacity(end - start);
                for it in &self.items[start..end] {
                    if let Item::Syl(k) = it {
                        let parsed = parse_stream(&keys_to_bopomofo(k), 0);
                        if let Some(&s) = parsed.first() {
                            syls.push(s);
                        }
                    }
                }
                if !syls.is_empty() {
                    let cands = eng.convert_in_context(&syls, 5, &pins, after_number, &ctx);
                    for c in &cands {
                        ngram_top.push((tai_norm(&c.text), c.score));
                    }
                    if let Some(r) = eng.rerank.get().filter(|_| eng.use_rerank) {
                        if cands.len() >= 2 && syls.len() >= 2 {
                            let texts: Vec<&str> = cands.iter().map(|c| c.text.as_str()).collect();
                            if let Some(lps) = r.scorer.logprob_with_prefix(ctx.neural(), &texts) {
                                for (c, lp) in cands.iter().zip(lps) {
                                    let comb = c.score + r.weight * lp;
                                    neural_top.push((tai_norm(&c.text), comb, c.score, lp));
                                }
                                neural_top.sort_by(|a, b| b.1.total_cmp(&a.1));
                            }
                        }
                    }
                }
            }

            #[cfg(not(target_arch = "wasm32"))]
            {
                latency_us = t0.elapsed().as_micros() as u64;
            }
        }

        let flipped = !ngram_top.is_empty()
            && !neural_top.is_empty()
            && ngram_top[0].0 != neural_top[0].0;

        let mut tags: Vec<&str> = Vec::new();
        if flipped {
            tags.push("ZLM1 翻盤");
        }
        if !ctx_used.is_empty() {
            tags.push("64字前文");
        }
        if mode == "toneless" {
            tags.push("免打聲調格圖");
        }
        if self.items.iter().any(|it| matches!(it, Item::Eng(_))) {
            tags.push("中英混打");
        }
        if let Some(orig) = &self.reconverted {
            if !orig.chars().any(is_han) {
                tags.push("忘切英文救回");
            }
        }
        tags.push("100% 離線");

        let mut out = String::with_capacity(512);
        out.push_str("{\"preedit\":");
        out.push_str(&json_esc(self.preedit()));
        out.push_str(",\"mode\":");
        out.push_str(&json_esc(mode));
        out.push_str(",\"neural_enabled\":");
        out.push_str(if eng.use_rerank { "true" } else { "false" });
        out.push_str(",\"neural_loaded\":");
        out.push_str(if eng.rerank.get().is_some() { "true" } else { "false" });
        out.push_str(",\"context\":");
        out.push_str(&json_esc(&ctx_used));
        out.push_str(",\"latency_us\":");
        out.push_str(&latency_us.to_string());
        out.push_str(",\"flipped\":");
        out.push_str(if flipped { "true" } else { "false" });
        out.push_str(",\"ngram_top\":[");
        for (i, (t, sc)) in ngram_top.iter().enumerate() {
            if i > 0 {
                out.push(',');
            }
            let _ = std::fmt::Write::write_fmt(
                &mut out,
                format_args!("{{\"text\":{},\"score\":{:.3}}}", json_esc(t), sc),
            );
        }
        out.push_str("],\"neural_top\":[");
        for (i, (t, comb, ng, nn)) in neural_top.iter().enumerate() {
            if i > 0 {
                out.push(',');
            }
            let _ = std::fmt::Write::write_fmt(
                &mut out,
                format_args!(
                    "{{\"text\":{},\"score\":{:.3},\"ngram\":{:.3},\"neural\":{:.3}}}",
                    json_esc(t),
                    comb,
                    ng,
                    nn
                ),
            );
        }
        out.push_str("],\"tags\":[");
        for (i, tag) in tags.iter().enumerate() {
            if i > 0 {
                out.push(',');
            }
            out.push_str(&json_esc(tag));
        }
        out.push_str("]}");
        out
    }

    pub fn options(&self) -> &Options {
        &self.opts
    }
    pub fn set_options(&mut self, mut opts: Options) {
        if opts.select_keys.is_empty() {
            opts.select_keys = Options::default().select_keys;
        }
        self.opts = opts;
        self.view = None;
        let pp = self.per_page();
        let clamp_choosing = |c: &mut Choosing| {
            let ps = if c.expanded { pp.min(6) * GRID_ROWS } else { pp };
            let pages = c.cands.len().div_ceil(ps).max(1);
            if c.page >= pages {
                c.page = pages - 1;
                c.sel = 0;
            }
            let on_page = ps.min(c.cands.len().saturating_sub(c.page * ps));
            if on_page == 0 || c.sel >= on_page {
                c.sel = 0;
            }
        };
        if let Some(c) = self.choosing.as_mut() {
            clamp_choosing(c);
        }
        if let Some(m) = self.cand_menu.as_mut() {
            clamp_choosing(&mut m.back);
            if m.actions.is_empty() || m.sel >= m.actions.len() {
                m.sel = 0;
            }
        }
        if let Some(q) = self.quick.as_mut() {
            let n = q.cands.len().min(pp);
            if n == 0 || q.sel >= n {
                q.sel = 0;
            }
        }
        if let Some(m) = self.punct_menu.as_mut() {
            let pages = m.cands.len().div_ceil(pp).max(1);
            if m.page >= pages {
                m.page = pages - 1;
                m.sel = 0;
            }
            let on_page = pp.min(m.cands.len().saturating_sub(m.page * pp));
            if on_page == 0 || m.sel >= on_page {
                m.sel = 0;
            }
        }
        if let Some(a) = self.assoc.as_mut() {
            let pages = a.cands.len().div_ceil(pp).max(1);
            if a.page >= pages {
                a.page = pages - 1;
            }
        }
        if self.symbols.is_some() {
            self.clamp_symbols();
        }
    }

    fn clamp_symbols(&mut self) {
        let ncat = self.symbol_cat_count();
        let pp = self.per_page();
        if let Some(m) = self.symbols.as_mut() {
            if let Some(c) = m.cat {
                if c >= ncat {
                    m.cat = None;
                    m.page = 0;
                    m.sel = 0;
                }
            }
        }
        let ps = self.symbol_page_size();
        let n = self.symbol_entries_len();
        if let Some(m) = self.symbols.as_mut() {
            let pages = n.div_ceil(ps).max(1);
            if m.page >= pages {
                m.page = pages - 1;
                m.sel = 0;
            }
            let on_page = ps.min(n.saturating_sub(m.page * ps));
            if on_page == 0 || m.sel >= on_page {
                m.sel = 0;
            }
            let _ = pp;
        }
    }

    pub fn is_composing(&self) -> bool {
        !self.items.is_empty() || !self.pending.is_empty()
    }
    /// True while a candidate list or the symbol menu is open.
    pub fn is_choosing(&self) -> bool {
        self.choosing.is_some()
            || self.symbols.is_some()
            || self.punct_menu.is_some()
            || self.cand_menu.is_some()
            || self.assoc.is_some()
            || self.quick.is_some()
    }

    /// Candidates per page right now (more in the expanded grid).
    fn page_size(&self) -> usize {
        if self.symbols.is_some() {
            return self.symbol_page_size();
        }
        match &self.choosing {
            Some(c) if c.expanded => self.grid_cols() * GRID_ROWS,
            _ => self.per_page(),
        }
    }

    /// Columns of the expanded grid; 0 when the list is not expanded.
    pub fn grid_cols(&self) -> usize {
        if let Some(SymbolMenu { cat: Some(_), .. }) = &self.symbols {
            return SYM_COLS;
        }
        match &self.choosing {
            Some(c) if c.expanded => self.per_page().min(6),
            _ => 0,
        }
    }

    /// Bopomofo of the word whose candidates are shown ("" for other lists).
    pub fn reading(&self) -> String {
        match (&self.choosing, &self.cand_menu) {
            (Some(c), None) => c.reading.clone(),
            _ => String::new(),
        }
    }

    /// Kind and flags of each row of [`Session::page_candidates`] (GROUP_* | FLAG_*).
    pub fn page_info(&self, eng: &Engine) -> Vec<u32> {
        let kind = |text: &str, english: bool, number_form: bool, emoji: bool| -> u32 {
            let t = text.trim_end();
            let mut g = if emoji {
                GROUP_EMOJI
            } else if number_form {
                GROUP_NUMBER
            } else if english || t.is_ascii() {
                if is_number_word(t) { GROUP_NUMBER } else { GROUP_ENGLISH }
            } else if t.chars().all(is_han) {
                if t.chars().count() == 1 { GROUP_CHAR } else { GROUP_WORD }
            } else {
                GROUP_WORD
            };
            if t.is_empty() {
                g = GROUP_OTHER;
            }
            if eng.is_user_word(t) {
                g |= FLAG_USER_WORD;
            } else if eng.pick_count(t) > 0 || (english && is_digits(t) && eng.mixed_pref(t) == Some(true)) {
                g |= FLAG_LEARNED;
            }
            g
        };
        if self.cand_menu.is_some() || self.punct_menu.is_some() || self.symbols.is_some() || self.quick.is_some() {
            return vec![GROUP_OTHER; self.page_candidates().len()];
        }
        if let Some(a) = &self.assoc {
            let pp = self.per_page();
            return a.cands.iter().skip(a.page * pp).take(pp).map(|t| kind(t, false, false, false)).collect();
        }
        let Some(ch) = &self.choosing else { return Vec::new() };
        let ps = self.page_size();
        ch.cands
            .iter()
            .skip(ch.page * ps)
            .take(ps)
            .map(|c| kind(&c.text, c.english, c.number_form, c.emoji))
            .collect()
    }

    /// Title of the open list (the symbol category), empty for ordinary candidates.
    pub fn title(&self) -> String {
        if let Some(q) = &self.quick {
            return format!("快捷文字「{}」", q.code);
        }
        if self.assoc.is_some() {
            return "聯想詞（Shift＋選字鍵）".to_string();
        }
        if let Some(m) = &self.cand_menu {
            return m.back.cands.get(m.idx).map_or(String::new(), |c| format!("「{}」", c.text.trim_end()));
        }
        if let Some(m) = &self.punct_menu {
            return match self.items.get(m.item) {
                Some(Item::Eng(t)) if is_number_word(t.trim_end()) => "數字 / 注音".to_string(),
                Some(Item::Eng(_)) => "英文 / 注音".to_string(),
                _ => "標點符號".to_string(),
            };
        }
        match &self.symbols {
            Some(SymbolMenu { cat: None, .. }) => "符號（選擇分類）".to_string(),
            Some(SymbolMenu { cat: Some(c), .. }) => {
                let ncat = self.symbol_cat_count();
                let name = self.symbol_cat_name(*c).unwrap_or("符號");
                format!("{} ({}/{})", name, (*c + 1).min(ncat), ncat)
            }
            None => String::new(),
        }
    }

    /// Entries per page of the symbol menu: categories one per row, symbols in a grid.
    fn symbol_page_size(&self) -> usize {
        match &self.symbols {
            Some(SymbolMenu { cat: Some(_), .. }) => SYM_COLS * SYM_ROWS,
            _ => self.per_page(),
        }
    }

    fn symbol_cat_count(&self) -> usize {
        SYMBOL_CATEGORIES.len() + usize::from(!self.quick_text.is_empty())
    }

    fn symbol_cat_name(&self, idx: usize) -> Option<&'static str> {
        if let Some((name, _)) = SYMBOL_CATEGORIES.get(idx) {
            Some(*name)
        } else if idx == SYMBOL_CATEGORIES.len() && !self.quick_text.is_empty() {
            Some("快捷文字")
        } else {
            None
        }
    }

    fn symbol_cat_slice(&self, idx: usize) -> &[String] {
        let base = static_symbol_categories(self.opts.full_width);
        if let Some((_, syms)) = base.get(idx) {
            syms.as_slice()
        } else if idx == base.len() && !self.quick_text.is_empty() {
            self.quick_text.as_slice()
        } else {
            &[]
        }
    }

    fn symbol_entries_len(&self) -> usize {
        match &self.symbols {
            Some(SymbolMenu { cat: Some(c), .. }) => self.symbol_cat_slice(*c).len(),
            Some(SymbolMenu { cat: None, .. }) => self.symbol_cat_count(),
            None => 0,
        }
    }

    /// The entries of the symbol menu's current level: categories (name and a few symbols) or symbols.
    fn symbol_entries(&self) -> Vec<String> {
        match &self.symbols {
            Some(SymbolMenu { cat: Some(c), .. }) => self.symbol_cat_slice(*c).to_vec(),
            Some(SymbolMenu { cat: None, .. }) => {
                let base = static_symbol_categories(self.opts.full_width);
                let mut out: Vec<String> = base
                    .iter()
                    .map(|(name, syms)| format!("{name}　{}", syms.iter().take(5).cloned().collect::<Vec<_>>().join(" ")))
                    .collect();
                if !self.quick_text.is_empty() {
                    out.push(format!(
                        "快捷文字　{}",
                        self.quick_text.iter().take(5).cloned().collect::<Vec<_>>().join(" ")
                    ));
                }
                out
            }
            None => Vec::new(),
        }
    }

    /// Extra user symbols/phrases shown as the last category of the symbol menu.
    pub fn set_quick_text(&mut self, items: Vec<String>) {
        self.quick_text = items;
        if self.symbols.is_some() {
            self.clamp_symbols();
        }
    }

    /// Quick-text codes: typing `code` (as an English word, letters that are no Bopomofo syllable)
    /// offers `text`; a select key, Enter or a click puts it in place of the word.
    pub fn set_quick_codes(&mut self, codes: Vec<(String, String)>) {
        self.quick_codes = codes.into_iter().map(|(c, t)| (c.to_lowercase(), t)).collect();
    }

    /// Text that should be inserted into the application; clears it.
    pub fn take_commit(&mut self) -> String {
        std::mem::take(&mut self.commit)
    }
    /// Where the caret goes with the text from [`Session::take_commit`]: < 0 = that many UTF-16
    /// units before the end of the inserted text (inside a bracket pair), > 0 = the text is a
    /// closing bracket: if the same character follows the caret, move past it instead of
    /// inserting. 0 = after the text.
    pub fn take_caret_move(&mut self) -> i32 {
        std::mem::take(&mut self.caret_move)
    }
    pub fn has_commit(&self) -> bool {
        !self.commit.is_empty()
    }

    /// Text of the composition (converted sentence + the Bopomofo being typed).
    pub fn preedit(&self) -> &str {
        self.view.as_ref().map_or("", |v| v.text.as_str())
    }
    /// Cursor position inside [`Session::preedit`], in UTF-16 code units.
    pub fn cursor_utf16(&self) -> usize {
        self.view.as_ref().map_or(0, |v| v.cursor_u16)
    }

    /// Text as shown and typed: Simplified Chinese when that option is on.
    fn shown(&self, text: &str) -> String {
        if self.opts.simplified {
            crate::t2s::to_simplified(text)
        } else if self.opts.tai && text.contains('臺') {
            text.replace('臺', "台")
        } else {
            text.to_string()
        }
    }

    fn per_page(&self) -> usize {
        self.opts.per_page.min(self.opts.select_keys.len()).max(1)
    }

    fn select_key(&self, idx: usize) -> char {
        self.opts.select_keys.get(idx).copied().unwrap_or(' ')
    }

    /// Candidates on the current page as `(select key, text)`.
    pub fn page_candidates(&self) -> Vec<(char, String)> {
        let pp = self.per_page();
        if let Some(q) = &self.quick {
            return q.cands.iter().take(pp).enumerate().map(|(i, t)| (self.select_key(i), t.clone())).collect();
        }
        if let Some(m) = &self.cand_menu {
            // Every action is shown (at most four), even with fewer candidates per page: the
            // arrow keys reach all of them.
            let n = self.opts.select_keys.len().max(m.actions.len());
            return m.actions.iter().take(n).enumerate().map(|(i, a)| (self.select_key(i), a.label().to_string())).collect();
        }
        if let Some(m) = &self.punct_menu {
            return m
                .cands
                .iter()
                .skip(m.page * pp)
                .take(pp)
                .enumerate()
                .map(|(i, t)| (self.select_key(i), t.clone()))
                .collect();
        }
        if let Some(m) = &self.symbols {
            let ps = self.symbol_page_size();
            let entries = self.symbol_entries();
            let page = entries.iter().skip(m.page * ps).take(ps);
            if m.cat.is_none() {
                return page.enumerate().map(|(i, t)| (self.select_key(i), t.clone())).collect();
            }
            // grid: the select keys pick within the row holding the highlight
            let row = m.sel / SYM_COLS;
            return page
                .enumerate()
                .map(|(i, t)| (if i / SYM_COLS == row { self.select_key(i % SYM_COLS) } else { ' ' }, t.clone()))
                .collect();
        }
        if let Some(a) = &self.assoc {
            return a
                .cands
                .iter()
                .skip(a.page * pp)
                .take(pp)
                .enumerate()
                .map(|(i, t)| (self.select_key(i), self.shown(t)))
                .collect();
        }
        let Some(ch) = &self.choosing else { return Vec::new() };
        if ch.expanded {
            // Grid: the select keys pick within the row holding the highlight.
            let (cols, ps) = (self.grid_cols(), self.page_size());
            let row = ch.sel / cols;
            return ch
                .cands
                .iter()
                .skip(ch.page * ps)
                .take(ps)
                .enumerate()
                .map(|(i, c)| {
                    let t = if c.english && self.opts.full_width { to_full_str(&c.text) } else { self.shown(&c.text) };
                    (if i / cols == row { self.select_key(i % cols) } else { ' ' }, t)
                })
                .collect();
        }
        let mut key = 0;
        ch.cands
            .iter()
            .skip(ch.page * pp)
            .take(pp)
            .map(|c| {
                let t = if c.english && self.opts.full_width { to_full_str(&c.text) } else { self.shown(&c.text) };
                if self.opts.emoji_unnumbered && is_emoji_cand(c) {
                    return (' ', t);
                }
                key += 1;
                (self.select_key(key - 1), t)
            })
            .collect()
    }

    /// Index on the current candidate page of the row picked with select key number `k`
    /// (emoji skipped when they take no key).
    fn keyed_row(&self, ch: &Choosing, pp: usize, k: usize) -> usize {
        if !self.opts.emoji_unnumbered {
            return k;
        }
        let page = ch.cands.iter().skip(ch.page * pp).take(pp);
        page.enumerate().filter(|(_, c)| !is_emoji_cand(c)).nth(k).map_or(usize::MAX / 2, |(i, _)| i)
    }
    /// Highlighted row within the current page.
    pub fn selected(&self) -> usize {
        if let Some(q) = &self.quick {
            return q.sel;
        }
        if let Some(m) = &self.cand_menu {
            return m.sel;
        }
        if self.assoc.is_some() {
            return usize::MAX; // nothing highlighted: plain keys type on
        }
        if let Some(m) = &self.punct_menu {
            return m.sel;
        }
        match &self.symbols {
            Some(m) => m.sel,
            None => self.choosing.as_ref().map_or(0, |c| c.sel),
        }
    }
    pub fn page(&self) -> usize {
        if self.cand_menu.is_some() || self.quick.is_some() {
            return 0;
        }
        if let Some(a) = &self.assoc {
            return a.page;
        }
        if let Some(m) = &self.punct_menu {
            return m.page;
        }
        match &self.symbols {
            Some(m) => m.page,
            None => self.choosing.as_ref().map_or(0, |c| c.page),
        }
    }
    pub fn page_count(&self) -> usize {
        let pp = self.per_page();
        if self.cand_menu.is_some() || self.quick.is_some() {
            return 1;
        }
        if let Some(a) = &self.assoc {
            return a.cands.len().div_ceil(pp);
        }
        if let Some(m) = &self.punct_menu {
            return m.cands.len().div_ceil(pp);
        }
        if self.symbols.is_some() {
            let ps = self.symbol_page_size();
            return self.symbol_entries_len().div_ceil(ps);
        }
        let ps = self.page_size();
        self.choosing.as_ref().map_or(0, |c| c.cands.len().div_ceil(ps))
    }

    /// Pick row `row` of the current page with the mouse (candidate list or symbol menu).
    /// Returns true if a list was open.
    pub fn select_row(&mut self, eng: &mut Engine, row: usize) -> bool {
        let pp = self.per_page();
        if let Some(m) = &self.cand_menu {
            if row < m.actions.len() {
                self.run_cand_action(eng, row);
                self.refresh(eng);
            }
            return true;
        }
        if row >= self.page_size() {
            return self.is_choosing();
        }
        if self.quick.is_some() {
            self.pick_quick(row);
            self.refresh(eng);
            return true;
        }
        if let Some(a) = &self.assoc {
            let idx = a.page * pp + row;
            if idx < a.cands.len() {
                self.pick_assoc(eng, idx);
            }
            self.refresh(eng);
            self.open_assoc_if_due(eng);
            return true;
        }
        if let Some(m) = &self.punct_menu {
            let chosen = m.cands.get(m.page * pp + row).cloned();
            if chosen.is_some() {
                self.close_punct_menu(eng, chosen);
            }
            self.refresh(eng);
            return true;
        }
        if let Some(m) = &self.symbols {
            let idx = m.page * self.symbol_page_size() + row;
            match m.cat {
                None => {
                    if idx < self.symbol_cat_count() {
                        self.symbols = Some(SymbolMenu { cat: Some(idx), page: 0, sel: 0 });
                    }
                }
                Some(cat) => {
                    if let Some(sym) = self.symbol_cat_slice(cat).get(idx).cloned() {
                        self.symbols = None;
                        self.punct(eng, &sym);
                    }
                }
            }
            self.refresh(eng);
            return true;
        }
        if let Some(ch) = &self.choosing {
            let idx = ch.page * self.page_size() + row;
            if idx < ch.cands.len() {
                self.select(eng, idx);
            }
            self.refresh(eng);
            return true;
        }
        false
    }

    /// Discard everything (Esc, or when the focus moves and nothing should be kept).
    pub fn reset(&mut self) {
        self.reconverted = None;
        self.items.clear();
        self.pending.clear();
        self.cursor = 0;
        self.pins.clear();
        self.raw_keys.clear();
        self.sel_anchor = None;
        self.choosing = None;
        self.cand_menu = None;
        self.assoc = None;
        self.auto_close = None;
        self.quick = None;
        self.quick_dismissed = None;
        self.symbols = None;
        self.punct_menu = None;
        self.eng_item = None;
        self.eng_tail = None;
        self.view = None;
    }

    /// Show the next (`delta` > 0) or previous page of the open list (mouse wheel, page arrows).
    /// Returns true if a list was open.
    pub fn turn_page(&mut self, eng: &mut Engine, delta: i32) -> bool {
        if !self.is_choosing() {
            return false;
        }
        let pp = self.per_page();
        if let Some(a) = &mut self.assoc {
            let pages = a.cands.len().div_ceil(pp).max(1);
            a.page = ((a.page as i64 + delta.signum() as i64).rem_euclid(pages as i64)) as usize;
            return true;
        }
        if self.cand_menu.is_none() && delta != 0 {
            self.handle_key(eng, if delta > 0 { Key::PageDown } else { Key::PageUp }, false);
        }
        true
    }

    /// Right-click on row `row` of the candidate list: open the actions for that candidate
    /// (use it, pin it as a user word, forget what was learned about it, copy it). Esc returns
    /// to the list. Returns true if the actions opened.
    pub fn open_candidate_menu(&mut self, eng: &mut Engine, row: usize) -> bool {
        let ps = self.page_size();
        let Some(ch) = &self.choosing else { return false };
        let idx = ch.page * ps + row;
        let Some(c) = ch.cands.get(idx) else { return false };
        let mut actions = vec![CandAction::Use];
        if eng.is_user_word(&c.text) {
            actions.push(CandAction::Unpin);
        } else if self.pin_reading(eng, ch.first_item, c).is_some() {
            actions.push(CandAction::Pin);
        }
        actions.extend([CandAction::Forget, CandAction::Copy]);
        let back = self.choosing.take().unwrap();
        self.cand_menu = Some(CandMenu { back, idx, actions, sel: 0 });
        true
    }

    /// The reading to store a candidate as a user word: the syllables typed for it, when it is
    /// a Chinese word with one character per syllable. Untoned syllables are resolved to real
    /// dictionary tones via [`Engine::resolve_word_reading`].
    fn pin_reading(&self, eng: &Engine, first: usize, c: &Cand) -> Option<String> {
        if c.english || c.number_form || c.text.is_empty() {
            return None;
        }
        let first = first.saturating_sub(c.back);
        let is_han = |ch: char| matches!(ch as u32, 0x3400..=0x4DBF | 0x4E00..=0x9FFF | 0xF900..=0xFAFF | 0x20000..=0x3134F);
        if !c.text.chars().all(is_han) {
            return None;
        }
        if matches!(self.items.get(first), Some(Item::Sym(_))) {
            let mut tokens = Vec::with_capacity(c.len);
            for i in first..first + c.len {
                match self.items.get(i) {
                    Some(Item::Sym(k)) => tokens.push(sym_to_token(k)?),
                    _ => return None,
                }
            }
            let nchars = c.text.chars().count();
            let raw_syls = eng
                .stream_word_candidates(&tokens, 0, &crate::engine::Context::bos())
                .into_iter()
                .find(|(l, t, _, s)| *l == tokens.len() && self.shown(t) == self.shown(&c.text) && s.len() == nchars)
                .map(|(_, _, _, s)| s);
            let resolved = match raw_syls {
                Some(s) => eng.resolve_word_reading(&c.text, &s),
                None => eng.lex.auto_reading(&c.text)?,
            };
            if resolved.len() != nchars {
                return None;
            }
            return Some(crate::bopomofo::format_reading(&resolved));
        }
        if c.text.chars().count() != c.len {
            return None;
        }
        let mut syl = Vec::new();
        for i in first..first + c.len {
            match self.items.get(i) {
                Some(Item::Syl(k)) => syl.push(item_syllable(k)),
                _ => return None,
            }
        }
        let resolved = eng.resolve_word_reading(&c.text, &syl);
        Some(crate::bopomofo::format_reading(&resolved))
    }

    fn run_cand_action(&mut self, eng: &mut Engine, row: usize) {
        let Some(m) = self.cand_menu.take() else { return };
        let Some(&action) = m.actions.get(row) else {
            self.cand_menu = Some(m);
            return;
        };
        let cand = m.back.cands[m.idx].clone();
        match action {
            CandAction::Use | CandAction::Pin => {
                if action == CandAction::Pin {
                    if let Some(reading) = self.pin_reading(eng, m.back.first_item, &cand) {
                        self.new_user_word = Some(format!("{}\t{}", cand.text, reading));
                    }
                }
                self.choosing = Some(m.back);
                self.select(eng, m.idx);
            }
            CandAction::Forget => {
                eng.forget(&cand.text); // only this word
                self.choosing = Some(m.back);
            }
            CandAction::Unpin => {
                self.removed_user_word = Some(cand.text.clone());
                self.choosing = Some(m.back);
            }
            CandAction::Copy => {
                let text = if cand.english && self.opts.full_width {
                    to_full_str(cand.text.trim_end())
                } else {
                    self.shown(cand.text.trim_end())
                };
                self.clipboard = Some(text);
                self.choosing = Some(m.back);
            }
        }
    }

    fn dispatch_cand_menu(&mut self, eng: &mut Engine, key: Key, shift: bool) -> bool {
        let Some((n, sel)) = self.cand_menu.as_ref().map(|m| (m.actions.len(), m.sel)) else {
            return false;
        };
        if n == 0 {
            self.cand_menu = None;
            return true;
        }
        match key {
            Key::Char(c) if !shift => {
                if let Some(k) = self.opts.select_keys.iter().position(|&x| x == c) {
                    if k < n {
                        self.run_cand_action(eng, k);
                    }
                } else if c == ' ' {
                    self.cand_menu = None;
                    return self.space_after_list();
                }
            }
            Key::Enter => self.run_cand_action(eng, sel),
            Key::Down => {
                if let Some(m) = self.cand_menu.as_mut() {
                    m.sel = (sel + 1) % n;
                }
            }
            Key::Up => {
                if let Some(m) = self.cand_menu.as_mut() {
                    m.sel = (sel + n - 1) % n;
                }
            }
            Key::Esc | Key::Left | Key::Backspace => {
                if let Some(m) = self.cand_menu.take() {
                    self.choosing = Some(m.back); // back to the candidate list
                }
            }
            _ => {}
        }
        true
    }

    /// Text to put on the clipboard (from the candidate actions); clears it.
    pub fn take_clipboard(&mut self) -> Option<String> {
        self.clipboard.take()
    }
    /// A `word<TAB>reading` line to add to the user word list (from the candidate actions); clears it.
    /// The selected items (Shift+arrows while composing), if any.
    fn selection(&self) -> Option<(usize, usize)> {
        let a = self.sel_anchor?;
        let (s, e) = (a.min(self.cursor), a.max(self.cursor));
        (s < e && e <= self.items.len()).then_some((s, e))
    }

    /// The selection as a user word line ("word<TAB>reading"): Chinese characters only, one per
    /// typed syllable, at most [`MAX_SELECTION_WORD`] of them.
    fn selection_word(&self, eng: &Engine) -> Option<String> {
        if !self.opts.select_to_word {
            return None;
        }
        let (s, e) = self.selection()?;
        let view = self.view.as_ref()?;
        let mut text = String::new();
        let mut syl = Vec::new();
        let is_sym = matches!(self.items.get(s), Some(Item::Sym(_)));
        if is_sym {
            if !(s..e).all(|i| matches!(self.items.get(i), Some(Item::Sym(_)))) {
                return None;
            }
            for sr in &view.stream_runs {
                for seg in &sr.best {
                    let gstart = sr.first + seg.start;
                    let gend = sr.first + seg.end;
                    if gend <= s || gstart >= e {
                        continue;
                    }
                    if seg.unk || seg.text.chars().count() != seg.syls.len() || seg.syls.len() != seg.syl_ends.len() {
                        return None;
                    }
                    let mut cstart = gstart;
                    for ((ch, &sy), &cend_local) in seg.text.chars().zip(&seg.syls).zip(&seg.syl_ends) {
                        let cend = sr.first + cend_local;
                        if cstart >= s && cend <= e {
                            text.push(ch);
                            syl.push(sy);
                        } else if cend > s && cstart < e {
                            return None; // partial syllable selected
                        }
                        cstart = cend;
                    }
                }
            }
            if text.is_empty() || text.chars().count() > MAX_SELECTION_WORD {
                return None;
            }
        } else {
            if e - s > MAX_SELECTION_WORD {
                return None;
            }
            for i in s..e {
                let Some(Item::Syl(k)) = self.items.get(i) else { return None };
                syl.push(item_syllable(k));
                // the character shown for this syllable
                let u = view.units.iter().find(|u| u.start <= i && i < u.end)?;
                let chars: Vec<char> = u.text.chars().collect();
                if chars.len() != u.end - u.start {
                    return None;
                }
                text.push(chars[i - u.start]);
            }
        }
        let is_han = |ch: char| matches!(ch as u32, 0x3400..=0x4DBF | 0x4E00..=0x9FFF | 0xF900..=0xFAFF | 0x20000..=0x3134F);
        if !text.chars().all(is_han) {
            return None;
        }
        let resolved = eng.resolve_word_reading(&text, &syl);
        Some(format!("{}\t{}", text, crate::bopomofo::format_reading(&resolved)))
    }

    /// Previous decoded-character boundary `< pos` (steps 1 Chinese char at a time in toneless mode).
    fn prev_char_stop(&self, pos: usize) -> usize {
        if let Some(view) = &self.view {
            if let Some(&prev) = view.char_stops.iter().rev().find(|&&x| x < pos) {
                return prev;
            }
        }
        pos.saturating_sub(1)
    }

    /// Next decoded-character boundary `> pos` (steps 1 Chinese char at a time in toneless mode).
    fn next_char_stop(&self, pos: usize) -> usize {
        if let Some(view) = &self.view {
            if let Some(&next) = view.char_stops.iter().find(|&&x| x > pos) {
                return next;
            }
        }
        (pos + 1).min(self.items.len())
    }

    /// The selection in the preedit, in UTF-16 units: (start, end).
    pub fn selection_utf16(&self) -> Option<(usize, usize)> {
        let (s, e) = self.selection()?;
        Some((self.item_utf16(s)?, self.item_utf16(e)?))
    }

    /// The word the candidate list is open for, or that ↓ would open it for when the cursor was
    /// moved into the composition, in UTF-16 units of the preedit: (start, end). None while
    /// typing at the end (nothing to point at) or with Bopomofo being typed.
    pub fn cursor_word_utf16(&self) -> Option<(usize, usize)> {
        let n = self.items.len();
        if n == 0 || !self.pending.is_empty() {
            return None;
        }
        let mut f = match &self.choosing {
            Some(ch) => ch.first_item,
            None if self.cursor < n && self.symbols.is_none() && self.punct_menu.is_none() && self.assoc.is_none() => self.cursor,
            None => return None,
        };
        match self.items.get(f)? {
            Item::Eng(_) => return Some((self.item_utf16(f)?, self.item_utf16(f + 1)?)),
            Item::Punct(_) if f > 0 && matches!(self.items[f - 1], Item::Syl(_) | Item::Sym(_)) => f -= 1,
            Item::Punct(_) => return None,
            Item::Syl(_) | Item::Sym(_) => {}
        }
        let view = self.view.as_ref()?;
        if let Some(run) = view.runs.iter().find(|r| r.has(f)) {
            let local = f - run.first;
            let seg = run.best.iter().find(|s| s.start <= local && local < s.end)?;
            let (a, b) = (self.item_utf16(run.first + seg.start)?, self.item_utf16(run.first + seg.end)?);
            return (a < b).then_some((a, b));
        }
        if let Some(run) = view.stream_runs.iter().find(|r| r.has(f)) {
            let local = f - run.first;
            let seg = run.best.iter().find(|s| s.start <= local && local < s.end)?;
            let (a, b) = (self.item_utf16(run.first + seg.start)?, self.item_utf16(run.first + seg.end)?);
            return (a < b).then_some((a, b));
        }
        None
    }

    /// Where item `item` starts in the preedit, in UTF-16 units.
    fn item_utf16(&self, item: usize) -> Option<usize> {
        let view = self.view.as_ref()?;
        let at = |item: usize| -> usize {
            let mut n = 0;
            for u in &view.units {
                if u.end <= item {
                    n += self.shown(&u.text).encode_utf16().count();
                } else if u.start < item {
                    let chars: Vec<char> = u.text.chars().collect();
                    if chars.len() == u.syl_ends.len() {
                        let k = u.syl_ends.iter().filter(|&&se| se <= item).count();
                        n += self.shown(&chars[..k].iter().collect::<String>()).encode_utf16().count();
                    }
                }
            }
            n
        };
        Some(at(item))
    }

    /// "已加入自訂詞彙：…" once, after Enter added the selection.
    pub fn take_notice(&mut self) -> Option<String> {
        self.notice.take()
    }

    pub fn take_removed_user_word(&mut self) -> Option<String> {
        self.removed_user_word.take()
    }
    pub fn take_new_user_word(&mut self) -> Option<String> {
        self.new_user_word.take()
    }

    /// Commit whatever is in the buffer (e.g. on focus loss).
    pub fn flush(&mut self, eng: &mut Engine) {
        if self.is_composing() {
            self.commit_all(eng);
        }
        self.assoc = None;
        self.assoc_from = None; // focus moved: no associated phrases
        self.context = crate::engine::Context::bos();
        self.history.clear();
    }

    /// Would [`Session::handle_key`] consume this key right now? (No side effects.)
    /// While composing every key is taken; when idle only keys that start
    /// Bopomofo input or type Chinese punctuation are.
    pub fn would_handle(&self, key: Key, shift: bool) -> bool {
        if self.is_composing() || self.is_choosing() {
            return true;
        }
        match key {
            Key::Char(' ') => !shift && self.opts.full_width,
            Key::Char('`') if !shift => true, // opens the symbol menu
            Key::Char(c) => {
                (!shift && dachen_key(c).is_some())
                    || (shift && c.is_ascii_alphabetic() && self.opts.mixed_english)
                    || (self.opts.full_width && (symbol_key(c, shift).is_some() || (shift && c.is_ascii_alphabetic())))
                    || (!self.opts.full_width && self.opts.auto_pair && symbol_key(c, shift).is_some_and(|ch| {
                        let mut buf = [0u8; 4];
                        let s = ch.encode_utf8(&mut buf);
                        half_pair_key(ch) && (closer_for(s).is_some() || self.outside_close.as_deref() == Some(s))
                    }))
            }
            _ => false,
        }
    }

    /// Would [`Session::ctrl_key`] consume Ctrl+`c` (with `shift`)?
    pub fn would_handle_ctrl(&self, c: char, shift: bool) -> bool {
        self.opts.chinese_punct && ctrl_punct_for(c, shift).is_some()
    }

    /// Ctrl(+Shift)+key: Chinese punctuation. Returns true if consumed.
    pub fn ctrl_key(&mut self, eng: &mut Engine, c: char, shift: bool) -> bool {
        if !self.would_handle_ctrl(c, shift) {
            return false;
        }
        self.eng_item = None;
        if self.punct_menu.is_some() {
            self.close_punct_menu(eng, None); // keep the previous default
        }
        self.cand_menu = None;
        self.quick = None;
        self.assoc = None;
        self.sel_anchor = None;
        self.symbols = None;
        self.choosing = None;
        let p = ctrl_punct_for(c, shift).unwrap();
        let full_punct = self.opts.full_width || self.opts.half_width_full_punct;
        let conv = |x: &str| if full_punct { x.to_string() } else { to_half(x) };
        if c == '[' || c == ']' {
            // Brackets: put the default in the buffer and offer every other bracket / punctuation.
            let brackets = if c == '[' { OPEN_BRACKETS } else { CLOSE_BRACKETS };
            let mut cands: Vec<String> = Vec::new();
            for x in std::iter::once(&p).chain(brackets.iter()).chain(OTHER_PUNCT.iter()) {
                let x = conv(x);
                if !cands.contains(&x) {
                    cands.push(x);
                }
            }
            if c == ']' && !self.is_composing() && self.outside_close.take().as_deref() == Some(cands[0].as_str()) {
                self.commit.push_str(&cands[0]);
                self.caret_move = 1;
                return true;
            }
            if c == ']'
                && self.pending.is_empty()
                && self.auto_close == Some(self.cursor)
                && matches!(self.items.get(self.cursor), Some(Item::Punct(x)) if *x == cands[0])
            {
                // the matching closing bracket is already there: step over it
                self.auto_close = None;
                self.cursor += 1;
                self.refresh(eng);
                return true;
            }
            self.finalize_pending_or_number(eng);
            self.pins_insert(self.cursor);
            self.items.insert(self.cursor, Item::Punct(cands[0].clone()));
            self.cursor += 1;
            if c == '[' && self.opts.auto_pair {
                if let Some(close) = closer_for(&cands[0]) {
                    self.pins_insert(self.cursor);
                    self.items.insert(self.cursor, Item::Punct(close.to_string()));
                    self.auto_close = Some(self.cursor);
                }
            }
            self.punct_menu = Some(PunctMenu { item: self.cursor - 1, cands, page: 0, sel: 0, english_keys: None, english_split: None });
        } else {
            self.punct(eng, &conv(p));
        }
        self.refresh(eng);
        self.open_assoc_if_due(eng);
        true
    }

    /// Process a key. Returns true if the key was consumed; if false the
    /// application should handle it (any text in [`Session::take_commit`]
    /// must be inserted first).
    pub fn handle_key(&mut self, eng: &mut Engine, key: Key, shift: bool) -> bool {
        // A closing bracket left after the caret is stepped over only by the very next key.
        let outside = self.outside_close.take();
        if matches!(key, Key::Char(_)) && !self.is_composing() && !self.is_choosing() {
            self.outside_close = outside;
        }
        self.caret_move = 0;
        let extends = shift && matches!(key, Key::Left | Key::Right) && self.opts.select_to_word;
        if !extends && key != Key::Enter {
            self.sel_anchor = None;
        }
        let handled = self.handle_key_inner(eng, key, shift);
        if self.is_composing() {
            self.outside_close = None;
        }
        handled
    }

    fn handle_key_inner(&mut self, eng: &mut Engine, key: Key, shift: bool) -> bool {
        if !self.is_composing() {
            self.reconverted = None; // that composition is over
        }
        if self.quick.is_some() {
            if let Some(handled) = self.dispatch_quick(key, shift) {
                self.refresh(eng);
                return handled;
            }
        }
        // Any other key, or a list, means the user has looked at the text: it stays as shown.
        if shift || !matches!(key, Key::Char(_)) || self.is_choosing() {
            self.eng_tail = None;
        }
        let handled = if self.assoc.is_some() {
            self.dispatch_assoc(eng, key, shift)
        } else if self.cand_menu.is_some() {
            self.dispatch_cand_menu(eng, key, shift)
        } else if self.punct_menu.is_some() {
            self.dispatch_punct_menu(eng, key, shift)
        } else if self.symbols.is_some() {
            self.dispatch_symbols(eng, key, shift)
        } else if self.choosing.is_some() {
            self.dispatch_choosing(eng, key, shift)
        } else {
            let handled = self.dispatch_normal(eng, key, shift);
            self.settle_english_tail(eng);
            handled
        };
        self.update_quick();
        self.refresh(eng);
        self.open_assoc_if_due(eng);
        handled
    }

    // ------------------------------------------------------------ quick-text codes

    /// Offer the texts of a quick-text code when the English word being typed is one.
    fn update_quick(&mut self) {
        let word = match self.eng_item.and_then(|i| self.items.get(i).map(|it| (i, it))) {
            Some((i, Item::Eng(t))) if !t.ends_with(' ') => Some((i, t.to_lowercase())),
            _ => None,
        };
        let Some((i, word)) = word else {
            self.quick = None;
            return;
        };
        if self.quick_dismissed.as_deref() == Some(word.as_str()) {
            return;
        }
        self.quick_dismissed = None;
        let cands: Vec<String> = self.quick_codes.iter().filter(|(c, _)| *c == word).map(|(_, t)| t.clone()).collect();
        self.quick = if cands.is_empty() { None } else { Some(QuickMenu { item: i, code: word, cands, sel: 0 }) };
    }

    /// Replace the code with text `row` of the quick-text list.
    fn pick_quick(&mut self, row: usize) {
        let Some(q) = self.quick.take() else { return };
        let Some(text) = q.cands.get(row) else {
            self.quick = Some(q);
            return;
        };
        self.items[q.item] = Item::Punct(text.clone()); // shown and typed as is
        self.eng_item = None;
        self.cursor = q.item + 1;
    }

    /// Keys while the quick-text list is open: a select key, Enter or a click picks a text;
    /// Up/Down move; Esc keeps the typed code. Anything else goes on (`None`).
    fn dispatch_quick(&mut self, key: Key, shift: bool) -> Option<bool> {
        let (n, sel) = {
            let q = self.quick.as_ref().unwrap();
            (q.cands.len().min(self.per_page()), q.sel)
        };
        let active_keys = &self.opts.select_keys[..n.min(self.opts.select_keys.len())];
        match key {
            Key::Char(c) if !shift && active_keys.contains(&c) => {
                let k = active_keys.iter().position(|&x| x == c).unwrap();
                self.pick_quick(k);
                Some(true)
            }
            Key::Enter => {
                self.pick_quick(sel);
                Some(true)
            }
            Key::Down => {
                self.quick.as_mut().unwrap().sel = (sel + 1) % n;
                Some(true)
            }
            Key::Up => {
                self.quick.as_mut().unwrap().sel = (sel + n - 1) % n;
                Some(true)
            }
            Key::Esc => {
                self.quick_dismissed = self.quick.take().map(|q| q.code);
                Some(true)
            }
            _ => {
                self.quick = None;
                None
            }
        }
    }

    // ------------------------------------------------------- associated phrases

    /// After a commit (buffer now empty), list the words that usually follow the preceding text.
    fn open_assoc_if_due(&mut self, eng: &Engine) {
        let Some(word) = self.assoc_from.take() else { return };
        if !self.opts.assoc || self.is_composing() || self.is_choosing() {
            return;
        }
        let lw = (!word.is_empty()).then_some(word.as_str());
        let cands = eng.associations_in_context(lw, &self.history, self.per_page() * 3);
        if !cands.is_empty() {
            self.assoc = Some(Assoc { cands, page: 0 });
        }
    }

    fn pick_assoc(&mut self, eng: &mut Engine, idx: usize) {
        let Some(a) = self.assoc.take() else { return };
        let Some(text) = a.cands.get(idx) else { return };
        eng.record_pick(text);
        let typed = self.shown(text);
        self.commit.push_str(&typed);
        self.append_history(eng, &typed);
        self.assoc_from = Some(text.clone()); // and offer what follows it
    }

    /// Keys while associated phrases are shown: Shift+select key picks one, PageUp/PageDown
    /// page, Esc closes; anything else closes the list and is handled normally.
    fn dispatch_assoc(&mut self, eng: &mut Engine, key: Key, shift: bool) -> bool {
        let pp = self.per_page();
        let (page, len) = {
            let a = self.assoc.as_ref().unwrap();
            (a.page, a.cands.len())
        };
        let on_page = pp.min(len.saturating_sub(page * pp));
        let active_keys = &self.opts.select_keys[..on_page.min(self.opts.select_keys.len())];
        match key {
            Key::Char(c) if shift && active_keys.contains(&c.to_ascii_lowercase()) => {
                let k = active_keys.iter().position(|&x| x == c.to_ascii_lowercase()).unwrap();
                self.pick_assoc(eng, page * pp + k);
                self.assoc = None;
                true
            }
            Key::PageDown | Key::PageUp => {
                self.turn_page(eng, if key == Key::PageDown { 1 } else { -1 });
                true
            }
            Key::Esc => {
                self.assoc = None;
                true
            }
            _ => {
                self.assoc = None;
                self.dispatch_normal(eng, key, shift)
            }
        }
    }

    // ------------------------------------------------------------ normal mode

    fn dispatch_normal(&mut self, eng: &mut Engine, key: Key, shift: bool) -> bool {
        if let Some(handled) = self.dispatch_english(eng, key, shift) {
            return handled;
        }
        let composing = self.is_composing();
        match key {
            Key::Char(' ') if shift => false,
            Key::Char(' ') => {
                if !composing {
                    // Full-width mode: Space types the full-width space (U+3000), like the
                    // full-width punctuation; half-width leaves it to the application.
                    if self.opts.full_width {
                        self.commit.push('\u{3000}');
                        return true;
                    }
                    return false;
                }
                if self.opts.toneless {
                    self.space_toneless(eng);
                    return true;
                }
                if self.pending.is_empty() {
                    self.insert_space();
                } else if self.opts.numbers
                    && is_digits(&self.pending)
                    && ((self.opts.numbers_first
                        && !self.digits_form_word_with_prev(eng, &format!("{} ", self.pending)))
                        || !real_syllable(eng, &format!("{} ", self.pending)))
                {
                    // e.g. '1' + Space (ㄅ alone is not a syllable -> 1), or standalone '10' + Space
                    // when `numbers_first` is enabled -> 10 (no trailing space added for numbers).
                    let t = std::mem::take(&mut self.pending);
                    self.to_number(t);
                    self.eng_item = None;
                } else if self.opts.mixed_english
                    && eng.mixed_pref(&self.pending) != Some(false)
                    && (looks_english(eng, &self.pending, true)
                        || (self.pending.chars().all(|c| c.is_ascii_alphabetic())
                            && ((!real_syllable(eng, &format!("{} ", self.pending))
                                && (self.pending.len() == 1
                                    || crate::english::is_short_candidate(&self.pending)
                                    || eng.mixed_pref(&self.pending) == Some(true)))
                                || (self.after_english_space()
                                    && (crate::english::is_common_word(&self.pending, 6)
                                        || eng.mixed_pref(&self.pending) == Some(true))))))
                {
                    // e.g. 'e' + Space, 'so' + Space, or D2 continuous English ('sign up ', 'oh no ', 'hello i ')
                    let t = std::mem::take(&mut self.pending);
                    self.to_english(t + " ");
                    self.eng_item = None;
                } else {
                    self.type_key(eng, ' ');
                }
                true
            }
            Key::Char('`') if !shift => {
                self.finalize_pending_or_number(eng);
                self.symbols = Some(SymbolMenu::default());
                true
            }
            Key::Char(c) => {
                if !shift && dachen_key(c).is_some() {
                    if self.opts.toneless {
                        self.type_key_toneless(eng, c);
                    } else {
                        self.type_key(eng, c);
                    }
                    return true;
                }
                // Shift+letter starts an English word (capitalised), also when idle, so `MacBook` /
                // `T恤` can be typed directly without switching.
                if shift && c.is_ascii_alphabetic() && self.opts.mixed_english {
                    let mut word = if self.opts.toneless {
                        self.pending.clear();
                        String::new()
                    } else {
                        std::mem::take(&mut self.pending)
                    };
                    word.push(c.to_ascii_uppercase());
                    self.to_english(word);
                    return true;
                }
                // Symbol keys and Shift+letters follow the full/half-width mode: in full-width
                // mode all of them are typed full-width by us; in half-width mode they are left
                // to the application (except auto-paired half-width brackets/quotes).
                if self.opts.full_width {
                    if let Some(ch) = symbol_key(c, shift) {
                        self.punct(eng, &to_full(ch).to_string());
                        return true;
                    }
                    if shift && c.is_ascii_alphabetic() {
                        if composing {
                            self.commit_all(eng);
                        }
                        self.commit.push(to_full(c.to_ascii_uppercase()));
                        return true;
                    }
                } else if self.opts.auto_pair {
                    // Half-width brackets and quotes are paired too: () [] {} "" ''.
                    // ' right after English letters is an apostrophe (don't): not paired.
                    let apostrophe = |ch: char| {
                        ch == '\''
                            && (!self.pending.is_empty()
                                || matches!(self.cursor.checked_sub(1).and_then(|i| self.items.get(i)), Some(Item::Eng(_))))
                    };
                    if let Some(ch) = symbol_key(c, shift).filter(|&ch| half_pair_key(ch) && !apostrophe(ch)) {
                        let p = ch.to_string();
                        let steps_over = self.pending.is_empty()
                            && self.auto_close == Some(self.cursor)
                            && matches!(self.items.get(self.cursor), Some(Item::Punct(x)) if *x == p);
                        let steps_outside = !composing && self.outside_close.as_deref() == Some(p.as_str());
                        if closer_for(&p).is_some() || steps_over || steps_outside || composing {
                            self.punct(eng, &p);
                            return true;
                        }
                    }
                }
                if composing {
                    // Any other symbol key joins the composition, like Ctrl+punctuation.
                    if let Some(ch) = symbol_key(c, shift) {
                        if ch == '\'' {
                            // an apostrophe: not paired
                            self.finalize_pending_or_number(eng);
                            self.pins_insert(self.cursor);
                            self.items.insert(self.cursor, Item::Punct("'".to_string()));
                            self.cursor += 1;
                        } else {
                            self.punct(eng, &ch.to_string());
                        }
                        return true;
                    }
                    self.commit_all(eng);
                }
                false
            }
            _ if !composing => false,
            Key::Enter => {
                if let Some(line) = self.selection_word(eng) {
                    self.notice = Some(format!("已加入自訂詞彙：{}", line.split('\t').next().unwrap_or("")));
                    self.new_user_word = Some(line);
                }
                self.sel_anchor = None;
                self.commit_all_ex(eng, true);
                true
            }
            Key::Esc => {
                let original = self.reconverted.take();
                self.reset();
                if let Some(text) = original {
                    self.commit.push_str(&text); // cancelling a reconversion keeps the text as it was
                }
                true
            }
            Key::Backspace => {
                if !self.pending.is_empty() {
                    self.pending.pop();
                } else if self.cursor > 0 {
                    if matches!(self.items.get(self.cursor - 1), Some(Item::Sym(_))) {
                        let at_run_end = !matches!(self.items.get(self.cursor), Some(Item::Sym(_)));
                        if at_run_end {
                            // At the end of a toneless run: strip attached tone first, else pop 1 key.
                            let mut stripped = false;
                            if let Some(Item::Sym(s)) = self.items.get_mut(self.cursor - 1) {
                                if sym_has_suffix_tone(s) {
                                    s.pop();
                                    stripped = true;
                                }
                            }
                            if stripped {
                                let pos = self.cursor - 1;
                                self.pins.retain(|p| p.end <= pos || pos < p.start);
                            } else {
                                self.items.remove(self.cursor - 1);
                                self.pins_remove(self.cursor - 1);
                                self.cursor -= 1;
                            }
                        } else {
                            // Inside a toneless run: delete the whole preceding decoded syllable.
                            let prev = self.prev_char_stop(self.cursor);
                            let count = self.cursor.saturating_sub(prev).max(1);
                            for _ in 0..count {
                                self.items.remove(prev);
                                self.pins_remove(prev);
                            }
                            self.cursor = prev;
                        }
                        return true;
                    }
                    if let Some(Item::Eng(t)) = self.items.get_mut(self.cursor - 1) {
                        // One character at a time, and typing goes on in the word.
                        t.pop();
                        self.raw_keys.retain(|r| !(r.0 < self.cursor && self.cursor <= r.1));
                        if !t.is_empty() {
                            self.eng_item = Some(self.cursor - 1);
                            return true;
                        }
                    }
                    // an empty auto-paired 「」: both go
                    let empty_pair = self.auto_close == Some(self.cursor)
                        && matches!(self.items.get(self.cursor - 1), Some(Item::Punct(o)) if closer_for(o).is_some());
                    if empty_pair {
                        self.items.remove(self.cursor);
                        self.pins_remove(self.cursor);
                    }
                    self.items.remove(self.cursor - 1);
                    self.pins_remove(self.cursor - 1);
                    self.cursor -= 1;
                }
                true
            }
            Key::Delete => {
                if self.pending.is_empty() && self.cursor < self.items.len() {
                    if matches!(self.items.get(self.cursor), Some(Item::Sym(_))) {
                        let next = self.next_char_stop(self.cursor);
                        let count = next.saturating_sub(self.cursor).max(1);
                        for _ in 0..count {
                            self.items.remove(self.cursor);
                            self.pins_remove(self.cursor);
                        }
                    } else {
                        if let Some(Item::Eng(t)) = self.items.get_mut(self.cursor) {
                            t.remove(0);
                            self.raw_keys.retain(|r| !(r.0 <= self.cursor && self.cursor < r.1));
                            if !t.is_empty() {
                                return true;
                            }
                        }
                        self.items.remove(self.cursor);
                        self.pins_remove(self.cursor);
                    }
                }
                true
            }
            Key::Left | Key::Right if shift && self.opts.select_to_word => {
                // Selecting: the anchor stays where the selection started.
                self.finalize_pending_or_number(eng);
                if self.sel_anchor.is_none() {
                    self.sel_anchor = Some(self.cursor);
                }
                self.cursor = if key == Key::Left { self.prev_char_stop(self.cursor) } else { self.next_char_stop(self.cursor) };
                true
            }
            Key::Left => {
                self.finalize_pending_or_number(eng);
                self.cursor = self.prev_char_stop(self.cursor);
                true
            }
            Key::Right => {
                self.finalize_pending_or_number(eng);
                self.cursor = self.next_char_stop(self.cursor);
                true
            }
            Key::Home => {
                self.finalize_pending_or_number(eng);
                self.cursor = 0;
                true
            }
            Key::End => {
                self.finalize_pending_or_number(eng);
                self.cursor = self.items.len();
                true
            }
            Key::Down => {
                self.open_choosing(eng);
                true
            }
            Key::Up => {
                self.commit_as_bopomofo();
                true
            }
            Key::PageUp | Key::PageDown | Key::Tab => true,
        }
    }

    /// A space in the width of the mode, kept in the composition like punctuation.
    fn insert_space(&mut self) {
        self.eng_item = None;
        self.pins_insert(self.cursor);
        self.items.insert(self.cursor, Item::Punct(if self.opts.full_width { "\u{3000}" } else { " " }.to_string()));
        self.cursor += 1;
    }

    /// Space while a list is open: the list was closed (nothing picked); type the space. With nothing
    /// composed it is committed by us, as the key was already claimed from the application.
    fn space_after_list(&mut self) -> bool {
        if self.is_composing() {
            self.insert_space();
        } else {
            self.commit.push(if self.opts.full_width { '\u{3000}' } else { ' ' });
        }
        true
    }

    fn type_key(&mut self, eng: &Engine, c: char) {
        if self.pending.is_empty() && c == ' ' {
            return; // stray space with nothing to attach to
        }
        if self.items.len() >= self.opts.max_items {
            return;
        }
        if self.pending.is_empty() && matches!(c, '3' | '4' | '6') {
            if self.opts.numbers {
                // A tone key with no Bopomofo before it types the digit (starts a number, or
                // merges with a lone preceding pure-digit syllable such as 104 + 3 -> 1043).
                self.to_number(c.to_string());
            }
            return; // otherwise a stray tone with nothing to attach to
        }
        // An area code that is also a character (04 = 按), then a hyphen: 04-2222-3333.
        if self.opts.numbers && self.pending == "-" && c.is_ascii_digit() {
            let alone = |i: usize| i == 0 || !matches!(self.items[i - 1], Item::Syl(_) | Item::Sym(_));
            if let Some(i) = self.cursor.checked_sub(1).filter(|&i| alone(i) && !self.pins.iter().any(|p| p.start <= i && i < p.end)) {
                if let Item::Syl(k) = &self.items[i] {
                    if matches!(k.as_str(), "03" | "04" | "06") {
                        self.items[i] = Item::Eng(format!("{k}-{c}"));
                        self.pending.clear();
                        self.eng_item = Some(i);
                        return;
                    }
                }
            }
        }
        let mut test = self.pending.clone();
        test.push(c);
        let prefix_light_done = self.pending.starts_with('7')
            && self.pending.len() >= 2
            && !is_digits(&test)
            && parse_stream(&keys_to_bopomofo(&test), 0).len() >= 2
            && real_syllable(eng, &self.pending);
        let non_syl_number = self.opts.numbers && is_non_syllable_number(eng, &test);
        if !prefix_light_done
            && !is_terminator(c)
            && c != '7'
            && (non_syl_number || (self.opts.mixed_english && looks_english(eng, &test, false)))
        {
            if self.opts.numbers && is_number_word(&test) {
                self.to_number(test); // 2025, 100, 1.5, 1,000, 10424: number that cannot be one syllable
            } else {
                self.to_english(test);
            }
            return;
        }
        if self.opts.numbers
            && matches!(c, '3' | '4' | '6' | '7')
            && is_number_word(&self.pending)
            && (self.pending.starts_with('7') || !real_syllable(eng, &test))
        {
            self.to_number(test); // 13, 24, 2.6, 753, 784: digits/decimal + tone that make no valid syllable
            return;
        }
        if self.opts.numbers && is_terminator(c) && self.seven_before_measure(eng, c) {
            return;
        }
        if (is_terminator(c) || (c == '7' && !self.pending.is_empty()))
            && (self.join_reordered(eng, c) || self.join_duplicate(eng, c))
        {
            return;
        }
        if parse_stream(&keys_to_bopomofo(&test), 0).len() >= 2 {
            // `c` cannot extend the current syllable: it starts a new one.
            self.finalize_pending();
            self.pending = c.to_string();
        } else {
            self.pending = test;
        }
        if is_terminator(c) || (c == '7' && self.pending.len() > 1) {
            self.number_before_measure(eng);
            self.finalize_pending();
        }
    }

    /// `7` before a syllable is the light-tone mark (7a8 = ˙ㄇㄚ), but when the syllable gets a tone of
    /// its own (`7ek` + 4), or Space and there is no such light-tone syllable (`7wu0` + Space), and it
    /// is a measure word, the 7 is a number: 7個, 7天.
    fn seven_before_measure(&mut self, eng: &Engine, c: char) -> bool {
        let Some(body) = self.pending.strip_prefix('7').filter(|b| !b.is_empty()) else { return false };
        let keys = format!("{body}{c}");
        if (c == ' ' && real_syllable(eng, &self.pending)) || !real_syllable(eng, &keys) || !eng.starts_measure_word(item_syllable(&keys)) {
            return false;
        }
        self.pending.clear();
        self.to_number("7".to_string());
        self.eng_item = None;
        self.pending = keys;
        self.finalize_pending();
        true
    }

    /// The pending keys are a finished syllable: when it is a measure word right after a syllable
    /// typed with digit keys and no tone, those digits are a number (`10` + `ek4` = 10個). Only with
    /// mixed English off; with it on, see [`number_measure_split`].
    fn number_before_measure(&mut self, eng: &Engine) {
        let Some(prev) = self.cursor.checked_sub(1).filter(|_| self.opts.numbers) else { return };
        let Some(Item::Syl(k)) = self.items.get(prev) else { return };
        if !is_digits(k) || k.ends_with(|c| is_terminator(c) || c == '7') || self.pins.iter().any(|p| p.start <= prev && prev < p.end) {
            return;
        }
        let pref = eng.mixed_pref(&reread_pref_key(k, &self.pending));
        if pref != Some(false)
            && real_syllable(eng, &self.pending)
            && (pref == Some(true) || eng.starts_measure_word(item_syllable(&self.pending)))
        {
            self.items[prev] = Item::Eng(k.clone());
        }
    }

    /// Under `numbers_first`, return true when first-tone digit keys (`digits_space`, e.g. `"10 "`)
    /// merge with preceding Chinese syllables at `self.cursor` into a multi-character word
    /// (e.g. 上班 `g;410 `, 一般 `u 10 `, 買單 `a9320 `). Standalone digits or digits after Chinese
    /// that do not form a multi-character word (e.g. 第 `10 `, 共 `20 `, 有 `5 `) return false.
    fn digits_form_word_with_prev(&self, eng: &Engine, digits_space: &str) -> bool {
        if self.cursor == 0 || !matches!(self.items.get(self.cursor - 1), Some(Item::Syl(_))) {
            return false;
        }
        if !real_syllable(eng, digits_space) {
            return false;
        }
        let (mut syls, after_number, ctx) = self.syl_run_context(self.cursor);
        if syls.is_empty() {
            return false;
        }
        let prev_len = syls.len();
        syls.push(item_syllable(digits_space));
        let run_start = self.cursor - prev_len;
        let pins: Vec<(usize, usize, String)> = self
            .pins
            .iter()
            .filter(|p| p.start >= run_start && p.end <= self.cursor)
            .map(|p| (p.start - run_start, p.end - run_start, p.text.clone()))
            .collect();
        eng.convert_best_in_context(&syls, &pins, after_number, &ctx)
            .and_then(|c| c.segments.into_iter().last())
            .is_some_and(|seg| !seg.unk && seg.end == syls.len() && seg.end - seg.start >= 2)
    }

    /// Return `(start, digits)` if the items immediately before `self.cursor` form an unpinned,
    /// untoned pure-digit `Item::Sym` run (regardless of whether Chinese symbols precede it).
    fn trailing_untoned_digit_syms(&self) -> Option<(usize, String)> {
        if self.cursor == 0 || !self.pending.is_empty() {
            return None;
        }
        let mut s = self.cursor;
        while s > 0 {
            match self.items.get(s - 1) {
                Some(Item::Sym(k)) if sym_is_digit_untoned(k) => s -= 1,
                _ => break,
            }
        }
        if s == self.cursor {
            return None;
        }
        if self.pins.iter().any(|p| p.start < self.cursor && s < p.end) {
            return None;
        }
        let digits: String = self.items[s..self.cursor]
            .iter()
            .filter_map(|it| match it {
                Item::Sym(k) => sym_digit_str(k),
                _ => None,
            })
            .collect();
        (!digits.is_empty()).then_some((s, digits))
    }

    /// Return `(start, digits)` if the items immediately before `self.cursor` form an unpinned,
    /// untoned pure-digit `Item::Sym` run not preceded by any Chinese syllable/symbol.
    fn pure_digit_sym_run(&self) -> Option<(usize, String)> {
        let (s, digits) = self.trailing_untoned_digit_syms()?;
        if s > 0 && matches!(self.items.get(s - 1), Some(Item::Sym(_) | Item::Syl(_))) {
            return None; // digits inside a Chinese run (e.g. 上班 g;10) stay Bopomofo
        }
        Some((s, digits))
    }

    /// Return `(start, number)` if the items immediately before `self.cursor` form an unpinned,
    /// standalone untoned digit/decimal/comma `Item::Sym` run (e.g. `2.` before `5` -> `2.5`).
    fn pure_number_sym_run(&self) -> Option<(usize, String)> {
        if self.cursor == 0 || !self.pending.is_empty() {
            return None;
        }
        let mut s = self.cursor;
        while s > 0 {
            match self.items.get(s - 1) {
                Some(Item::Sym(k))
                    if (k.len() == 1 && k.chars().all(|ch| ch.is_ascii_digit() || ch == '.' || ch == ','))
                        || sym_digit_str(k).is_some() =>
                {
                    s -= 1;
                }
                _ => break,
            }
        }
        if s == self.cursor {
            return None;
        }
        if s > 0 && matches!(self.items.get(s - 1), Some(Item::Sym(_) | Item::Syl(_))) {
            return None;
        }
        if self.pins.iter().any(|p| p.start < self.cursor && s < p.end) {
            return None;
        }
        let text: String = self.items[s..self.cursor]
            .iter()
            .filter_map(|it| match it {
                Item::Sym(k) => Some(k.as_str()),
                _ => None,
            })
            .collect();
        is_number_word(&text).then_some((s, text))
    }

    /// The untoned punctuation keys before the cursor when they stand alone (`.` + Enter in toneless
    /// mode): where they start and the marks themselves.
    fn literal_punct_sym_run(&self) -> Option<(usize, String)> {
        let mut s = self.cursor;
        let mut text = String::new();
        while let Some(Item::Sym(k)) = s.checked_sub(1).and_then(|i| self.items.get(i)) {
            if !k.chars().all(is_punct_key) {
                return None; // part of a longer Chinese run
            }
            text.insert_str(0, k);
            s -= 1;
        }
        let joined = s > 0 && matches!(self.items.get(s - 1), Some(Item::Syl(_)))
            || matches!(self.items.get(self.cursor), Some(Item::Sym(_)))
            || self.pins.iter().any(|p| p.start < self.cursor && s < p.end);
        (!text.is_empty() && !joined).then_some((s, text))
    }

    /// Under `numbers_first` in toneless mode, return true when the trailing untoned digit symbols
    /// `digit_start..self.cursor` merge with preceding Chinese `Item::Sym` items into a
    /// multi-character word once locked with first-tone Space (e.g. 上班 `g;410 `).
    fn digit_syms_form_word_with_prev(&self, eng: &Engine, digit_start: usize, digits: &str) -> bool {
        if !real_syllable(eng, &format!("{digits} ")) {
            return false;
        }
        let mut run_start = digit_start;
        while run_start > 0 && matches!(self.items.get(run_start - 1), Some(Item::Sym(_))) {
            run_start -= 1;
        }
        if run_start == digit_start {
            return false;
        }
        if digit_start - run_start > SYM_PIECES.whole {
            run_start = digit_start - SYM_PIECES.window;
        }
        let mut tokens = Vec::with_capacity(self.cursor - run_start);
        for i in run_start..self.cursor {
            let Some(Item::Sym(k)) = self.items.get(i) else { return false };
            let key = if i + 1 == self.cursor { format!("{k} ") } else { k.clone() };
            let Some(tok) = sym_to_token(&key) else { return false };
            tokens.push(tok);
        }
        let pins: Vec<(usize, usize, String)> = self
            .pins
            .iter()
            .filter(|p| p.start >= run_start && p.end <= self.cursor)
            .map(|p| (p.start - run_start, p.end - run_start, p.text.clone()))
            .collect();
        let after_number = self.opts.numbers
            && run_start.checked_sub(1).and_then(|j| self.items.get(j)).is_some_and(item_is_number);
        let ctx = if run_start == 0 { self.context.clone() } else { crate::engine::Context::bos() };
        let local_digit_start = digit_start - run_start;
        eng.convert_stream_best_in_context(&tokens, &pins, after_number, &ctx)
            .and_then(|c| c.segments.into_iter().last())
            .is_some_and(|seg| !seg.unk && seg.end == tokens.len() && seg.start < local_digit_start && seg.syls.len() >= 2)
    }

    /// Collapse `start..self.cursor` of `Item::Sym` into a number `Item::Eng(text)`.
    fn collapse_syms_to_number(&mut self, start: usize, text: String) {
        let count = self.cursor.saturating_sub(start);
        for _ in 0..count {
            self.items.remove(start);
            self.pins_remove(start);
        }
        self.cursor = start;
        self.to_number(text);
    }

    /// Space key in toneless mode: locks first tone (and syllable boundary) when preceded by an
    /// untoned `Item::Sym`; otherwise types a space.
    fn space_toneless(&mut self, eng: &mut Engine) {
        if !self.pending.is_empty() {
            // Standalone prefix '7' + Space with numbers enabled -> number "7".
            if self.opts.numbers && self.pending == "7" {
                self.pending.clear();
                self.to_number("7".to_string());
                self.eng_item = None;
            }
            return;
        }
        if self.cursor > 0 && matches!(self.items.get(self.cursor - 1), Some(Item::Sym(s)) if !sym_has_suffix_tone(s)) {
            if self.opts.numbers {
                if let Some((start, digits)) = self.pure_digit_sym_run() {
                    if self.opts.numbers_first || !real_syllable(eng, &format!("{digits} ")) {
                        self.collapse_syms_to_number(start, digits);
                        self.eng_item = None;
                        return;
                    }
                } else if self.opts.numbers_first {
                    if let Some((start, digits)) = self.trailing_untoned_digit_syms() {
                        if !self.digit_syms_form_word_with_prev(eng, start, &digits) {
                            self.collapse_syms_to_number(start, digits);
                            self.eng_item = None;
                            return;
                        }
                    }
                }
            }
            let pos = self.cursor - 1;
            if self.pins.iter().any(|p| p.start <= pos && pos < p.end) {
                // Already pinned: Space types a space rather than mutating the pinned reading.
                self.insert_space();
                return;
            }
            if let Some(Item::Sym(s)) = self.items.get_mut(pos) {
                s.push(' ');
            }
        } else {
            self.insert_space();
        }
    }

    /// Handle a Dachen Bopomofo key in toneless mode (`self.opts.toneless == true`).
    fn type_key_toneless(&mut self, eng: &Engine, c: char) {
        if c == ' ' {
            return; // handled by space_toneless
        }
        if self.items.len() >= self.opts.max_items * 3 {
            return;
        }
        if matches!(c, '3' | '4' | '6' | '7') {
            let after_untoned_sym = self.cursor > 0
                && self.pending.is_empty()
                && matches!(self.items.get(self.cursor - 1), Some(Item::Sym(s)) if !sym_has_suffix_tone(s));
            if after_untoned_sym {
                if self.opts.numbers {
                    if let Some((start, num)) = self.pure_number_sym_run() {
                        let test = format!("{num}{c}");
                        if !real_syllable(eng, &test) {
                            self.collapse_syms_to_number(start, test);
                            return;
                        }
                    }
                    // Also handle `7` + digit + tone (e.g. 753, 784) when invalid syllable.
                    if self.cursor > 0 {
                        if let Some(Item::Sym(prev)) = self.items.get(self.cursor - 1) {
                            if prev.starts_with('7') && prev[1..].chars().all(|x| x.is_ascii_digit()) {
                                let after_zh = self.cursor >= 2
                                    && matches!(self.items.get(self.cursor - 2), Some(Item::Sym(_) | Item::Syl(_)));
                                if !after_zh {
                                    let test = format!("{prev}{c}");
                                    self.collapse_syms_to_number(self.cursor - 1, test);
                                    return;
                                }
                            }
                        }
                    }
                }
                let pos = self.cursor - 1;
                self.pins.retain(|p| p.end <= pos || pos < p.start);
                if let Some(Item::Sym(s)) = self.items.get_mut(pos) {
                    s.push(c);
                }
                return;
            }
            if !self.pending.is_empty() && self.opts.numbers && is_digits(&self.pending) {
                let mut num = std::mem::take(&mut self.pending);
                num.push(c);
                self.to_number(num);
                return;
            }
            if c == '7' {
                if self.pending.is_empty() {
                    self.pending.push('7');
                }
                return;
            }
            if self.opts.numbers {
                self.to_number(c.to_string());
            }
            return;
        }

        // Pure-digit / decimal / grouped number run at the start of input (e.g. `2025`, `100`,
        // `1.5`, `2.5`, `1,000`): becomes a number when it can no longer be a single valid
        // syllable or prefix (protecting valid syllables `2.` = 都 and `5.` = 周).
        if self.opts.numbers && (c.is_ascii_digit() || matches!(c, '.' | ',')) && self.pending.is_empty() {
            if let Some((start, num)) = self.pure_number_sym_run() {
                let test = format!("{num}{c}");
                if is_non_syllable_number(eng, &test) {
                    self.collapse_syms_to_number(start, test);
                    return;
                }
            }
        }

        let mut key = std::mem::take(&mut self.pending);
        key.push(c);
        self.pins_insert(self.cursor);
        self.items.insert(self.cursor, Item::Sym(key));
        self.cursor += 1;
    }

    /// Tone key `c` ending pending keys that are no syllable with that tone, right after a
    /// syllable typed without a tone: if the two are the keys of one syllable typed out of order
    /// (ㄧ + ㄋˇ for ㄋㄧˇ), make them that syllable. Happens with mixed English off (with it on,
    /// such keys became an English word and are handled there).
    fn join_reordered(&mut self, eng: &Engine, c: char) -> bool {
        if self.pending.is_empty() || self.cursor == 0 || real_syllable(eng, &format!("{}{c}", self.pending)) {
            return false;
        }
        let Some(Item::Syl(prev)) = self.items.get(self.cursor - 1) else { return false };
        if prev.ends_with(|k| is_terminator(k) || k == '7') {
            return false; // the syllable before has its tone
        }
        let Some(keys) = reordered_syllable_keys(&format!("{prev}{}", self.pending)) else { return false };
        let keys = format!("{keys}{c}");
        if !real_syllable(eng, &keys) {
            return false;
        }
        self.items[self.cursor - 1] = Item::Syl(keys);
        self.pending.clear();
        true
    }

    /// Collect the contiguous `Item::Syl` prefix ending at `end`, along with `after_number` and
    /// `Context` matching [`Session::render`].
    fn syl_run_context(&self, end: usize) -> (Vec<Syllable>, bool, crate::engine::Context) {
        let mut start = end;
        while start > 0 && matches!(self.items.get(start - 1), Some(Item::Syl(_))) {
            start -= 1;
        }
        // The end of a long run is enough to judge what follows it.
        if end - start > SYL_PIECES.whole {
            start = end - SYL_PIECES.window;
        }
        let prefix: Vec<Syllable> = self.items[start..end]
            .iter()
            .filter_map(|it| match it {
                Item::Syl(k) => Some(item_syllable(k)),
                _ => None,
            })
            .collect();
        let after_number = self.opts.numbers
            && start.checked_sub(1).and_then(|j| self.items.get(j)).is_some_and(item_is_number);
        let ctx = if start == 0 { self.context.clone() } else { crate::engine::Context::bos() };
        (prefix, after_number, ctx)
    }

    /// Collapse an accidental duplicate key spanning un-toned `Item::Syl` item(s) immediately
    /// before `self.cursor` and `self.pending` when `c` completes the syllable (e.g. with
    /// `mixed_english` off: `Item::Syl("j") + "ji3"` -> `Item::Syl("ji3")`, `Item::Syl("su") + "u3"`
    /// -> `Item::Syl("su3")`), arbitrated by whole-sentence LM scoring.
    fn join_duplicate(&mut self, eng: &Engine, c: char) -> bool {
        if self.pending.is_empty() || self.cursor == 0 {
            return false;
        }
        let Some(first_cur) = self.pending.chars().next() else { return false };
        let mut merge_start = self.cursor;
        let mut keep_syls: Vec<Syllable> = Vec::new();
        while merge_start > 0 {
            let idx = merge_start - 1;
            if self.pins.iter().any(|p| p.start <= idx && idx < p.end) {
                break;
            }
            let Some(Item::Syl(prev)) = self.items.get(idx) else { break };
            if prev.ends_with(|k| is_terminator(k) || k == '7') {
                break;
            }
            if !prev.ends_with(first_cur) {
                break;
            }
            keep_syls.push(item_syllable(prev));
            merge_start = idx;
            // A multi-key prefix like "su" in ("su", "u3") can only be the first un-toned item.
            if prev.chars().count() > 1 {
                break;
            }
        }
        if merge_start == self.cursor {
            return false;
        }
        keep_syls.reverse();
        let cur_whole = format!("{}{c}", self.pending);
        let cur_syls = parse_stream(&keys_to_bopomofo(&cur_whole), 0);
        if cur_syls.len() != 1 {
            return false;
        }
        keep_syls.push(cur_syls[0]);

        let merged = match self.items.get(merge_start) {
            Some(Item::Syl(head)) if head.chars().count() > 1 => {
                // e.g. head = "su", pending = "u" -> "su" + c
                let tail = &self.pending[first_cur.len_utf8()..];
                format!("{head}{tail}{c}")
            }
            _ => cur_whole,
        };
        if !real_syllable(eng, &merged) {
            return false;
        }
        let del_syl = item_syllable(&merged);
        let (prefix_syls, after_number, ctx) = self.syl_run_context(merge_start);
        if !eng.prefer_collapsed(&prefix_syls, &keep_syls, &[del_syl], after_number, &ctx) {
            return false;
        }
        let remove_count = self.cursor - merge_start;
        for _ in 0..remove_count {
            self.items.remove(merge_start);
            self.pins_remove(merge_start);
        }
        self.pins_insert(merge_start);
        self.items.insert(merge_start, Item::Syl(merged));
        self.cursor = merge_start + 1;
        self.pending.clear();
        true
    }

    /// Resolve duplicate Bopomofo keystrokes inside an active `Item::Eng(word)` when terminated by
    /// tone key or Space `c` (e.g. `jji3` -> `ji3`, `uu.3` -> `u.3`, `hellojji3` -> `hello我`),
    /// arbitrated by whole-sentence LM scoring.
    fn resolve_duplicate_keys(&self, eng: &Engine, i: usize, word: &str, c: char, on_tone_key: bool) -> Option<DuplicateResolution> {
        let known_en = if on_tone_key {
            eng.is_common_english(word, 2)
        } else {
            eng.is_known_english(word)
        };
        if word.len() < 2
            || is_number_word(word)
            || word.chars().any(|ch| ch.is_ascii_uppercase())
            || !is_bopomofo_keys(word)
            || known_en
            || eng.is_english_plus_digits(word)
            || eng.mixed_pref(word) == Some(true)
        {
            return None;
        }

        // Case 1: Strong English prefix + duplicate-key Chinese suffix (e.g. `hellojji3` -> `hello我`).
        let mut best_split: Option<(usize, String)> = None;
        for (at, _) in word.char_indices().rev() {
            if at < 2 || !is_strong_english_prefix(eng, &word[..at]) {
                continue;
            }
            let suffix = &word[at..];
            let Some(collapsed_suf) = collapse_consecutive_dups(suffix) else { continue };
            if !on_tone_key && collapsed_suf.len() < 2 {
                continue;
            }
            let cand_keys = format!("{collapsed_suf}{c}");
            if !real_syllable(eng, &cand_keys) {
                continue;
            }
            let keep_syls = parse_stream(&keys_to_bopomofo(&format!("{suffix}{c}")), 0);
            let del_syl = item_syllable(&cand_keys);
            if eng.prefer_collapsed(&[], &keep_syls, &[del_syl], false, &crate::engine::Context::bos()) {
                best_split = Some((at, cand_keys));
                break;
            }
        }
        if let Some((at, keys)) = best_split {
            return Some(DuplicateResolution::Split(at, keys));
        }

        // Case 2: Whole `word` contains consecutive duplicate Bopomofo key(s).
        let has_non_alpha = word.bytes().any(|b| !b.is_ascii_alphabetic());
        let user_prefers_zh = eng.mixed_pref(word) == Some(false);
        if !on_tone_key {
            if !user_prefers_zh && !has_non_alpha && crate::english::looks_like_english_oov(word) {
                return None;
            }
            // Protect `72` + `2k ` (number + Chinese) from collapsing digits on Space.
            if word.chars().take_while(|ch| ch.is_ascii_digit()).count() >= 2 {
                return None;
            }
        }

        let collapsed_word = collapse_consecutive_dups(word)?;
        let del_whole = format!("{collapsed_word}{c}");
        let del_syls = parse_stream(&keys_to_bopomofo(&del_whole), 0);
        if del_syls.is_empty() || del_syls.len() > 6 || !del_syls.iter().all(|&s| eng.is_valid_syllable(s)) {
            return None;
        }
        let del_parts = split_syllable_keys(&del_whole);
        if del_parts.len() != del_syls.len() || !del_parts.last().is_some_and(|last| real_syllable(eng, last)) {
            return None;
        }

        // If collapsing still leaves a multi-syllable missed-tone run, enforce the same quality bar
        // as `rescue_missed_tone` so OOV English words are never falsely rescued.
        if del_syls.len() >= 2 {
            if eng.is_known_english(word) {
                return None;
            }
            let cand = eng.convert(&del_syls, 1).into_iter().next()?;
            if cand.segments.is_empty() || cand.segments.iter().any(|s| s.unk) {
                return None;
            }
            let single_multi = cand.segments.len() == 1 && cand.segments[0].end == del_syls.len();
            let avg = cand.score / del_syls.len() as f64;
            let collapsed_non_alpha = collapsed_word.bytes().any(|b| !b.is_ascii_alphabetic());
            let ok = user_prefers_zh
                || (single_multi && avg > -12.5)
                || (collapsed_non_alpha && avg > -10.5)
                || (on_tone_key && !collapsed_non_alpha && crate::english::char_lm_score(&collapsed_word) < -3.5 && avg > -10.5);
            if !ok {
                return None;
            }
        }

        let keep_whole = format!("{word}{c}");
        let keep_syls = parse_stream(&keys_to_bopomofo(&keep_whole), 0);
        let (prefix_syls, after_number, ctx) = self.syl_run_context(i);
        if !eng.prefer_collapsed(&prefix_syls, &keep_syls, &del_syls, after_number, &ctx) {
            // Also handle an accidental adjacent-key insertion when duplicate-collapse did not win
            // (or no duplicate existed — handled below).
        } else {
            return Some(DuplicateResolution::Replace(del_parts));
        }

        // If whole-sentence LM preferred keeping a 2-char missed-tone word like `意義` (`uu4`) or
        // `事實` (`gg6`), rescue it here because `rescue_missed_tone` skips all-identical runs.
        if on_tone_key
            && word.bytes().all(|b| b == word.as_bytes()[0])
            && keep_syls.len() == 2
            && keep_syls.iter().all(|&s| eng.is_valid_syllable(s))
        {
            let keep_parts = split_syllable_keys(&keep_whole);
            if keep_parts.len() == 2 && keep_parts.last().is_some_and(|last| real_syllable(eng, last)) {
                if let Some(cand) = eng.convert(&keep_syls, 1).into_iter().next() {
                    if cand.segments.len() == 1 && !cand.segments[0].unk && cand.score / 2.0 > -10.5 {
                        return Some(DuplicateResolution::Replace(keep_parts));
                    }
                }
            }
        }
        None
    }

    /// Resolve an extra adjacent-key insertion in an active `Item::Eng(word)` when terminated by
    /// tone key or Space `c` (e.g. `sdu3` -> `su3`, `qa/6` -> `q/6`, `uji3` -> `ji3`).
    fn resolve_adjacent_extra_key(&self, eng: &Engine, i: usize, word: &str, c: char, on_tone_key: bool) -> Option<DuplicateResolution> {
        let known_en = if on_tone_key {
            eng.is_common_english(word, 2)
        } else {
            eng.is_known_english(word)
        };
        if word.len() < 2
            || is_number_word(word)
            || word.chars().any(|ch| ch.is_ascii_uppercase())
            || !is_bopomofo_keys(word)
            || known_en
            || eng.is_english_plus_digits(word)
            || eng.mixed_pref(word) == Some(true)
        {
            return None;
        }
        if !on_tone_key {
            let has_non_alpha = word.bytes().any(|b| !b.is_ascii_alphabetic());
            if eng.mixed_pref(word) != Some(false) && !has_non_alpha && crate::english::looks_like_english_oov(word) {
                return None;
            }
            if word.chars().take_while(|ch| ch.is_ascii_digit()).count() >= 2 {
                return None;
            }
        }

        // Strong known-English prefix + adjacent-key extra Chinese suffix (e.g. `hellouji3` -> `hello我`).
        for (at, _) in word.char_indices().rev() {
            if at < 3 || !(eng.is_common_english(&word[..at], 4) || eng.is_english_plus_digits(&word[..at])) {
                continue;
            }
            let suffix = &word[at..];
            if suffix.len() > 5 {
                continue;
            }
            let keep_syls = parse_stream(&keys_to_bopomofo(&format!("{suffix}{c}")), 0);
            let keep_all_valid = keep_syls.iter().all(|&s| eng.is_valid_syllable(s));
            for cand in drop_one_adjacent_key_candidates(suffix) {
                if !on_tone_key && cand.len() < 2 {
                    continue;
                }
                let cand_keys = format!("{cand}{c}");
                if !real_syllable(eng, &cand_keys) {
                    continue;
                }
                if !keep_all_valid || eng.prefer_collapsed(&[], &keep_syls, &[item_syllable(&cand_keys)], false, &crate::engine::Context::bos()) {
                    return Some(DuplicateResolution::Split(at, cand_keys));
                }
            }
        }

        if word.len() > 5 {
            return None;
        }
        let keep_whole = format!("{word}{c}");
        let keep_syls = parse_stream(&keys_to_bopomofo(&keep_whole), 0);
        let keep_all_valid = keep_syls.iter().all(|&s| eng.is_valid_syllable(s));
        let (prefix_syls, after_number, ctx) = self.syl_run_context(i);
        // Protect real multi-syllable missed-tone phrases unless keep has an invalid syllable.
        let keep_has_merged_word = keep_all_valid
            && eng
                .convert_best_in_context(&[prefix_syls.as_slice(), keep_syls.as_slice()].concat(), &[], after_number, &ctx)
                .is_some_and(|cand| {
                    cand.segments
                        .iter()
                        .any(|s| s.end - s.start >= 2 && s.start <= prefix_syls.len() && s.end > prefix_syls.len())
                });
        if keep_has_merged_word {
            return None;
        }

        for cand in drop_one_adjacent_key_candidates(word) {
            if !on_tone_key && cand.len() < 2 {
                continue;
            }
            let cand_keys = format!("{cand}{c}");
            if !real_syllable(eng, &cand_keys) {
                continue;
            }
            let del_syl = item_syllable(&cand_keys);
            if !keep_all_valid || eng.prefer_collapsed(&prefix_syls, &keep_syls, &[del_syl], after_number, &ctx) {
                return Some(DuplicateResolution::Replace(vec![cand_keys]));
            }
        }
        None
    }

    /// True when the item immediately before the cursor is a space-terminated alphabetic English
    /// word (D2 continuous English: `sign up `, `oh no `, `hello i `, `open ai `, `new ui `).
    fn after_english_space(&self) -> bool {
        self.cursor > 0
            && matches!(self.items.get(self.cursor - 1), Some(Item::Eng(prev))
                if prev.ends_with(' ') && prev.trim_end().chars().any(|c| c.is_ascii_alphabetic()))
    }

    /// Replace the pending keys with an English word being typed at the cursor.
    fn to_english(&mut self, text: String) {
        self.pending.clear();
        let pos = self.cursor;
        self.pins_insert(pos);
        self.items.insert(pos, Item::Eng(text));
        self.cursor = pos + 1;
        self.eng_item = Some(pos);
        self.eng_tail = Some(pos);
    }

    /// Like [`Session::to_english`], for a digit run: if the item immediately before the cursor
    /// is an unpinned lone pure-digit syllable (not preceded by another Chinese syllable — e.g.
    /// `104` before `3` or `5`+Enter, `284` before `0`+Enter, `94` before `4`), merge its digits
    /// back in front so `1043`, `1045`, `2840`, `944` stay one complete number.
    fn to_number(&mut self, mut text: String) {
        if self.opts.numbers && self.cursor > 0 {
            let prev = self.cursor - 1;
            let pinned = self.pins.iter().any(|p| p.start <= prev && prev < p.end);
            let after_syl = prev > 0 && matches!(self.items.get(prev - 1), Some(Item::Syl(_)));
            if !pinned && !after_syl && matches!(self.items.get(prev), Some(Item::Syl(k)) if is_number_word(k)) {
                if let Item::Syl(k) = self.items.remove(prev) {
                    self.pins_remove(prev);
                    self.cursor -= 1;
                    text.insert_str(0, &k);
                }
            }
        }
        self.to_english(text);
    }

    /// Turn the end of English item `i` (from byte `at`) into Chinese; without a tone key at the end
    /// the last syllable has the first tone.
    fn split_english(&mut self, i: usize, word: &str, at: usize) {
        let mut w = word.trim_end().to_string();
        if !w.ends_with(is_tone_key) {
            w.push(' ');
        }
        let parts = w[at..].split_inclusive(is_tone_key).map(String::from).collect();
        self.eng_to_chinese(i, &w[..at], parts, w.clone());
    }

    /// Turn English item `i` into `head` (kept as English, may be empty) and Chinese syllables.
    /// `raw` is what was typed, offered in the candidate list to undo this.
    fn eng_to_chinese(&mut self, i: usize, head: &str, parts: Vec<String>, raw: String) {
        self.items.remove(i);
        self.pins_remove(i);
        let mut at = i;
        if !head.is_empty() {
            self.pins_insert(at);
            self.items.insert(at, Item::Eng(head.to_string()));
            at += 1;
        }
        for k in parts {
            self.pins_insert(at);
            self.items.insert(at, Item::Syl(k));
            at += 1;
        }
        self.cursor = at;
        self.eng_item = None;
        self.raw_keys.push((i, at, raw));
    }

    /// A number typed right after a letter + two digits that happened to be a syllable: b06 (然) +
    /// 901001 is the student number b06901001.
    fn join_code(&mut self, i: usize) {
        let Some(Item::Eng(n)) = self.items.get(i) else { return };
        if i == 0 || n.len() < 6 || !is_digits(n) || n.ends_with("000") {
            return;
        }
        let Some(Item::Syl(k)) = self.items.get(i - 1) else { return };
        let b = k.as_bytes();
        let code = b.len() >= 3 && b[0].is_ascii_alphabetic() && b[1..].iter().all(u8::is_ascii_digit);
        if !code || (i >= 2 && matches!(self.items[i - 2], Item::Syl(_))) || self.pins.iter().any(|p| p.start < i && i <= p.end) {
            return;
        }
        let text = format!("{k}{n}");
        self.items.remove(i - 1);
        self.pins_remove(i - 1);
        self.items[i - 1] = Item::Eng(text);
        self.cursor = i;
        self.eng_item = Some(i - 1);
    }

    /// Replace `Item::Eng` at `i` with resolved Chinese syllable(s) or split English + Chinese.
    fn apply_extra_resolution(&mut self, i: usize, word: &str, res: DuplicateResolution, c: char) {
        let raw = format!("{word}{c}");
        match res {
            DuplicateResolution::Replace(parts) => self.eng_to_chinese(i, "", parts, raw),
            DuplicateResolution::Split(at, keys) => self.eng_to_chinese(i, &word[..at], vec![keys], raw),
        }
    }

    /// A syllable was just finished right after English: cut the keys again where the whole reads
    /// best. `carplay103` alone is a code, but with `1p3` after it the 103 is 版 (carplay版本).
    fn settle_english_tail(&mut self, eng: &Engine) {
        let Some(i) = self.eng_tail else { return };
        let first = i + 1;
        if self.opts.toneless || !self.opts.mixed_english || !self.pending.is_empty() || self.cursor <= first {
            return;
        }
        let Some(Item::Eng(head)) = self.items.get(i) else { return };
        let mut keys = head.clone();
        let mut typed = head.len();
        for (n, item) in self.items[first..self.cursor].iter().enumerate() {
            let Item::Syl(k) = item else { return };
            keys.push_str(k);
            // Keys put in order for a cut that may be wrong (excel + g4 read as exce + gl4): as typed.
            if let Some((.., raw)) = self.raw_keys.iter().find(|r| r.0 == i && r.1 == first + n + 1) {
                let sorted = |t: &str| {
                    let mut b = t.as_bytes().to_vec();
                    b.sort_unstable();
                    b
                };
                if *raw != keys && sorted(raw) == sorted(&keys) {
                    keys.clone_from(raw);
                    typed = keys.len();
                }
            }
        }
        // A word ended with Space on purpose ("app ", "iphone15 ", "room204 ").
        let word = head.trim_end();
        if word.len() < head.len()
            && (eng.is_known_english(word)
                || eng.is_english_plus_digits(word)
                || code_head(word) == word.len()
                || crate::english::looks_like_english_oov(word))
        {
            return;
        }
        if self.cursor - first > TAIL_SYLLABLES {
            self.eng_tail = None;
            return;
        }
        if !head.starts_with(|c: char| c.is_ascii_alphabetic()) || self.pins.iter().any(|p| p.end > i && p.start < self.cursor) {
            return;
        }
        let Some(at) = english_tail_cut(eng, &keys, typed).filter(|&at| at != head.len()) else { return };
        for pos in (first..self.cursor).rev() {
            self.items.remove(pos);
            self.pins_remove(pos);
        }
        let parts = keys[at..].split_inclusive(is_tone_key).map(String::from).collect();
        self.eng_to_chinese(i, &keys[..at], parts, keys.clone());
    }

    /// Keys typed while an English word is active. Returns `Some(handled)` when consumed here.
    fn dispatch_english(&mut self, eng: &mut Engine, key: Key, shift: bool) -> Option<bool> {
        let i = self.eng_item?;
        if i + 1 != self.cursor || !matches!(self.items.get(i), Some(Item::Eng(_))) {
            self.eng_item = None;
            return None;
        }
        if matches!(key, Key::Char(_)) {
            self.eng_tail = Some(i);
        }
        match key {
            Key::Char('`') if !shift => {
                self.eng_item = None;
                None
            }
            Key::Char(c)
                if !shift
                    && matches!(c, '3' | '4' | '6' | '7')
                    && !self.opts.toneless
                    && (self.opts.mixed_english
                        || (self.opts.numbers && matches!(self.items.get(i), Some(Item::Eng(t)) if is_number_word(t)))) =>
            {
                if let Some(Item::Eng(t)) = self.items.get(i).cloned() {
                    // One capital, then exactly the keys of a syllable: T恤, A你. Settled: the keys
                    // are not cut again. Digits alone are a code (B104), and one key after a
                    // capital may be an abbreviation (Mp3).
                    let mut rest = t.chars();
                    let capital = rest.next().is_some_and(|x| x.is_ascii_uppercase());
                    let keys = format!("{}{c}", rest.as_str());
                    if capital
                        && self.opts.mixed_english
                        && keys.len() > 1
                        && !is_digits(&keys)
                        && !keys.contains(|x: char| x.is_ascii_uppercase())
                        && (t.len() > 2 || !eng.is_known_english(&t)) // Mp3
                        && real_syllable(eng, &keys)
                    {
                        self.eng_to_chinese(i, &t[..1], vec![keys], format!("{t}{c}"));
                        self.eng_tail = None;
                        return Some(true);
                    }
                    if let Some((at, parts)) = chinese_after_mark(eng, &t, c) {
                        self.eng_to_chinese(i, &t[..at], parts, format!("{t}{c}"));
                        self.eng_tail = None;
                        return Some(true);
                    }
                    // 100+正, B104(二樓: a symbol ends the number, but 100+53 is still digits.
                    let after = after_number_symbol(&t).filter(|&at| at < t.len());
                    if let Some(at) = after {
                        if t[at..].chars().all(|x| x.is_ascii_digit() || matches!(x, '.' | ',')) {
                            self.items[i] = Item::Eng(format!("{t}{c}"));
                            return Some(true);
                        }
                        if let Some((at, parts)) = chinese_after_symbol(eng, &t, at, c) {
                            self.eng_to_chinese(i, &t[..at], parts, format!("{t}{c}"));
                            self.eng_tail = None;
                            return Some(true);
                        }
                    }
                    if hyphen_number(&t) && t.rfind('-').is_some_and(|p| t.starts_with(|x: char| x.is_ascii_digit()) || number_or_english(eng, &t[..p])) {
                        self.items[i] = Item::Eng(format!("{t}{c}"));
                        return Some(true);
                    }
                    // A student number, room number ... and what follows it.
                    let head = if after.is_some() { 0 } else { code_head(&format!("{t}{c}")) };
                    if head > t.len() {
                        if let Some(Item::Eng(t)) = self.items.get_mut(i) {
                            t.push(c);
                        }
                        self.join_code(i);
                        return Some(true);
                    }
                    if head > 0 {
                        match chinese_after_code(eng, &t, head, c) {
                            Some((at, parts)) => self.eng_to_chinese(i, &t[..at], parts, format!("{t}{c}")),
                            None => self.items[i] = Item::Eng(format!("{t}{c}")),
                        }
                        return Some(true);
                    }
                }
                if let Some(Item::Eng(t)) = self.items.get(i).filter(|_| self.opts.numbers).cloned() {
                    if let Some(at) = number_measure_split(eng, &t, c) {
                        self.eng_to_chinese(i, &t[..at], vec![format!("{}{c}", &t[at..])], format!("{t}{c}"));
                        return Some(true);
                    }
                }
                // Chinese typed straight after an English word: its syllable ends with a tone key.
                // Failing that, the keys of one syllable typed out of order (一ㄋˇ for ㄋㄧˇ),
                // which is what made them English in the first place.
                let split = match self.items.get(i) {
                    Some(Item::Eng(t)) => trailing_syllable_start(eng, t, c)
                        .map(|at| (at, t.clone(), format!("{}{}", &t[at..], c)))
                        .or_else(|| {
                            // Protect 3+ letter known English words (gpt4, opus4, plus4, nexus4)
                            // while still allowing 2-key out-of-order syllables (us3 -> 你).
                            let allow_reorder = self.opts.mixed_english
                                && !is_number_word(t)
                                && !(t.len() >= 3 && eng.is_known_english(t));
                            allow_reorder
                                .then(|| trailing_reordered_syllable(eng, t, c))
                                .flatten()
                                .map(|(at, keys)| (at, t.clone(), keys))
                        }),
                    _ => None,
                };
                // B1: before splitting off only the last syllable (leaving broken prefix like
                // `su好` for `sucl3`), check if the whole run is a missed-tone Chinese word.
                let strong_prefix = split
                    .as_ref()
                    .is_some_and(|(at, word, _)| *at > 0 && is_strong_english_prefix(eng, &word[..*at]));
                let lex_strong_prefix = split.as_ref().is_some_and(|(at, word, _)| {
                    *at > 0 && (eng.is_common_english(&word[..*at], 4) || eng.is_english_plus_digits(&word[..*at]))
                });
                if self.opts.mixed_english && !lex_strong_prefix {
                    if let Some(Item::Eng(t)) = self.items.get(i).cloned() {
                        if let Some(res) = self
                            .resolve_duplicate_keys(eng, i, &t, c, true)
                            .or_else(|| self.resolve_adjacent_extra_key(eng, i, &t, c, true))
                        {
                            self.apply_extra_resolution(i, &t, res, c);
                            return Some(true);
                        }
                    }
                }
                if self.opts.mixed_english && !strong_prefix {
                    if let Some(Item::Eng(t)) = self.items.get(i).cloned() {
                        if let Some(parts) = rescue_missed_tone(eng, &t, c, true) {
                            self.eng_to_chinese(i, "", parts, format!("{t}{c}"));
                            return Some(true);
                        }
                    }
                }
                match split.filter(|(_, word, _)| !hyphen_number(word)) {
                    Some((at, word, keys)) => {
                        // at == 0: the whole word was the syllable
                        self.eng_to_chinese(i, &word[..at], vec![keys], format!("{word}{c}"));
                    }
                    None => {
                        if let Some(Item::Eng(t)) = self.items.get_mut(i) {
                            t.push(c);
                        }
                    }
                }
                Some(true)
            }
            Key::Char(' ') if shift => {
                self.eng_item = None;
                Some(false)
            }
            Key::Char(c) => {
                // Typing the auto-paired closing bracket/quote immediately after an English/number
                // item ends the item and lets `dispatch_normal` -> `punct` step over the closer.
                if self.opts.auto_pair && self.auto_close == Some(self.cursor) {
                    let typed_ch = if shift { shifted(c) } else { c };
                    let mut buf = [0u8; 4];
                    let typed_s = typed_ch.encode_utf8(&mut buf);
                    if matches!(self.items.get(self.cursor), Some(Item::Punct(close)) if close == typed_s) {
                        self.eng_item = None;
                        return None;
                    }
                }
                // After a number, typing a non-digit lowercase Bopomofo key ends the number and
                // starts Chinese directly in toneless mode or when mixed English is off.
                if (self.opts.toneless || !self.opts.mixed_english)
                    && !shift
                    && c != ' '
                    && !matches!(c, '.' | ',' | '-')
                    && !c.is_ascii_digit()
                    && dachen_key(c).is_some()
                    && matches!(self.items.get(i), Some(Item::Eng(t)) if is_number_word(t))
                {
                    self.eng_item = None;
                    return None;
                }
                // The same after a number and a symbol or hyphen (100+正, 0912-345-678你): digits typed since the symbol go
                // along when they start the syllable (100+5 + `/` = ㄓㄥ).
                if (self.opts.toneless || !self.opts.mixed_english)
                    && !shift
                    && !matches!(c, ' ' | '.' | ',' | '-')
                    && !c.is_ascii_digit()
                    && dachen_key(c).is_some()
                {
                    if let Some(Item::Eng(t)) = self.items.get(i).filter(|it| matches!(it, Item::Eng(t) if t.starts_with(|x: char| x.is_ascii_digit()))).cloned() {
                        let at = if hyphen_number(&t) { t.rfind('-').map(|p| p + 1) } else { after_number_symbol(&t) };
                        if let Some(at) = at.filter(|&at| t[at..].is_empty() || is_digits(&t[at..])) {
                            let digits = &t[at..];
                            let joins = !digits.contains(|x| is_terminator(x) || x == '7')
                                && parse_stream(&keys_to_bopomofo(&format!("{digits}{c}")), 0).len() == 1;
                            self.eng_item = None;
                            if joins {
                                self.items[i] = Item::Eng(t[..at].to_string());
                                for d in digits.chars() {
                                    if self.opts.toneless {
                                        self.type_key_toneless(eng, d);
                                    } else {
                                        self.type_key(eng, d);
                                    }
                                }
                            }
                            return None;
                        }
                    }
                }
                // Space after keys that spell a first-tone character: Chinese typed straight after
                // an English word (release + ru8 + Space = release家, hello + gj + Space = hello書),
                // or a missed-tone Chinese word rescued as a whole (rupwu0 + Space = 今天).
                if c == ' ' && self.opts.mixed_english && !self.opts.toneless {
                    if let Some(Item::Eng(t)) = self.items.get(i).cloned() {
                        let after = after_number_symbol(&t).filter(|&at| at < t.len() && !is_number_word(&t[at..]));
                        if let Some((at, parts)) = chinese_after_mark(eng, &t, ' ').or_else(|| after.and_then(|at| chinese_after_symbol(eng, &t, at, ' '))) {
                            self.eng_to_chinese(i, &t[..at], parts, format!("{t} "));
                            self.eng_tail = None;
                            return Some(true);
                        }
                        let head = if after.is_some() { 0 } else { code_head(&t) };
                        let bare = t.strip_suffix(|x: char| x.is_ascii_lowercase()).unwrap_or(&t);
                        if hyphen_number(bare) && !bare.ends_with('-') {
                            // 0912-345-678, 100-50g: as typed
                        } else if head > 0 {
                            if let Some((at, parts)) = chinese_after_code(eng, &t, head, ' ') {
                                self.eng_to_chinese(i, &t[..at], parts, format!("{t} "));
                                return Some(true);
                            }
                        } else if let Some(at) = self.opts.numbers.then(|| number_measure_split(eng, &t, ' ')).flatten() {
                            self.split_english(i, &t, at);
                            return Some(true);
                        } else if !is_number_word(&t) {
                            let split_at = first_tone_split(eng, &t, 2, true);
                            let strong_prefix = split_at.is_some_and(|at| is_strong_english_prefix(eng, &t[..at]));
                            let lex_strong_prefix = split_at.is_some_and(|at| {
                                eng.is_common_english(&t[..at], 4) || eng.is_english_plus_digits(&t[..at])
                            });
                            if !lex_strong_prefix {
                                if let Some(res) = self
                                    .resolve_duplicate_keys(eng, i, &t, ' ', false)
                                    .or_else(|| self.resolve_adjacent_extra_key(eng, i, &t, ' ', false))
                                {
                                    self.apply_extra_resolution(i, &t, res, ' ');
                                    return Some(true);
                                }
                            }
                            if !strong_prefix {
                                if let Some(parts) = rescue_missed_tone(eng, &t, ' ', false) {
                                    self.eng_to_chinese(i, "", parts, format!("{t} "));
                                    return Some(true);
                                }
                            }
                            if let Some(at) = split_at {
                                self.split_english(i, &t, at);
                                return Some(true);
                            }
                        }
                    }
                }
                if let Some(Item::Eng(t)) = self.items.get_mut(i) {
                    if c == ' ' {
                        if !is_number_word(t) {
                            t.push(' '); // the word ends with a space (a number does not)
                        }
                        self.eng_item = None;
                    } else {
                        let typed = if shift { shifted(c) } else { c };
                        let percent = typed == '%' && is_number_word(t);
                        t.push(typed);
                        if percent {
                            // A percentage is complete: what follows starts afresh (100%正確).
                            self.eng_item = None;
                            self.eng_tail = None;
                        }
                    }
                }
                self.join_code(i);
                Some(true)
            }
            Key::Backspace => {
                let (mut remove, mut revert) = (false, None);
                if let Some(Item::Eng(t)) = self.items.get_mut(i) {
                    t.pop();
                    if t.is_empty() {
                        remove = true;
                    } else if !self.opts.toneless
                        && self.opts.mixed_english
                        && !is_digits(t)
                        && is_bopomofo_keys(t)
                        && !looks_english(eng, t, false)
                    {
                        revert = Some(t.clone()); // what is left can be Bopomofo again
                    }
                }
                if remove || revert.is_some() {
                    self.items.remove(i);
                    self.pins_remove(i);
                    self.cursor = i;
                    self.eng_item = None;
                    if let Some(k) = revert {
                        self.pending = k;
                    }
                }
                Some(true)
            }
            Key::Down => {
                self.open_english_menu(eng, i);
                Some(true)
            }
            _ => {
                self.eng_item = None;
                None
            }
        }
    }

    /// List for an English word: keep it, or read its keys as Bopomofo.
    fn open_english_menu(&mut self, eng: &Engine, i: usize) {
        let Some(Item::Eng(t)) = self.items.get(i) else { return };
        let word = t.trim_end().to_string();
        let shown_word = if self.opts.full_width { to_full_str(&word) } else { word.clone() };
        let mut cands = vec![shown_word];
        let mut keys = None;
        if is_number_word(&word) {
            // a typed number written out in Chinese, formal, grouped or full-width
            for f in number_forms(&word) {
                if !cands.contains(&f) {
                    cands.push(f);
                }
            }
        }
        if is_bopomofo_keys(&word) {
            if is_digits(&word) {
                // For a pure-digit number (e.g. 5, 10, 20 under `numbers_first`), offer its
                // first-tone Bopomofo character when one exists.
                let k = format!("{word} ");
                if real_syllable(eng, &k) {
                    let syl = parse_stream(&keys_to_bopomofo(&k), 0);
                    if let Some(c) = eng.convert(&syl, 1).into_iter().next() {
                        let shown = self.shown(&c.text);
                        if shown != word && !cands.contains(&shown) {
                            keys = Some((cands.len(), k));
                            cands.push(shown);
                        }
                    }
                }
            } else {
                let syl = parse_stream(&keys_to_bopomofo(&word), 0);
                if let Some(c) = eng.convert(&syl, 1).into_iter().next() {
                    let shown = self.shown(&c.text);
                    if shown != word {
                        keys = Some((cands.len(), word.clone()));
                        cands.push(shown);
                    }
                }
            }
        }
        // the last keys as Chinese: with their tone (carplay + 103 -> carplay版), or a first-tone
        // character (release + ru + Space -> release雞)
        let mut split = None;
        let toned = word.ends_with(is_tone_key) && word.starts_with(|c: char| c.is_ascii_alphabetic());
        let at = if toned { english_tail_cut(eng, &word, word.len()) } else { first_tone_split(eng, &word, 2, false) };
        if let Some(at) = at {
            let end = if toned { "" } else { " " };
            let syl = parse_stream(&keys_to_bopomofo(&format!("{}{end}", &word[at..])), 0);
            if let Some(c) = eng.convert(&syl, 1).into_iter().next() {
                split = Some((cands.len(), at));
                let head = if self.opts.full_width { to_full_str(&word[..at]) } else { word[..at].to_string() };
                cands.push(format!("{head}{}", self.shown(&c.text)));
            }
        }
        self.eng_item = None;
        self.punct_menu = Some(PunctMenu { item: i, cands, page: 0, sel: 0, english_keys: keys, english_split: split });
    }

    /// An item was inserted at `pos`: later choices move right; a choice split by it is dropped.
    fn pins_insert(&mut self, pos: usize) {
        if let Some(c) = self.auto_close.as_mut() {
            if pos <= *c {
                *c += 1;
            }
        }
        self.raw_keys.retain(|r| !(r.0 < pos && pos < r.1));
        for r in self.raw_keys.iter_mut().filter(|r| r.0 >= pos) {
            r.0 += 1;
            r.1 += 1;
        }
        self.pins.retain(|p| !(p.start < pos && pos < p.end));
        for p in self.pins.iter_mut() {
            if p.start >= pos {
                p.start += 1;
                p.end += 1;
            }
        }
    }

    /// The item at `pos` was removed: a choice covering it is dropped, later ones move left.
    fn pins_remove(&mut self, pos: usize) {
        self.auto_close = match self.auto_close {
            Some(c) if c == pos => None,
            Some(c) if pos < c => Some(c - 1),
            other => other,
        };
        self.raw_keys.retain(|r| !(r.0 <= pos && pos < r.1));
        for r in self.raw_keys.iter_mut().filter(|r| r.0 > pos) {
            r.0 -= 1;
            r.1 -= 1;
        }
        self.pins.retain(|p| !(p.start <= pos && pos < p.end));
        for p in self.pins.iter_mut() {
            if p.start > pos {
                p.start -= 1;
                p.end -= 1;
            }
        }
    }

    fn finalize_pending(&mut self) {
        if self.pending.is_empty() {
            return;
        }
        let p = std::mem::take(&mut self.pending);
        if parse_stream(&keys_to_bopomofo(&p), 0).is_empty() {
            return; // only a lone light-tone mark
        }
        self.pins_insert(self.cursor);
        self.items.insert(self.cursor, Item::Syl(p));
        self.cursor += 1;
    }

    /// The pending keys show and end as the letter, digits or mark typed (see [`Options::alnum_first`]).
    fn pending_as_typed(&self) -> bool {
        // `7` alone is only the light-tone mark, never a syllable: always a digit.
        (self.opts.numbers && is_digits(&self.pending) && (self.opts.alnum_first || self.pending == "7"))
            || self.lone_key_as_typed(&self.pending)
    }

    fn lone_key_as_typed(&self, keys: &str) -> bool {
        self.opts.alnum_first
            && keys.len() == 1
            && keys.chars().all(|c| is_punct_key(c) || (self.opts.mixed_english && c.is_ascii_lowercase()))
    }

    /// Like [`Session::finalize_pending`], but keys kept as typed ([`Session::pending_as_typed`])
    /// become a number or a letter (`5` + Enter -> `5`), and D2 short high-frequency English words
    /// typed right after an English word (`sign up` + Enter, `oh no` + Enter) stay English.
    fn finalize_pending_or_number(&mut self, eng: &Engine) {
        if self.pending_as_typed() {
            let t = std::mem::take(&mut self.pending);
            if is_digits(&t) {
                self.to_number(t);
            } else {
                self.to_english(t);
            }
            self.eng_item = None;
        } else if (is_literal_punct(&self.pending)
            && (self.opts.numbers || !self.pending.chars().any(|c| c.is_ascii_digit())))
            || (self.opts.mixed_english
                && !self.pending.is_empty()
                && self.after_english_space()
                && self.pending.chars().all(|c| c.is_ascii_alphabetic())
                && eng.mixed_pref(&self.pending) != Some(false)
                && (crate::english::is_common_word(&self.pending, 6) || eng.mixed_pref(&self.pending) == Some(true)))
        {
            let t = std::mem::take(&mut self.pending);
            self.to_english(t);
            self.eng_item = None;
        } else {
            self.finalize_pending();
        }
    }

    fn punct(&mut self, eng: &mut Engine, p: &str) {
        // The closing bracket left after the caret when the composition ended inside the pair.
        if !self.is_composing() && self.outside_close.take().as_deref() == Some(p) {
            self.commit.push_str(p);
            self.caret_move = 1; // step over it if it is still there
            return;
        }
        // Typing the closing bracket that was added automatically steps over it.
        if self.pending.is_empty() && self.auto_close == Some(self.cursor) && matches!(self.items.get(self.cursor), Some(Item::Punct(c)) if c == p) {
            self.auto_close = None;
            self.cursor += 1;
            if self.opts.commit_on_punct {
                self.commit_all(eng);
            }
            return;
        }
        let pair = if self.opts.auto_pair { closer_for(p) } else { None };
        if !self.is_composing() && pair.is_none() {
            self.commit.push_str(p);
            return;
        }
        self.finalize_pending_or_number(eng);
        self.pins_insert(self.cursor);
        self.items.insert(self.cursor, Item::Punct(p.to_string()));
        self.cursor += 1;
        if let Some(close) = pair {
            // 「」 with the cursor between: what is typed next goes inside.
            self.pins_insert(self.cursor);
            self.items.insert(self.cursor, Item::Punct(close.to_string()));
            self.auto_close = Some(self.cursor);
            return;
        }
        if self.opts.commit_on_punct && self.auto_close.is_none() {
            self.commit_all(eng);
        }
    }

    /// Up while composing: send what was typed as Bopomofo symbols instead of converting it
    /// (ㄏㄏ, ㄋㄧˇㄏㄠˇ). Letters that became English because they spell no syllable turn back
    /// into Bopomofo; capitalised English, numbers and punctuation stay as they are.
    fn commit_as_bopomofo(&mut self) {
        let mut out = String::new();
        for i in 0..=self.items.len() {
            if i == self.cursor && !self.pending.is_empty() {
                out.push_str(&keys_as_bopomofo(&self.pending));
            }
            match self.items.get(i) {
                Some(Item::Syl(k)) => out.push_str(&keys_as_bopomofo(k)),
                Some(Item::Sym(k)) => {
                    if let Some(tok) = sym_to_token(k) {
                        out.push_str(&tok.display_str());
                    } else {
                        out.push_str(&keys_as_bopomofo(k));
                    }
                }
                Some(Item::Punct(p)) => out.push_str(p),
                Some(Item::Eng(t)) => {
                    let w = t.trim_end();
                    let capitalised = w.chars().any(|c| c.is_ascii_uppercase());
                    if is_bopomofo_keys(w) && !capitalised && !is_number_word(w) {
                        out.push_str(&keys_as_bopomofo(w));
                        out.push_str(&t[w.len()..]);
                    } else if self.opts.full_width {
                        out.push_str(&to_full_str(t));
                    } else {
                        out.push_str(t);
                    }
                }
                None => {}
            }
        }
        self.reset();
        self.commit.push_str(&out);
    }

    fn commit_all(&mut self, eng: &mut Engine) {
        self.commit_all_ex(eng, false);
    }

    fn commit_all_ex(&mut self, eng: &mut Engine, exit_nonempty_pair: bool) {
        self.reconverted = None; // committed: Esc on a later composition must not bring it back
        if self.opts.toneless && self.opts.numbers && self.opts.alnum_first {
            if let Some((start, digits)) = self.pure_digit_sym_run() {
                if self.cursor == self.items.len() {
                    self.collapse_syms_to_number(start, digits);
                    self.eng_item = None;
                }
            }
        }
        if self.opts.toneless {
            if let Some((start, text)) = self.literal_punct_sym_run() {
                self.collapse_syms_to_number(start, text);
                self.eng_item = None;
            }
        }
        self.finalize_pending_or_number(eng);
        self.refresh(eng);
        // A single character / word chosen from the list becomes remembered for future typing
        // (initial pins created by `reconvert` do not count as deliberate user picks).
        for p in &self.pins {
            if p.from_reconvert {
                continue;
            }
            if matches!(self.items.get(p.start), Some(Item::Sym(_))) {
                let seg_syls = self.view.as_ref().and_then(|v| {
                    v.stream_runs.iter().find_map(|sr| {
                        sr.best
                            .iter()
                            .find(|seg| sr.first + seg.start == p.start && sr.first + seg.end == p.end && seg.text == p.text)
                            .map(|seg| seg.syls.clone())
                    })
                });
                if let Some(syls) = seg_syls {
                    let nchars = p.text.chars().count();
                    if syls.len() >= 2 && nchars == syls.len() {
                        eng.record_last_word(&syls, &p.text);
                    } else if syls.len() == 1 && nchars == 1 && p.text.chars().all(is_han) {
                        eng.record_last_choice(syls[0], &p.text);
                    }
                }
                continue;
            }
            // A word chosen from the list is used for that reading from now on, in any sentence.
            if p.end >= p.start + 2 && p.text.chars().count() == p.end - p.start {
                let syls: Option<Vec<Syllable>> = (p.start..p.end)
                    .map(|i| match self.items.get(i) {
                        Some(Item::Syl(k)) => Some(item_syllable(k)),
                        _ => None,
                    })
                    .collect();
                if let Some(syls) = syls {
                    eng.record_last_word(&syls, &p.text);
                }
            }
            if p.end == p.start + 1 && p.text.chars().count() == 1 && p.text.chars().all(is_han) {
                if let Some(Item::Syl(k)) = self.items.get(p.start) {
                    eng.record_last_choice(item_syllable(k), &p.text);
                }
            }
        }
        // Committed inside an auto-paired bracket/quote:
        // - Pressing Enter after typing text inside (`（你好|）`) finishes the pair and places
        //   the caret AFTER the closing symbol (`（你好）|`).
        // - An empty pair (`（|）`) or a flush (e.g. Shift to English) keeps the caret inside.
        let inside = (self.auto_close == Some(self.cursor))
            .then(|| match self.items.get(self.cursor) {
                Some(Item::Punct(c)) => Some(c.clone()),
                _ => None,
            })
            .flatten()
            .and_then(|close| {
                let empty_pair = self.cursor > 0
                    && matches!(self.items.get(self.cursor - 1), Some(Item::Punct(o)) if closer_for(o) == Some(close.as_str()));
                if exit_nonempty_pair && !empty_pair {
                    None
                } else {
                    Some((close, self.preedit().encode_utf16().count().saturating_sub(self.cursor_utf16())))
                }
            });
        let mut last_word = None;
        let mut committed_text = String::new();
        if let Some(v) = self.view.take() {
            for run in &v.runs {
                let words: Vec<&str> = run.best.iter().map(|s| s.text.as_str()).collect();
                eng.learn(&words);
                // The sentence ends with this run's last word (not punctuation or English).
                if run.end() == self.items.len() {
                    last_word = run.best.last().filter(|s| !s.unk).map(|s| s.text.clone());
                }
            }
            for run in &v.stream_runs {
                if run.raw_text.is_some() {
                    continue;
                }
                let words: Vec<&str> = run.best.iter().map(|s| s.text.as_str()).collect();
                eng.learn(&words);
                if run.end() == self.items.len() {
                    last_word = run.best.last().filter(|s| !s.unk).map(|s| s.text.clone());
                }
            }
            committed_text = v.text;
            self.commit.push_str(&committed_text);
        }
        self.reset();
        if let Some((close, back)) = inside.filter(|(_, b)| *b > 0) {
            self.caret_move = -(back as i32);
            self.outside_close = Some(close);
        }
        // What comes next continues what was just committed (accumulating up to 64 chars of the
        // current paragraph until the document says otherwise).
        self.append_history(eng, &committed_text);
        if self.opts.assoc {
            if last_word.is_some() {
                self.assoc_from = last_word;
            } else if eng.use_rerank && eng.rerank.get().is_some() && self.history.ends_with('，') {
                self.assoc_from = Some(String::new());
            }
        }
    }

    // ------------------------------------------------------- bracket menu

    /// Close the Ctrl+[ / Ctrl+] list, replacing the default with `chosen` if given.
    fn close_punct_menu(&mut self, eng: &mut Engine, chosen: Option<String>) {
        let Some(m) = self.punct_menu.take() else { return };
        if let (Some((idx, at)), Some(c)) = (m.english_split, chosen.as_ref()) {
            if m.cands.get(idx) == Some(c) {
                if let Some(Item::Eng(t)) = self.items.get(m.item).cloned() {
                    // The word before it is remembered as English, so the next time it is cut there.
                    let head = &t[..at];
                    if t.trim_end().ends_with(is_tone_key)
                        && head.len() >= 3
                        && head.chars().all(|c| c.is_ascii_alphabetic())
                        && !eng.is_known_english(head)
                    {
                        eng.record_mixed_pref(&head.to_ascii_lowercase(), true);
                    }
                    self.split_english(m.item, &t, at);
                }
                return;
            }
        }
        if let Some((idx, keys)) = m.english_keys.as_ref() {
            // English/number item: the Bopomofo option turns it back into syllables.
            if chosen.is_some() && chosen.as_deref() == m.cands.get(*idx).map(|s| s.as_str()) {
                let key_trimmed = keys.trim_end();
                if !key_trimmed.is_empty() {
                    eng.record_mixed_pref(key_trimmed, false);
                }
                self.items.remove(m.item);
                self.pins_remove(m.item);
                let parts = if keys.ends_with(' ') && split_syllable_keys(keys.trim_end()).len() == 1 {
                    vec![keys.clone()]
                } else {
                    split_syllable_keys(keys)
                };
                for (j, k) in parts.iter().enumerate() {
                    self.pins_insert(m.item + j);
                    self.items.insert(m.item + j, Item::Syl(k.clone()));
                }
                self.cursor = m.item + parts.len();
                return;
            }
        }
        if matches!(self.items.get(m.item), Some(Item::Eng(_))) {
            // Other number forms (e.g. 一萬二千三百四十五, 壹拾, 12,345, １０) replace the item.
            if let Some(t) = chosen {
                if m.cands.first().map(|s| s.as_str()) != Some(t.as_str()) {
                    self.items[m.item] = Item::Punct(t);
                    self.cursor = m.item + 1;
                }
            }
            return;
        }
        if let Some(t) = chosen {
            if let Some(Item::Punct(p)) = self.items.get_mut(m.item) {
                *p = t.clone();
            }
            // the automatic closing bracket follows the chosen opening one (or goes)
            if self.auto_close == Some(m.item + 1) {
                match closer_for(&t) {
                    Some(close) => self.items[m.item + 1] = Item::Punct(close.to_string()),
                    None => {
                        self.items.remove(m.item + 1);
                        self.pins_remove(m.item + 1);
                    }
                }
            }
        }
        if self.opts.commit_on_punct && self.auto_close.is_none() {
            self.commit_all(eng);
        }
    }

    fn dispatch_punct_menu(&mut self, eng: &mut Engine, key: Key, shift: bool) -> bool {
        let pp = self.per_page();
        let (n, page, sel) = {
            let m = self.punct_menu.as_ref().unwrap();
            (m.cands.len(), m.page, m.sel)
        };
        let pages = n.div_ceil(pp).max(1);
        let on_page = pp.min(n.saturating_sub(page * pp)).max(1);
        let active_keys = &self.opts.select_keys[..on_page.min(self.opts.select_keys.len())];
        let pick = |s: &Self, i: usize| s.punct_menu.as_ref().unwrap().cands.get(i).cloned();
        match key {
            Key::Char(' ') if shift => false,
            Key::Char(c) if !shift && active_keys.contains(&c) => {
                let k = active_keys.iter().position(|&x| x == c).unwrap();
                if let Some(t) = pick(self, page * pp + k) {
                    self.close_punct_menu(eng, Some(t));
                }
                true
            }
            Key::Enter => {
                let t = pick(self, page * pp + sel);
                self.close_punct_menu(eng, t);
                true
            }
            Key::Esc => {
                self.close_punct_menu(eng, None); // keep the default
                true
            }
            Key::Down => {
                self.punct_menu.as_mut().unwrap().sel = (sel + 1) % on_page;
                true
            }
            Key::Up => {
                self.punct_menu.as_mut().unwrap().sel = (sel + on_page - 1) % on_page;
                true
            }
            Key::Char(' ') => {
                self.close_punct_menu(eng, None);
                self.space_after_list()
            }
            Key::Right | Key::PageDown => {
                let m = self.punct_menu.as_mut().unwrap();
                m.page = (page + 1) % pages;
                m.sel = 0;
                true
            }
            Key::Left | Key::PageUp => {
                let m = self.punct_menu.as_mut().unwrap();
                m.page = (page + pages - 1) % pages;
                m.sel = 0;
                true
            }
            _ => {
                // Typing on: keep the default bracket and handle the key normally.
                self.close_punct_menu(eng, None);
                self.dispatch_normal(eng, key, shift)
            }
        }
    }

    // ------------------------------------------------------------ symbol menu

    fn dispatch_symbols(&mut self, eng: &mut Engine, key: Key, shift: bool) -> bool {
        let ncat = self.symbol_cat_count();
        let ps = self.symbol_page_size();
        let n = self.symbol_entries_len();
        let (cat, page, sel) = {
            let m = self.symbols.as_ref().unwrap();
            (m.cat, m.page, m.sel)
        };
        let pages = n.div_ceil(ps).max(1);
        let on_page = ps.min(n.saturating_sub(page * ps)).max(1);
        let cat_keys = &self.opts.select_keys[..on_page.min(self.opts.select_keys.len())];
        let set = |s: &mut Self, page: usize, sel: usize| {
            let m = s.symbols.as_mut().unwrap();
            m.page = page;
            m.sel = sel;
        };
        let open_cat = |s: &mut Self, c: usize| s.symbols = Some(SymbolMenu { cat: Some(c), page: 0, sel: 0 });
        match (cat, key) {
            (_, Key::Char(' ')) if shift => return false,
            (_, Key::Char('`')) if !shift => self.symbols = None,
            (_, Key::Char(' ')) => {
                self.symbols = None;
                return self.space_after_list();
            }
            // ---- the list of categories
            (None, Key::Char(c)) if !shift && cat_keys.contains(&c) => {
                let k = cat_keys.iter().position(|&x| x == c).unwrap();
                if page * ps + k < ncat {
                    open_cat(self, page * ps + k);
                }
            }
            (None, Key::Enter) => {
                let idx = page * ps + sel;
                if idx < ncat {
                    open_cat(self, idx);
                }
            }
            (None, Key::Down) => set(self, page, (sel + 1) % on_page),
            (None, Key::Up) => set(self, page, (sel + on_page - 1) % on_page),
            (None, Key::Right | Key::PageDown) => set(self, (page + 1) % pages, 0),
            (None, Key::Left | Key::PageUp) => set(self, (page + pages - 1) % pages, 0),
            (None, Key::Esc | Key::Backspace) => self.symbols = None,
            // ---- a grid of symbols
            (Some(c_idx), Key::Char(c)) if !shift && self.opts.select_keys[..SYM_COLS.min(self.opts.select_keys.len())].contains(&c) => {
                let k = self.opts.select_keys.iter().position(|&x| x == c).unwrap();
                let idx = page * ps + (sel / SYM_COLS) * SYM_COLS + k;
                if let Some(sym) = self.symbol_cat_slice(c_idx).get(idx).cloned() {
                    self.symbols = None;
                    self.punct(eng, &sym);
                }
            }
            (Some(c_idx), Key::Enter) => {
                if let Some(sym) = self.symbol_cat_slice(c_idx).get(page * ps + sel).cloned() {
                    self.symbols = None;
                    self.punct(eng, &sym);
                }
            }
            (Some(_), Key::Right) => set(self, page, (sel + 1) % on_page),
            (Some(_), Key::Left) => set(self, page, (sel + on_page - 1) % on_page),
            (Some(_), Key::Down) => {
                if sel + SYM_COLS < on_page {
                    set(self, page, sel + SYM_COLS);
                } else {
                    let np = (page + 1) % pages;
                    let m = ps.min(n.saturating_sub(np * ps)).max(1);
                    set(self, np, (sel % SYM_COLS).min(m - 1));
                }
            }
            (Some(_), Key::Up) => {
                if sel >= SYM_COLS {
                    set(self, page, sel - SYM_COLS);
                } else {
                    let np = (page + pages - 1) % pages;
                    let m = ps.min(n.saturating_sub(np * ps)).max(1);
                    set(self, np, (((m - 1) / SYM_COLS) * SYM_COLS + sel % SYM_COLS).min(m - 1));
                }
            }
            (Some(_), Key::PageDown) => set(self, (page + 1) % pages, 0),
            (Some(_), Key::PageUp) => set(self, (page + pages - 1) % pages, 0),
            (Some(c), Key::Tab) => open_cat(self, if shift { (c + ncat - 1) % ncat } else { (c + 1) % ncat }),
            (Some(c), Key::Esc | Key::Backspace) => {
                // back to the list of categories, on this category
                let pp = self.per_page();
                self.symbols = Some(SymbolMenu { cat: None, page: c / pp, sel: c % pp });
            }
            _ => {}
        }
        true
    }

    // ----------------------------------------------------- candidate choosing

    fn open_choosing(&mut self, eng: &mut Engine) {
        self.finalize_pending();
        self.refresh(eng);
        let n = self.items.len();
        if n == 0 {
            return;
        }
        let mut f = if self.cursor < n { self.cursor } else { n - 1 };
        if matches!(self.items[f], Item::Eng(_)) {
            self.open_english_menu(eng, f);
            return;
        }
        if matches!(self.items[f], Item::Punct(_)) {
            if f > 0 && matches!(self.items[f - 1], Item::Syl(_) | Item::Sym(_)) {
                f -= 1;
            } else {
                return;
            }
        }
        if matches!(self.items[f], Item::Sym(_)) {
            self.open_choosing_stream(eng, f);
            return;
        }
        let Some(view) = &self.view else { return };
        let Some(run) = view.runs.iter().find(|r| r.has(f)) else {
            return;
        };
        let local = f - run.first;
        let Some(k) = run.best.iter().position(|s| s.start <= local && local < s.end) else {
            return;
        };
        let seg = &run.best[k];
        let reading = crate::bopomofo::format_reading(&run.key.units[seg.start..seg.end]);
        let unk = seg.unk; // no lexicon word: only English / emoji alternatives are possible
        let word_id = |s: &Segment| eng.lex.word_id(&s.text).filter(|&id| id > UNK).unwrap_or(UNK);
        // The two words before this one: earlier words of the run, else the context.
        let ctx = if run.first == 0 { self.context.clone() } else { crate::engine::Context::bos() };
        let mut before = vec![ctx.u, ctx.v];
        before.extend(run.best[..k].iter().map(word_id));
        let (u, v) = (before[before.len() - 2], before[before.len() - 1]);
        // The first word of the composition may also complete the text before it (一 + 個).
        let here = if k == 0 { ctx } else { crate::engine::Context::words(u, v) };
        let cur_len = seg.end - seg.start;

        let mut raw = if unk { Vec::new() } else { eng.word_candidates(&run.key.units, seg.start, &here) };
        // Words the user picked before move up (when learning is on).
        for c in raw.iter_mut() {
            c.2 += eng.pick_bonus(&c.1);
        }
        // Current length first, then longer words, then shorter; best score first within each.
        raw.sort_by(|a, b| {
            let rank = |len: usize| if len == cur_len { (0, 0) } else if len > cur_len { (1, usize::MAX - len) } else { (2, usize::MAX - len) };
            rank(a.0).cmp(&rank(b.0)).then(b.2.total_cmp(&a.2))
        });
        // The user's own words and characters first: those starting here, and those that cover
        // the syllable at the cursor but start earlier (選字 when the cursor is on 自). Longest
        // first, then best score.
        let mut user: Vec<(usize, usize, String, f64)> = Vec::new(); // (back, len, text, score)
        if eng.has_user_words() {
            for (len, text, score) in &raw {
                if eng.is_user_word(text) && !user.iter().any(|x| x.0 == 0 && x.1 == *len && x.2 == *text) {
                    user.push((0, *len, text.clone(), *score));
                }
            }
            for s in seg.start.saturating_sub(eng.lex.max_len().saturating_sub(1))..seg.start {
                let back = seg.start - s;
                let ctx = crate::engine::Context::bos();
                for (len, text, score) in eng.word_candidates(&run.key.units, s, &ctx) {
                    if s + len > local && eng.is_user_word(&text) && !user.iter().any(|x| x.0 == back && x.1 == len && x.2 == text) {
                        user.push((back, len, text, score));
                    }
                }
            }
        }
        user.sort_by(|a, b| b.1.cmp(&a.1).then(b.3.total_cmp(&a.3)));
        let mut seen = std::collections::HashSet::new();
        let mut cands: Vec<Cand> = user
            .into_iter()
            .filter(|(back, len, text, _)| seen.insert((*back, *len, self.shown(text))))
            .map(|(back, len, text, _)| Cand { text, len, english: false, number_form: false, emoji: false, back })
            .collect();
        cands.extend(
            raw.into_iter()
                // 臺北 and 台北 are one candidate when both are shown as 台北
                .filter(|(len, text, _)| seen.insert((0, *len, self.shown(text))))
                .map(|(len, text, _)| Cand { text, len, english: false, number_form: false, emoji: false, back: 0 }),
        );
        if self.opts.mixed_english {
            // Short English words that are also valid Bopomofo (so, go, no ...): offer them too.
            let typed: String = (run.first + seg.start..run.first + seg.end)
                .filter_map(|i| match self.items.get(i) {
                    Some(Item::Syl(k)) => Some(k.as_str()),
                    _ => None,
                })
                .collect();
            let word = typed.trim_end_matches(' ');
            let pref = eng.mixed_pref(word);
            if pref == Some(true) || (pref != Some(false) && crate::english::is_short_candidate(word)) {
                let text = if typed.ends_with(' ') { format!("{word} ") } else { word.to_string() };
                // User-preferred short English words rise to slot 1 (right after the #1 Chinese char).
                let slot = if pref == Some(true) { cands.len().min(1) } else { cands.len().min(5) };
                cands.insert(slot, Cand { text, len: cur_len, english: true, number_form: false, emoji: false, back: 0 });
            }
        }
        self.insert_number_candidates(eng, &mut cands, run.first + seg.start, run.first + seg.end, false);
        let here = run.first + seg.start;
        if let Some(Item::Syl(k)) = self.items.get(here).filter(|_| cur_len == 1) {
            if is_literal_punct(k) || (self.lone_key_as_typed(k) && !cands.iter().any(|c| c.text == *k)) {
                // `.` or `s` alone: the key itself is the second choice
                let at = cands.len().min(1);
                cands.insert(at, Cand { text: k.clone(), len: 1, english: true, number_form: false, emoji: false, back: 0 });
            }
        }
        if let Some((a, b, keys)) = self.raw_keys.iter().find(|r| r.0 <= here && here < r.1) {
            // Chinese made from keys first shown as English: turn them back.
            let at = cands.len().min(2);
            cands.insert(at, Cand { text: keys.clone(), len: b - a, english: true, number_form: false, emoji: false, back: here - a });
        }
        if self.opts.emoji {
            // Emoji for the word at the cursor first, then for the other words of the sentence
            // (nearest first). They replace the word at the cursor when chosen.
            let mut order: Vec<usize> = (0..run.best.len()).collect();
            order.sort_by_key(|&i| (i as isize - k as isize).abs());
            let mut emojis: Vec<&str> = Vec::new();
            for i in order {
                for e in crate::emoji::lookup(&run.best[i].text) {
                    if !emojis.contains(e) {
                        emojis.push(e);
                    }
                }
                if emojis.len() >= 6 {
                    break;
                }
            }
            emojis.truncate(6);
            // stable: emoji the user picked before come first
            emojis.sort_by_key(|e| std::cmp::Reverse(eng.pick_count(e)));
            let at = cands.len().min(5); // shown on the first page, under the best words
            for (j, e) in emojis.into_iter().enumerate() {
                cands.insert(at + j, Cand { text: e.to_string(), len: cur_len, english: false, number_form: false, emoji: true, back: 0 });
            }
        }
        let reread = self.reread_syllables(eng, run.first + seg.start);
        self.open_list(cands, run.first + seg.start, reading, reread);
    }

    /// Show the candidate list, with the other reading of digit keys (if any) put in its place.
    fn open_list(&mut self, mut cands: Vec<Cand>, first_item: usize, reading: String, mut reread: Option<Reread>) {
        if cands.is_empty() {
            return;
        }
        if let Some(r) = reread.as_mut() {
            r.idx = r.idx.min(cands.len());
            let number = matches!(r.items.first(), Some(Item::Eng(_)));
            let (text, len) = (r.text.clone(), r.end - r.start + r.tail);
            cands.insert(r.idx, Cand { text, len, english: false, number_form: number, emoji: false, back: first_item.saturating_sub(r.start) });
        }
        self.choosing = Some(Choosing { cands, page: 0, sel: 0, first_item, expanded: false, reading, reread });
    }

    /// `digits` followed by the character `syl` most likely is after a number: 10個.
    fn number_text(&self, eng: &Engine, digits: &str, syl: Syllable) -> Option<String> {
        let c = eng.convert_best_in_context(&[syl], &[], true, &crate::engine::Context::bos())?;
        let head = if self.opts.full_width { to_full_str(digits) } else { digits.to_string() };
        (!c.segments.iter().any(|s| s.unk)).then(|| format!("{head}{}", c.text))
    }

    /// The other reading of digit keys next to the word that starts at item `first`: 半個 offers
    /// 10個, and 10個 offers 半個.
    fn reread_syllables(&self, eng: &Engine, first: usize) -> Option<Reread> {
        if !self.opts.numbers {
            return None;
        }
        [Some(first), first.checked_sub(1)].into_iter().flatten().find_map(|start| {
            let Some(Item::Syl(next)) = self.items.get(start + 1) else { return None };
            if !real_syllable(eng, next) {
                return None;
            }
            let syl = item_syllable(next);
            let done = |idx, text, head: Item, pref| Reread {
                idx,
                text,
                start,
                end: start + 2,
                items: vec![head, Item::Syl(next.clone())],
                tail: 0,
                pref,
            };
            match self.items.get(start)? {
                Item::Syl(k) => {
                    let digits = k.trim_end_matches(' ');
                    if !is_digits(digits) {
                        return None;
                    }
                    let untoned = !k.ends_with(|c| is_terminator(c) || c == '7');
                    // With its tone typed the Chinese is probably meant: further down the list, and
                    // only before a measure word.
                    if !untoned && !eng.starts_measure_word(syl) {
                        return None;
                    }
                    let text = self.number_text(eng, digits, syl)?;
                    let pref = untoned.then(|| (reread_pref_key(digits, next), true));
                    Some(done(if untoned { 1 } else { 4 }, text, Item::Eng(digits.to_string()), pref))
                }
                Item::Eng(d) if is_digits(d) => {
                    let head = parse_stream(&keys_to_bopomofo(d), 0);
                    let [head] = head.as_slice() else { return None };
                    let c = eng.convert(&[*head, syl], 1).into_iter().next()?;
                    // only a real word (大家 for 28家), not two characters that happen to fit
                    if c.segments.len() != 1 || c.segments[0].unk {
                        return None;
                    }
                    let pref = (head.tone() == 0).then(|| (reread_pref_key(d, next), false));
                    Some(done(1, c.text, Item::Syl(d.clone()), pref))
                }
                _ => None,
            }
        })
    }

    /// Like [`Session::reread_syllables`] in toneless mode, where leaving the tone out is normal: the
    /// Chinese stays the default and only the number (one or two digits) is offered.
    fn reread_symbols(&self, eng: &Engine, run: &RunView<StreamToken>, first: usize) -> Option<Reread> {
        let digit = |i: usize| match self.items.get(i) {
            Some(Item::Sym(k)) if i >= run.first && is_digits(k) && k.len() == 1 => Some(k.as_str()),
            _ => None,
        };
        let mut start = first;
        while start > run.first && digit(start - 1).is_some() {
            start -= 1;
        }
        let digits: String = (start..).map_while(digit).collect();
        let end = start + digits.len();
        if !self.opts.numbers || !(1..=2).contains(&digits.len()) || end < first {
            return None;
        }
        let word = run.best.iter().find(|s| run.first + s.start <= end && end < run.first + s.end)?;
        let word_end = run.first + word.end;
        let keys: String = self.items[end..word_end].iter().filter_map(|it| if let Item::Sym(k) = it { Some(k.as_str()) } else { None }).collect();
        let syls = parse_stream(&keys_to_bopomofo(&keys), 0);
        let [syl] = syls.as_slice() else { return None };
        if !eng.starts_measure_word(*syl) {
            return None;
        }
        let text = self.number_text(eng, &digits, *syl)?;
        Some(Reread { idx: 1, text, start, end, items: vec![Item::Eng(digits)], tail: word_end - end, pref: None })
    }

    /// Open the candidate list for a toneless symbol-stream word covering item `f`.
    /// Lists homophones of the current span plus alternative syllable segmentations starting here
    /// (e.g. `是我` or `是` when `gji` was decoded as `說`).
    fn open_choosing_stream(&mut self, eng: &mut Engine, f: usize) {
        let Some(view) = &self.view else { return };
        let Some(run) = view.stream_runs.iter().find(|r| r.has(f)) else {
            return;
        };
        let local = f - run.first;
        let Some(k) = run.best.iter().position(|s| s.start <= local && local < s.end) else {
            return;
        };
        let seg = &run.best[k];
        let reading = if seg.syls.is_empty() {
            String::new()
        } else {
            crate::bopomofo::format_reading(&seg.syls)
        };
        let word_id = |s: &Segment| eng.lex.word_id(&s.text).filter(|&id| id > UNK).unwrap_or(UNK);
        let ctx = if run.first == 0 { self.context.clone() } else { crate::engine::Context::bos() };
        let mut before = vec![ctx.u, ctx.v];
        before.extend(run.best[..k].iter().map(word_id));
        let (u, v) = (before[before.len() - 2], before[before.len() - 1]);
        let here = if k == 0 { ctx } else { crate::engine::Context::words(u, v) };
        let cur_len = seg.end - seg.start;

        let mut raw: Vec<(usize, String, f64)> = eng
            .stream_word_candidates(&run.key.units, seg.start, &here)
            .into_iter()
            .map(|(len, text, score, _)| {
                let s = score + eng.pick_bonus(&text);
                (len, text, s)
            })
            .collect();
        if !seg.unk && !seg.syls.is_empty() && !raw.iter().any(|(len, _, _)| *len == cur_len) {
            for (slen, text, score) in eng.word_candidates(&seg.syls, 0, &here) {
                if let Some(&syl_end) = seg.syl_ends.get(slen.saturating_sub(1)) {
                    let tlen = (run.first + syl_end).saturating_sub(run.first + seg.start);
                    if tlen > 0 {
                        let s = score + eng.pick_bonus(&text);
                        raw.push((tlen, text, s));
                    }
                }
            }
        }
        // Current token span first, then longer spans, then shorter spans (allowing cross-boundary
        // re-segmentation such as picking `是` on `說` to yield `是我`); best score first within each.
        raw.sort_by(|a, b| {
            let rank = |len: usize| if len == cur_len { (0, 0) } else if len > cur_len { (1, usize::MAX - len) } else { (2, usize::MAX - len) };
            rank(a.0).cmp(&rank(b.0)).then(b.2.total_cmp(&a.2))
        });

        let mut user: Vec<(usize, usize, String, f64)> = Vec::new();
        if eng.has_user_words() {
            for (len, text, score) in &raw {
                if eng.is_user_word(text) && !user.iter().any(|x| x.0 == 0 && x.1 == *len && x.2 == *text) {
                    user.push((0, *len, text.clone(), *score));
                }
            }
            let max_back = (eng.lex.max_len().saturating_sub(1) * 3).min(seg.start);
            for s in seg.start.saturating_sub(max_back)..seg.start {
                let back = seg.start - s;
                let ctx = crate::engine::Context::bos();
                for (len, text, score, _) in eng.stream_word_candidates(&run.key.units, s, &ctx) {
                    if s + len > local && eng.is_user_word(&text) && !user.iter().any(|x| x.0 == back && x.1 == len && x.2 == text) {
                        user.push((back, len, text, score));
                    }
                }
            }
        }
        user.sort_by(|a, b| b.1.cmp(&a.1).then(b.3.total_cmp(&a.3)));

        let mut seen = std::collections::HashSet::new();
        let mut cands: Vec<Cand> = user
            .into_iter()
            .filter(|(back, len, text, _)| seen.insert((*back, *len, self.shown(text))))
            .map(|(back, len, text, _)| Cand { text, len, english: false, number_form: false, emoji: false, back })
            .collect();
        cands.extend(
            raw.into_iter()
                .filter(|(len, text, _)| seen.insert((0, *len, self.shown(text))))
                .map(|(len, text, _)| Cand { text, len, english: false, number_form: false, emoji: false, back: 0 }),
        );

        self.insert_number_candidates(eng, &mut cands, run.first + seg.start, run.first + seg.end, true);

        if self.opts.emoji {
            let mut order: Vec<usize> = (0..run.best.len()).collect();
            order.sort_by_key(|&i| (i as isize - k as isize).abs());
            let mut emojis: Vec<&str> = Vec::new();
            for i in order {
                for e in crate::emoji::lookup(&run.best[i].text) {
                    if !emojis.contains(e) {
                        emojis.push(e);
                    }
                }
                if emojis.len() >= 6 {
                    break;
                }
            }
            emojis.truncate(6);
            emojis.sort_by_key(|e| std::cmp::Reverse(eng.pick_count(e)));
            let at = cands.len().min(5);
            for (j, e) in emojis.into_iter().enumerate() {
                cands.insert(at + j, Cand { text: e.to_string(), len: cur_len, english: false, number_form: false, emoji: true, back: 0 });
            }
        }

        let reread = self.reread_symbols(eng, run, run.first + seg.start);
        self.open_list(cands, run.first + seg.start, reading, reread);
    }

    /// Extract pure ASCII digits from a syllable/symbol item (stripping a trailing first-tone Space).
    fn item_pure_digits(&self, idx: usize, is_stream: bool) -> Option<&str> {
        let k = match (is_stream, self.items.get(idx)) {
            (false, Some(Item::Syl(k))) => k.as_str(),
            (true, Some(Item::Sym(k))) => k.as_str(),
            _ => return None,
        };
        let d = k.trim_end_matches(' ');
        is_digits(d).then_some(d)
    }

    /// Offer numeric candidates (and Chinese / formal / grouped / full-width forms) when the
    /// active segment consists purely of top-row digit keys (e.g. `94` = 愛, `18 ` = 八, `10 ` = 班).
    /// Also merges adjacent unpinned pure-digit syllables/symbols (e.g. `94` + `20 ` -> `9420`)
    /// so multi-syllable digit runs can be converted back to a single number in one step.
    fn insert_number_candidates(
        &self,
        eng: &Engine,
        cands: &mut Vec<Cand>,
        seg_first: usize,
        seg_end: usize,
        is_stream: bool,
    ) {
        if !self.opts.numbers || seg_first >= seg_end {
            return;
        }
        let mut seg_digits = String::new();
        for i in seg_first..seg_end {
            let Some(d) = self.item_pure_digits(i, is_stream) else {
                return;
            };
            seg_digits.push_str(d);
        }
        if seg_digits.is_empty() {
            return;
        }
        let cur_len = seg_end - seg_first;

        // Expand across adjacent unpinned pure-digit items to offer a merged number (e.g. 9420).
        let is_pinned = |idx: usize| self.pins.iter().any(|p| p.start <= idx && idx < p.end);
        let mut run_start = seg_first;
        while run_start > 0 && !is_pinned(run_start - 1) && self.item_pure_digits(run_start - 1, is_stream).is_some() {
            run_start -= 1;
        }
        let mut run_end = seg_end;
        while run_end < self.items.len() && !is_pinned(run_end) && self.item_pure_digits(run_end, is_stream).is_some() {
            run_end += 1;
        }
        let merged = if run_start < seg_first || run_end > seg_end {
            let mut full = String::new();
            for i in run_start..run_end {
                if let Some(d) = self.item_pure_digits(i, is_stream) {
                    full.push_str(d);
                }
            }
            (!full.is_empty() && full != seg_digits).then_some((seg_first - run_start, run_end - run_start, full))
        } else {
            None
        };

        let push_forms = |cands: &mut Vec<Cand>, digits: &str, back: usize, len: usize, daily_at: usize, extra_at: usize| {
            let shown_digits = if self.opts.full_width { to_full_str(digits) } else { digits.to_string() };
            let forms = number_forms(digits);
            let mut extra_offset = 0usize;
            for (j, f) in forms.into_iter().filter(|f| f != digits && *f != shown_digits).enumerate() {
                if cands.iter().any(|c| c.text == f && c.back == back && c.len == len) {
                    continue;
                }
                let at = if j == 0 {
                    cands.len().min(daily_at)
                } else {
                    let pos = cands.len().min(extra_at + extra_offset);
                    extra_offset += 1;
                    pos
                };
                cands.insert(at, Cand { text: f, len, english: false, number_form: true, emoji: false, back });
            }
        };

        let seg_pref = eng.mixed_pref(&seg_digits);
        if let Some((m_back, m_len, m_digits)) = merged {
            let m_pref = eng.mixed_pref(&m_digits);
            let merged_first = m_pref == Some(true) || (seg_pref != Some(true) && run_start == 0);
            if merged_first {
                let m_slot = if m_pref == Some(false) { cands.len().min(5) } else { cands.len().min(1) };
                cands.insert(m_slot, Cand { text: m_digits.clone(), len: m_len, english: true, number_form: false, emoji: false, back: m_back });
                let s_slot = if seg_pref == Some(false) { cands.len().min(6) } else { cands.len().min(m_slot + 1) };
                cands.insert(s_slot, Cand { text: seg_digits.clone(), len: cur_len, english: true, number_form: false, emoji: false, back: 0 });
                push_forms(cands, &m_digits, m_back, m_len, s_slot + 1, 6);
            } else {
                let s_slot = if seg_pref == Some(false) { cands.len().min(5) } else { cands.len().min(1) };
                cands.insert(s_slot, Cand { text: seg_digits.clone(), len: cur_len, english: true, number_form: false, emoji: false, back: 0 });
                let m_slot = if m_pref == Some(false) { cands.len().min(6) } else { cands.len().min(s_slot + 1) };
                cands.insert(m_slot, Cand { text: m_digits.clone(), len: m_len, english: true, number_form: false, emoji: false, back: m_back });
                push_forms(cands, &seg_digits, 0, cur_len, m_slot + 1, 6);
            }
        } else {
            let slot = if seg_pref == Some(false) { cands.len().min(5) } else { cands.len().min(1) };
            cands.insert(slot, Cand { text: seg_digits.clone(), len: cur_len, english: true, number_form: false, emoji: false, back: 0 });
            push_forms(cands, &seg_digits, 0, cur_len, slot + 1, 5);
        }
    }

    fn select(&mut self, eng: &mut Engine, idx: usize) {
        let Some(mut ch) = self.choosing.take() else { return };
        if let Some(r) = ch.reread.take_if(|r| r.idx == idx) {
            self.apply_reread(eng, r);
            return;
        }
        let Some(c) = ch.cands.get(idx) else { return };
        if c.english || c.number_form {
            // F1: remember alphabetic short English words and pure numbers chosen from the list.
            let w = c.text.trim();
            if c.english && !w.is_empty() && (w.chars().all(|ch| ch.is_ascii_alphabetic()) || is_digits(w)) {
                eng.record_mixed_pref(w, true);
            }
            // Replace the covered syllables/symbols with the English/number item (or Punct for derived number forms).
            let first = ch.first_item.saturating_sub(c.back);
            for _ in 0..c.len.min(self.items.len().saturating_sub(first)) {
                self.items.remove(first);
                self.pins_remove(first);
            }
            self.pins_insert(first);
            let item = if c.number_form {
                Item::Punct(c.text.clone())
            } else {
                Item::Eng(c.text.clone())
            };
            self.items.insert(first, item);
            self.cursor = first + 1;
            return;
        }
        eng.record_pick(&c.text);
        let first = ch.first_item.saturating_sub(c.back);
        let (start, end) = (first, (first + c.len).min(self.items.len()));
        self.pins.retain(|p| p.end <= start || end <= p.start);
        self.pins.push(Pin { start, end, text: c.text.clone(), from_reconvert: false });
        self.cursor = end;
    }

    fn apply_reread(&mut self, eng: &mut Engine, r: Reread) {
        if let Some((keys, number)) = &r.pref {
            eng.record_mixed_pref(keys, *number);
        }
        // The keys as typed stay in the list.
        let raw = self.raw_keys.iter().find(|k| k.0 == r.start && k.1 == r.end).cloned();
        for _ in r.start..r.end {
            self.items.remove(r.start);
            self.pins_remove(r.start);
        }
        let mut at = r.start;
        for it in r.items {
            self.pins_insert(at);
            self.items.insert(at, it);
            at += 1;
        }
        self.raw_keys.extend(raw.filter(|k| k.1 == at));
        self.cursor = at + r.tail;
        self.eng_item = None;
    }

    /// Expand the candidate list into a grid, or back (Tab, or the window's expand button).
    pub fn toggle_grid(&mut self, _eng: &mut Engine) -> bool {
        if self.choosing.is_none() {
            return false;
        }
        let pp = self.per_page();
        let cols = pp.min(6);
        let ch = self.choosing.as_mut().unwrap();
        let ps_old = if ch.expanded { cols * GRID_ROWS } else { pp };
        let global = ch.page * ps_old + ch.sel;
        ch.expanded = !ch.expanded;
        let ps_new = if ch.expanded { cols * GRID_ROWS } else { pp };
        ch.page = global / ps_new;
        ch.sel = global % ps_new;
        true
    }

    fn dispatch_grid(&mut self, eng: &mut Engine, key: Key, shift: bool) -> bool {
        let (cols, ps) = (self.grid_cols(), self.page_size());
        let (len, page, sel) = {
            let c = self.choosing.as_ref().unwrap();
            (c.cands.len(), c.page, c.sel)
        };
        let pages = len.div_ceil(ps).max(1);
        let on_page = ps.min(len.saturating_sub(page * ps)).max(1);
        let grid_keys = &self.opts.select_keys[..cols.min(self.opts.select_keys.len())];
        let set = |s: &mut Self, page: usize, sel: usize| {
            let c = s.choosing.as_mut().unwrap();
            c.page = page;
            c.sel = sel;
        };
        match key {
            Key::Char(' ') if shift => return false,
            Key::Char(c) if !shift && grid_keys.contains(&c) => {
                let k = grid_keys.iter().position(|&x| x == c).unwrap();
                let idx = page * ps + (sel / cols) * cols + k;
                if idx < len {
                    self.select(eng, idx);
                }
            }
            Key::Right => set(self, page, (sel + 1) % on_page),
            Key::Left => set(self, page, (sel + on_page - 1) % on_page),
            Key::Down => {
                if sel + cols < on_page {
                    set(self, page, sel + cols);
                } else {
                    let np = (page + 1) % pages;
                    let n = ps.min(len.saturating_sub(np * ps)).max(1);
                    set(self, np, (sel % cols).min(n - 1));
                }
            }
            Key::Up => {
                if sel >= cols {
                    set(self, page, sel - cols);
                } else {
                    let np = (page + pages - 1) % pages;
                    let n = ps.min(len.saturating_sub(np * ps)).max(1);
                    let last_row = (n - 1) / cols;
                    set(self, np, (last_row * cols + sel % cols).min(n - 1));
                }
            }
            Key::Char(' ') => {
                self.choosing = None;
                return self.space_after_list();
            }
            Key::PageDown => set(self, (page + 1) % pages, 0),
            Key::PageUp => set(self, (page + pages - 1) % pages, 0),
            Key::Enter => self.select(eng, page * ps + sel),
            Key::Tab | Key::Esc => {
                self.toggle_grid(eng);
            }
            _ => {
                self.choosing = None;
                return self.dispatch_normal(eng, key, shift);
            }
        }
        true
    }

    fn dispatch_choosing(&mut self, eng: &mut Engine, key: Key, shift: bool) -> bool {
        if self.choosing.as_ref().is_some_and(|c| c.expanded) {
            return self.dispatch_grid(eng, key, shift);
        }
        if key == Key::Tab {
            return self.toggle_grid(eng);
        }
        let pp = self.per_page();
        let (len, page, sel) = {
            let c = self.choosing.as_ref().unwrap();
            (c.cands.len(), c.page, c.sel)
        };
        let pages = len.div_ceil(pp).max(1);
        let on_page = pp.min(len.saturating_sub(page * pp)).max(1);
        let active_keys = &self.opts.select_keys[..on_page.min(self.opts.select_keys.len())];
        match key {
            Key::Char(c) if !shift && active_keys.contains(&c) => {
                let k = active_keys.iter().position(|&x| x == c).unwrap();
                let row = self.keyed_row(self.choosing.as_ref().unwrap(), pp, k);
                if row < on_page {
                    let idx = page * pp + row;
                    if idx < len {
                        self.select(eng, idx);
                    }
                }
                true
            }
            Key::Char(' ') if !shift => {
                self.choosing = None;
                self.space_after_list()
            }
            Key::Down => {
                self.choosing.as_mut().unwrap().sel = (sel + 1) % on_page;
                true
            }
            Key::Up => {
                self.choosing.as_mut().unwrap().sel = (sel + on_page - 1) % on_page;
                true
            }
            Key::Right | Key::PageDown => {
                let ch = self.choosing.as_mut().unwrap();
                ch.page = (page + 1) % pages;
                ch.sel = 0;
                true
            }
            Key::Left | Key::PageUp => {
                let ch = self.choosing.as_mut().unwrap();
                ch.page = (page + pages - 1) % pages;
                ch.sel = 0;
                true
            }
            Key::Enter => {
                self.select(eng, page * pp + sel);
                true
            }
            Key::Esc => {
                self.choosing = None;
                true
            }
            _ => {
                // Anything else closes the list and acts normally (typing on, Backspace, ...).
                self.choosing = None;
                self.dispatch_normal(eng, key, shift)
            }
        }
    }

    // -------------------------------------------------------------- rendering

    fn refresh(&mut self, eng: &Engine) {
        self.view = if self.is_composing() { Some(self.render(eng)) } else { None };
    }

    /// The pins inside the items `[first, end)`, relative to `first`.
    fn run_pins(&self, first: usize, end: usize) -> Vec<RunPin> {
        self.pins.iter().filter(|p| p.start >= first && p.end <= end).map(|p| (p.start - first, p.end - first, p.text.clone())).collect()
    }

    /// Convert the run `units` that starts at item `first`: taken from `prev` (the runs shown before
    /// this key) when nothing it depends on changed, and piece by piece when it is long.
    /// `convert(units, pins, after a number, context)` converts at once.
    #[allow(clippy::too_many_arguments)]
    fn convert_run<U: Clone + PartialEq>(
        &self,
        eng: &Engine,
        eng_sig: &EngineRenderSig,
        size: &Pieces,
        windows: &std::cell::RefCell<Decoded<RunCacheKey<U>, Vec<Segment>>>,
        prev: &[RunView<U>],
        first: usize,
        units: Vec<U>,
        pins: Vec<RunPin>,
        convert: impl Fn(&[U], &[RunPin], bool, &crate::engine::Context) -> Vec<Segment>,
    ) -> RunView<U> {
        // right after a typed or converted number, measure words come first (30個, 2025年, 十個)
        let after_number =
            self.opts.numbers && first.checked_sub(1).and_then(|j| self.items.get(j)).is_some_and(item_is_number);
        let ctx = if first == 0 { self.context.clone() } else { crate::engine::Context::bos() };
        let key_for = |units: Vec<U>, pins: Vec<RunPin>, after_number: bool, ctx: &crate::engine::Context| RunCacheKey {
            units,
            pins,
            after_number,
            ctx_u: ctx.u,
            ctx_v: ctx.v,
            ctx_neural: ctx.neural().to_string(),
            eng: eng_sig.clone(),
        };
        let n = units.len();
        let key = key_for(units, pins, after_number, &ctx);
        let (best, cuts) = if let Some(hit) = prev.iter().find(|r| r.key == key) {
            (hit.best.clone(), hit.cuts.clone())
        } else if n > size.whole {
            let before = prev
                .iter()
                .find(|r| {
                    let k = &r.key;
                    r.first == first
                        && k.units.len() > size.whole
                        && (k.after_number, k.ctx_u, k.ctx_v) == (after_number, ctx.u, ctx.v)
                        && k.ctx_neural == ctx.neural()
                        && k.eng.same_settings(eng_sig)
                })
                .map(|r| Before { units: &r.key.units, pins: &r.key.pins, best: &r.best, cuts: &r.cuts });
            let mut windows = windows.borrow_mut();
            decode_pieces(size, &key.units, &key.pins, before, |from, to, words| {
                let ctx = piece_context(eng, &ctx, from, words);
                let (units, pins, after_number) = (&key.units[from..to], pins_within(&key.pins, from, to), after_number && from == 0);
                windows.get_or(key_for(units.to_vec(), pins.clone(), after_number, &ctx), || convert(units, &pins, after_number, &ctx))
            })
        } else {
            let best = convert(&key.units, &key.pins, after_number, &ctx);
            if n == size.window {
                windows.borrow_mut().get_or(key.clone(), || best.clone());
            }
            (best, vec![n])
        };
        RunView { first, best, cuts, raw_text: None, key }
    }

    fn render(&self, eng: &Engine) -> View {
        // Split into runs of syllables (`Item::Syl`) and toneless symbol streams (`Item::Sym`).
        // Reuse decoded segments from `self.view` for any run whose inputs, pins, context, and
        // engine state signature are unchanged (eliminates redundant Viterbi + neural reranking).
        let eng_sig = EngineRenderSig::of(eng);
        let mut runs: Vec<RunView<Syllable>> = Vec::new();
        let mut stream_runs: Vec<RunView<StreamToken>> = Vec::new();
        let mut i = 0;
        while i < self.items.len() {
            let first = i;
            if let Item::Syl(_) = self.items[i] {
                let mut input = Vec::new();
                while let Some(Item::Syl(k)) = self.items.get(i) {
                    input.push(item_syllable(k));
                    i += 1;
                }
                let mut pins = self.run_pins(first, i);
                // A single character typed alone defaults to the user's own character for that
                // syllable, else to the one the user last chose for it.
                if input.len() == 1 && pins.is_empty() {
                    if let Some(t) = eng.user_char(input[0]).or_else(|| eng.last_choice(input[0])) {
                        pins.push((0, 1, t.to_string()));
                    }
                }
                let prev = self.view.as_ref().map_or(&[][..], |v| &v.runs);
                runs.push(self.convert_run(eng, &eng_sig, &SYL_PIECES, &self.decoded, prev, first, input, pins, |input, pins, after_number, ctx| {
                    eng.convert_best_in_context(input, pins, after_number, ctx).map(|c| c.segments).unwrap_or_default()
                }));
            } else if let Item::Sym(_) = self.items[i] {
                let mut tokens = Vec::new();
                while let Some(Item::Sym(k)) = self.items.get(i) {
                    if let Some(tok) = sym_to_token(k) {
                        tokens.push(tok);
                    }
                    i += 1;
                }
                let pins = self.run_pins(first, i);
                let has_pins = !pins.is_empty();
                let prev = self.view.as_ref().map_or(&[][..], |v| &v.stream_runs);
                let mut run = self.convert_run(eng, &eng_sig, &SYM_PIECES, &self.decoded_stream, prev, first, tokens, pins, |tokens, pins, after_number, ctx| {
                    let convert = |pins: &[RunPin]| eng.convert_stream_best_in_context(tokens, pins, after_number, ctx).map(|c| c.segments);
                    let words = convert(pins).unwrap_or_default();
                    // A single decoded syllable typed alone defaults to user_char / last_choice.
                    if let ([w], true) = (words.as_slice(), pins.is_empty()) {
                        if !w.unk && w.syls.len() == 1 && w.start == 0 && w.end == tokens.len() {
                            let own = eng.user_char(w.syls[0]).or_else(|| eng.last_choice(w.syls[0]));
                            if let Some(own) = own.and_then(|t| convert(&[(0, tokens.len(), t.to_string())])) {
                                return own;
                            }
                        }
                    }
                    words
                });
                // Show standalone untoned pure-digit Sym runs (and a lone letter or punctuation key) as typed in
                // the preedit, like `pending_as_typed`, until another key, tone, pin, or candidate
                // menu joins them.
                let standalone_run = first == 0
                    || !matches!(self.items.get(first - 1), Some(Item::Syl(_) | Item::Sym(_)));
                let as_typed = self.pending.is_empty() && self.choosing.is_none() && !has_pins && standalone_run;
                run.raw_text = if let Some(Item::Sym(k)) =
                    self.items.get(first).filter(|it| as_typed && i == first + 1 && matches!(it, Item::Sym(k) if self.lone_key_as_typed(k)))
                {
                    Some(k.clone())
                } else if as_typed
                    && self.opts.numbers
                    && self.opts.alnum_first
                    && self.items[first..i].iter().all(|it| matches!(it, Item::Sym(k) if sym_is_digit_untoned(k)))
                {
                    let d: String = self.items[first..i]
                        .iter()
                        .filter_map(|it| match it {
                            Item::Sym(k) => sym_digit_str(k),
                            _ => None,
                        })
                        .collect();
                    (!d.is_empty()).then_some(d)
                } else {
                    None
                };
                stream_runs.push(run);
            } else {
                i += 1;
            }
        }

        // Display units in item order, with per-character item end boundaries.
        let mut units: Vec<Unit> = Vec::new();
        for run in &runs {
            for s in &run.best {
                let start = run.first + s.start;
                let end = run.first + s.end;
                let syl_ends = if s.text.chars().count() == end - start {
                    (start + 1..=end).collect()
                } else {
                    vec![end]
                };
                units.push(Unit { start, end, text: s.text.clone(), syl_ends });
            }
        }
        for run in &stream_runs {
            if let Some(raw) = &run.raw_text {
                let text = if self.opts.full_width { to_full_str(raw) } else { raw.clone() };
                let end = run.end();
                let syl_ends = (run.first + 1..=end).collect();
                units.push(Unit { start: run.first, end, text, syl_ends });
                continue;
            }
            for s in &run.best {
                let start = run.first + s.start;
                let end = run.first + s.end;
                let syl_ends = if !s.syl_ends.is_empty() && s.text.chars().count() == s.syl_ends.len() {
                    s.syl_ends.iter().map(|&e| run.first + e).collect()
                } else {
                    vec![end]
                };
                units.push(Unit { start, end, text: s.text.clone(), syl_ends });
            }
        }
        for (idx, it) in self.items.iter().enumerate() {
            match it {
                Item::Punct(p) => units.push(Unit { start: idx, end: idx + 1, text: p.clone(), syl_ends: vec![idx + 1] }),
                Item::Eng(p) => {
                    let text = if self.opts.full_width { to_full_str(p) } else { p.clone() };
                    units.push(Unit { start: idx, end: idx + 1, text, syl_ends: vec![idx + 1] });
                }
                Item::Syl(_) | Item::Sym(_) => {}
            }
        }
        units.sort_by_key(|u| u.start);

        let mut char_stops = Vec::with_capacity(self.items.len() + 1);
        char_stops.push(0);
        for u in &units {
            char_stops.push(u.start);
            char_stops.extend_from_slice(&u.syl_ends);
            char_stops.push(u.end);
        }
        char_stops.push(self.items.len());
        char_stops.sort_unstable();
        char_stops.dedup();

        // Text before / after the cursor.
        let mut before = String::new();
        let mut after = String::new();
        for u in &units {
            if u.end <= self.cursor {
                before.push_str(&u.text);
            } else if u.start >= self.cursor {
                after.push_str(&u.text);
            } else {
                // cursor inside a multi-character word
                let chars: Vec<char> = u.text.chars().collect();
                if chars.len() == u.syl_ends.len() {
                    let k = u.syl_ends.iter().filter(|&&se| se <= self.cursor).count();
                    before.extend(&chars[..k]);
                    after.extend(&chars[k..]);
                } else {
                    before.push_str(&u.text);
                }
            }
        }
        let (before, after) = (self.shown(&before), self.shown(&after));
        // Plan A: show digits / a lone letter or mark as typed until another key combines them into a
        // Chinese syllable.
        let pend = if self.pending_as_typed() {
            if self.opts.full_width { to_full_str(&self.pending) } else { self.pending.clone() }
        } else {
            keys_to_bopomofo(&self.pending)
        };
        let cursor_u16 = before.encode_utf16().count() + pend.encode_utf16().count();
        View { text: format!("{before}{pend}{after}"), cursor_u16, runs, stream_runs, units, char_stops }
    }
}

/// Undo Word-style "capitalize the first letter of each sentence" on keys typed in the wrong
/// mode: `Su3cl3` was really `su3cl3`. Only a word at the start of the text or after `.`/`!`/`?`
/// and a space is touched, only when its first letter is its only capital, and never when the
/// word is a known English word (`Apple`, `Hello` stay as typed).
fn undo_auto_capitalization(eng: &Engine, text: &str) -> String {
    let mut chars: Vec<char> = text.chars().collect();
    let mut i = 0;
    let mut sentence_start = true;
    while i < chars.len() {
        if chars[i] == ' ' {
            i += 1;
            continue;
        }
        let mut j = i;
        while j < chars.len() && chars[j] != ' ' {
            j += 1;
        }
        if sentence_start && chars[i].is_ascii_uppercase() && !chars[i + 1..j].iter().any(|c| c.is_ascii_uppercase()) {
            let word: String = chars[i..j].iter().collect();
            let english = word.chars().all(|c| c.is_ascii_alphabetic()) && eng.is_known_english(&word.to_ascii_lowercase());
            if !english && j - i > 1 {
                chars[i] = chars[i].to_ascii_lowercase();
            }
        }
        sentence_start = j < chars.len() && j > i && matches!(chars[j - 1], '.' | '!' | '?');
        i = j;
    }
    chars.into_iter().collect()
}
