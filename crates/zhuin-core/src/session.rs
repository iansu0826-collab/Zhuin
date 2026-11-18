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

use crate::bopomofo::{parse_stream, Syllable};
use crate::engine::{Engine, Segment};
use crate::keyboard::{dachen_key, keys_to_bopomofo};
use crate::lexicon::{BOS, UNK};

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
}

impl Default for Options {
    fn default() -> Self {
        Options {
            select_keys: "123456789".chars().collect(),
            per_page: 9,
            commit_on_punct: true,
            chinese_punct: true,
            max_items: 40,
        }
    }
}

#[derive(Clone, Debug)]
enum Item {
    /// Typed keys of one finished syllable, e.g. `"su3"`.
    Syl(String),
    Punct(String),
}

#[derive(Clone, Debug)]
struct Pin {
    start: usize,
    end: usize,
    text: String,
}

#[derive(Clone, Debug)]
pub struct Cand {
    pub text: String,
    /// Number of syllables the word covers.
    pub len: usize,
}

#[derive(Debug)]
struct Choosing {
    cands: Vec<Cand>,
    page: usize,
    sel: usize,
    /// Global item index where the candidates' words start.
    first_item: usize,
}

struct RunView {
    first: usize,
    input: Vec<Syllable>,
    best: Vec<Segment>,
}

struct View {
    text: String,
    cursor_u16: usize,
    runs: Vec<RunView>,
}

#[derive(Default)]
pub struct Session {
    opts: Options,
    items: Vec<Item>,
    pending: String,
    cursor: usize,
    pins: Vec<Pin>,
    choosing: Option<Choosing>,
    commit: String,
    view: Option<View>,
}

/// Chinese punctuation for a key (+ shift), if any.
pub fn punct_for(c: char, shift: bool) -> Option<&'static str> {
    Some(match (c, shift) {
        (',', true) => "，",
        ('.', true) => "。",
        ('/', true) => "？",
        (';', true) => "：",
        ('1', true) => "！",
        ('9', true) => "（",
        ('0', true) => "）",
        ('-', true) => "——",
        ('[', false) => "「",
        ('[', true) => "『",
        (']', false) => "」",
        (']', true) => "』",
        ('\\', false) => "、",
        ('`', true) => "～",
        _ => return None,
    })
}

fn is_terminator(c: char) -> bool {
    matches!(c, ' ' | '3' | '4' | '6')
}

fn item_syllable(keys: &str) -> Syllable {
    parse_stream(&keys_to_bopomofo(keys), 0).first().copied().unwrap_or_default()
}

impl Session {
    pub fn new() -> Self {
        Session { opts: Options::default(), ..Default::default() }
    }

    pub fn options(&self) -> &Options {
        &self.opts
    }
    pub fn set_options(&mut self, opts: Options) {
        self.opts = opts;
    }

    pub fn is_composing(&self) -> bool {
        !self.items.is_empty() || !self.pending.is_empty()
    }
    pub fn is_choosing(&self) -> bool {
        self.choosing.is_some()
    }

    /// Text that should be inserted into the application; clears it.
    pub fn take_commit(&mut self) -> String {
        std::mem::take(&mut self.commit)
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

    fn per_page(&self) -> usize {
        self.opts.per_page.min(self.opts.select_keys.len()).max(1)
    }

    /// Candidates on the current page as `(select key, text)`.
    pub fn page_candidates(&self) -> Vec<(char, &str)> {
        let Some(ch) = &self.choosing else { return Vec::new() };
        let pp = self.per_page();
        ch.cands
            .iter()
            .skip(ch.page * pp)
            .take(pp)
            .enumerate()
            .map(|(i, c)| (self.opts.select_keys[i], c.text.as_str()))
            .collect()
    }
    /// Highlighted row within the current page.
    pub fn selected(&self) -> usize {
        self.choosing.as_ref().map_or(0, |c| c.sel)
    }
    pub fn page(&self) -> usize {
        self.choosing.as_ref().map_or(0, |c| c.page)
    }
    pub fn page_count(&self) -> usize {
        let pp = self.per_page();
        self.choosing.as_ref().map_or(0, |c| (c.cands.len() + pp - 1) / pp)
    }

    /// Discard everything (Esc, or when the focus moves and nothing should be kept).
    pub fn reset(&mut self) {
        self.items.clear();
        self.pending.clear();
        self.cursor = 0;
        self.pins.clear();
        self.choosing = None;
        self.view = None;
    }

    /// Commit whatever is in the buffer (e.g. on focus loss).
    pub fn flush(&mut self, eng: &mut Engine) {
        if self.is_composing() {
            self.commit_all(eng);
        }
    }

    /// Would [`Session::handle_key`] consume this key right now? (No side effects.)
    /// While composing every key is taken; when idle only keys that start
    /// Bopomofo input or type Chinese punctuation are.
    pub fn would_handle(&self, key: Key, shift: bool) -> bool {
        if self.is_composing() || self.choosing.is_some() {
            return true;
        }
        match key {
            Key::Char(' ') => false,
            Key::Char(c) => {
                (!shift && dachen_key(c).is_some()) || (self.opts.chinese_punct && punct_for(c, shift).is_some())
            }
            _ => false,
        }
    }

    /// Process a key. Returns true if the key was consumed; if false the
    /// application should handle it (any text in [`Session::take_commit`]
    /// must be inserted first).
    pub fn handle_key(&mut self, eng: &mut Engine, key: Key, shift: bool) -> bool {
        let handled = if self.choosing.is_some() {
            self.dispatch_choosing(eng, key, shift)
        } else {
            self.dispatch_normal(eng, key, shift)
        };
        self.refresh(eng);
        handled
    }

    // ------------------------------------------------------------ normal mode

    fn dispatch_normal(&mut self, eng: &mut Engine, key: Key, shift: bool) -> bool {
        let composing = self.is_composing();
        match key {
            Key::Char(' ') if shift => false,
            Key::Char(' ') => {
                if !composing {
                    return false;
                }
                if self.pending.is_empty() {
                    self.open_choosing(eng);
                } else {
                    self.type_key(' ');
                }
                true
            }
            Key::Char(c) => {
                if !shift && dachen_key(c).is_some() {
                    self.type_key(c);
                    return true;
                }
                if self.opts.chinese_punct {
                    if let Some(p) = punct_for(c, shift) {
                        self.punct(eng, p);
                        return true;
                    }
                }
                if composing {
                    self.commit_all(eng);
                }
                false
            }
            _ if !composing => false,
            Key::Enter => {
                self.commit_all(eng);
                true
            }
            Key::Esc => {
                self.reset();
                true
            }
            Key::Backspace => {
                if !self.pending.is_empty() {
                    self.pending.pop();
                } else if self.cursor > 0 {
                    self.items.remove(self.cursor - 1);
                    self.cursor -= 1;
                    self.pins.clear();
                }
                true
            }
            Key::Delete => {
                if self.pending.is_empty() && self.cursor < self.items.len() {
                    self.items.remove(self.cursor);
                    self.pins.clear();
                }
                true
            }
            Key::Left => {
                self.finalize_pending();
                self.cursor = self.cursor.saturating_sub(1);
                true
            }
            Key::Right => {
                self.finalize_pending();
                self.cursor = (self.cursor + 1).min(self.items.len());
                true
            }
            Key::Home => {
                self.finalize_pending();
                self.cursor = 0;
                true
            }
            Key::End => {
                self.finalize_pending();
                self.cursor = self.items.len();
                true
            }
            Key::Down => {
                self.open_choosing(eng);
                true
            }
            Key::Up | Key::PageUp | Key::PageDown => true,
        }
    }

    fn type_key(&mut self, c: char) {
        if self.pending.is_empty() && matches!(c, '3' | '4' | '6' | ' ') {
            return; // stray tone / space with nothing to attach to
        }
        if self.items.len() >= self.opts.max_items {
            return;
        }
        let mut test = self.pending.clone();
        test.push(c);
        if parse_stream(&keys_to_bopomofo(&test), 0).len() >= 2 {
            // `c` cannot extend the current syllable: it starts a new one.
            self.finalize_pending();
            self.pending = c.to_string();
        } else {
            self.pending = test;
        }
        if is_terminator(c) || (c == '7' && self.pending.len() > 1) {
            self.finalize_pending();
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
        self.items.insert(self.cursor, Item::Syl(p));
        self.cursor += 1;
        self.pins.clear();
    }

    fn punct(&mut self, eng: &mut Engine, p: &str) {
        if !self.is_composing() {
            self.commit.push_str(p);
            return;
        }
        self.finalize_pending();
        self.items.insert(self.cursor, Item::Punct(p.to_string()));
        self.cursor += 1;
        self.pins.clear();
        if self.opts.commit_on_punct {
            self.commit_all(eng);
        }
    }

    fn commit_all(&mut self, eng: &mut Engine) {
        self.finalize_pending();
        self.refresh(eng);
        if let Some(v) = self.view.take() {
            for run in &v.runs {
                let words: Vec<&str> = run.best.iter().map(|s| s.text.as_str()).collect();
                eng.learn(&words);
            }
            self.commit.push_str(&v.text);
        }
        self.reset();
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
        if matches!(self.items[f], Item::Punct(_)) {
            if f > 0 && matches!(self.items[f - 1], Item::Syl(_)) {
                f -= 1;
            } else {
                return;
            }
        }
        let Some(view) = &self.view else { return };
        let Some(run) = view.runs.iter().find(|r| r.first <= f && f < r.first + r.input.len()) else {
            return;
        };
        let local = f - run.first;
        let Some(k) = run.best.iter().position(|s| s.start <= local && local < s.end) else {
            return;
        };
        let seg = &run.best[k];
        if seg.unk {
            return;
        }
        let word_id = |s: &Segment| eng.lex.word_id(&s.text).filter(|&id| id > UNK).unwrap_or(UNK);
        let v = if k >= 1 { word_id(&run.best[k - 1]) } else { BOS };
        let u = if k >= 2 { word_id(&run.best[k - 2]) } else { BOS };
        let cur_len = seg.end - seg.start;

        let mut raw = eng.word_candidates(&run.input, seg.start, (u, v));
        // Current length first, then longer words, then shorter; best score first within each.
        raw.sort_by(|a, b| {
            let rank = |len: usize| if len == cur_len { (0, 0) } else if len > cur_len { (1, usize::MAX - len) } else { (2, usize::MAX - len) };
            rank(a.0).cmp(&rank(b.0)).then(b.2.total_cmp(&a.2))
        });
        let mut seen = std::collections::HashSet::new();
        let cands: Vec<Cand> = raw
            .into_iter()
            .filter(|(len, text, _)| seen.insert((*len, text.clone())))
            .map(|(len, text, _)| Cand { text, len })
            .collect();
        if cands.is_empty() {
            return;
        }
        self.choosing = Some(Choosing { cands, page: 0, sel: 0, first_item: run.first + seg.start });
    }

    fn select(&mut self, idx: usize) {
        let Some(ch) = self.choosing.take() else { return };
        let Some(c) = ch.cands.get(idx) else { return };
        let (start, end) = (ch.first_item, (ch.first_item + c.len).min(self.items.len()));
        self.pins.retain(|p| p.end <= start || end <= p.start);
        self.pins.push(Pin { start, end, text: c.text.clone() });
        self.cursor = end;
    }

    fn dispatch_choosing(&mut self, eng: &mut Engine, key: Key, shift: bool) -> bool {
        let pp = self.per_page();
        let (len, page, sel) = {
            let c = self.choosing.as_ref().unwrap();
            (c.cands.len(), c.page, c.sel)
        };
        let pages = (len + pp - 1) / pp;
        let on_page = pp.min(len - page * pp);
        match key {
            Key::Char(c) if !shift && self.opts.select_keys.contains(&c) => {
                let k = self.opts.select_keys.iter().position(|&x| x == c).unwrap();
                let idx = page * pp + k;
                if idx < len {
                    self.select(idx);
                }
                true
            }
            Key::Char(' ') if !shift => {
                let ch = self.choosing.as_mut().unwrap();
                ch.page = (page + 1) % pages;
                ch.sel = 0;
                true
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
                self.select(page * pp + sel);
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

    fn render(&self, eng: &Engine) -> View {
        // Split into runs of syllables separated by punctuation.
        let mut runs: Vec<RunView> = Vec::new();
        let mut i = 0;
        while i < self.items.len() {
            if let Item::Syl(_) = self.items[i] {
                let first = i;
                let mut input = Vec::new();
                while let Some(Item::Syl(k)) = self.items.get(i) {
                    input.push(item_syllable(k));
                    i += 1;
                }
                let pins: Vec<(usize, usize, String)> = self
                    .pins
                    .iter()
                    .filter(|p| p.start >= first && p.end <= i)
                    .map(|p| (p.start - first, p.end - first, p.text.clone()))
                    .collect();
                let best = eng.convert_pinned(&input, 1, &pins).into_iter().next().map(|c| c.segments).unwrap_or_default();
                runs.push(RunView { first, input, best });
            } else {
                i += 1;
            }
        }

        // Display units: (first item, end item, text) in order.
        let mut units: Vec<(usize, usize, String)> = Vec::new();
        for run in &runs {
            for s in &run.best {
                units.push((run.first + s.start, run.first + s.end, s.text.clone()));
            }
        }
        for (idx, it) in self.items.iter().enumerate() {
            if let Item::Punct(p) = it {
                units.push((idx, idx + 1, p.clone()));
            }
        }
        units.sort_by_key(|u| u.0);

        // Text before the cursor.
        let mut before = String::new();
        let mut after = String::new();
        for (s, e, t) in &units {
            if *e <= self.cursor {
                before.push_str(t);
            } else if *s >= self.cursor {
                after.push_str(t);
            } else {
                // cursor inside a multi-syllable word
                let chars: Vec<char> = t.chars().collect();
                if chars.len() == e - s {
                    before.extend(&chars[..self.cursor - s]);
                    after.extend(&chars[self.cursor - s..]);
                } else {
                    before.push_str(t);
                }
            }
        }
        let pend = keys_to_bopomofo(&self.pending);
        let cursor_u16 = before.encode_utf16().count() + pend.encode_utf16().count();
        View { text: format!("{before}{pend}{after}"), cursor_u16, runs }
    }
}
