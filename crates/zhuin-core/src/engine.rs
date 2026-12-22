//! Sentence-level conversion: lattice over lexicon matches + beam search
//! scored by the bigram language model.

use crate::bopomofo::Syllable;
use crate::lexicon::{Lexicon, BOS, UNK};
use crate::lm::Lm;
use std::collections::{HashMap, HashSet};
use std::io::{self, BufRead, Write};

#[derive(Clone, Debug)]
pub struct Options {
    /// Max different (last two words) kept per position.
    pub beam: usize,
    /// Penalty for emitting raw Bopomofo when no word matches.
    pub unk_penalty: f64,
    /// Pseudo-count added when the user commits a word / word pair.
    pub user_weight: f64,
    /// Weight of an extra common-word preference: each word's score gets
    /// `prior_gamma * ln(share of the word-frequency prior)`. 0 disables it.
    pub prior_gamma: f64,
    /// Inputs of at most `short_len` syllables carry almost no context, so they use this
    /// (larger) weight instead of `prior_gamma`.
    pub prior_gamma_short: f64,
    pub short_len: usize,
    /// A light-tone reading (這個 ˙ㄍㄜ) also matches the other typed tones, at a cost.
    pub light_tone_lenient: bool,
    /// Fuzzy sounds (bit mask, see `FUZZY_*`): a syllable also matches its counterpart, at a cost.
    pub fuzzy: u8,
    /// Adjacent-key typos: one symbol of a syllable typed with a neighbouring key of the same kind
    /// (ㄎ for ㄋ: d is next to s) also matches, once per word, at a cost.
    pub typo: bool,
    /// Cost (ln) of a typo when the typed syllable is a real one (ㄌㄧˇ: maybe meant); for a
    /// single character in an input of at most `short_len` syllables `1 + prior_gamma_short` times
    /// as much.
    pub typo_penalty: f64,
    /// Cost (ln) of a typo when the typed syllable does not exist (ㄎㄧˇ: surely a typo).
    pub typo_penalty_invalid: f64,
    /// A lone syllable with no text before it: weight of the start-of-sentence distribution
    /// (the rest is the general unigram), see [`Lm::log_prob_lone`].
    pub lone_mix: f64,
    /// See [`USER_CONTEXT_MARGIN`].
    pub user_margin: f64,
    /// A word chosen from the list before is used for its reading when the sentence scores at
    /// most this much lower with it (log scale).
    pub learned_max_loss: f64,
}

/// What comes before the cursor (see [`Engine::context_of`]): the last two words, the
/// endings of the text that a typed word may complete into a longer word (一 + 個 = 一個: the
/// corpus has 一個 as one word, so 個 is rare right after the word 一), and up to 64 characters
/// of current-paragraph text for long-context neural reranking.
#[derive(Clone, Debug, PartialEq)]
pub struct Context {
    pub u: u32,
    pub v: u32,
    /// (last characters, the two words before them, ln P(those characters as a word)).
    joins: Vec<(String, (u32, u32), f64)>,
    /// Up to 64 characters of the current paragraph before the cursor (may include punctuation),
    /// fed into the neural reranker (`ZLM1`) as long-range conditioning context.
    neural: String,
}

/// Maximum number of characters retained in [`Context::neural`] for neural long-context scoring.
pub const NEURAL_CONTEXT_CHARS: usize = 64;

impl Context {
    /// Nothing before the cursor (or the end of a sentence).
    pub fn bos() -> Self {
        Context { u: BOS, v: BOS, joins: Vec::new(), neural: String::new() }
    }
    /// Just the two preceding words.
    pub fn words(u: u32, v: u32) -> Self {
        Context { u, v, joins: Vec::new(), neural: String::new() }
    }
    pub fn pair(&self) -> (u32, u32) {
        (self.u, self.v)
    }

    /// Preceding neural context string (up to 64 chars).
    pub fn neural(&self) -> &str {
        &self.neural
    }
    /// Preceding paragraph text (up to [`NEURAL_CONTEXT_CHARS`] chars) for neural conditioning.
    pub fn neural_prefix(&self) -> &str {
        &self.neural
    }
    /// Attach or override the neural prefix text on an existing context.
    pub fn with_neural(mut self, neural: impl Into<String>) -> Self {
        self.neural = trim_neural_prefix(&neural.into());
        self
    }
}

/// Extract up to [`NEURAL_CONTEXT_CHARS`] trailing characters of the current paragraph (after the
/// last newline) for neural long-context conditioning.
pub fn trim_neural_prefix(text: &str) -> String {
    let para = text.rsplit(['\n', '\r']).next().unwrap_or("");
    let trimmed = para.trim_start();
    if trimmed.is_empty() {
        return String::new();
    }
    let chars: Vec<char> = trimmed.chars().collect();
    if chars.len() <= NEURAL_CONTEXT_CHARS {
        trimmed.to_string()
    } else {
        chars[chars.len() - NEURAL_CONTEXT_CHARS..].iter().collect()
    }
}

impl Default for Context {
    fn default() -> Self {
        Context::bos()
    }
}

fn is_han(c: char) -> bool {
    matches!(c as u32, 0x3400..=0x4DBF | 0x4E00..=0x9FFF | 0xF900..=0xFAFF | 0x20000..=0x323AF)
}

/// Fuzzy sounds: ㄣ/ㄥ, ㄓ/ㄗ, ㄔ/ㄘ, ㄕ/ㄙ.
pub const FUZZY_EN_ENG: u8 = 1;
pub const FUZZY_ZH_Z: u8 = 2;
pub const FUZZY_CH_C: u8 = 4;
pub const FUZZY_SH_S: u8 = 8;
/// Cost (ln) of each syllable matched through a fuzzy sound: the exact reading still wins.
const FUZZY_PENALTY: f64 = -1.5;
/// Most fuzzy spellings tried for one span.
const MAX_FUZZY_KEYS: usize = 64;
/// Most spellings tried for one span with adjacent-key typos on.
const MAX_TYPO_KEYS: usize = 512;
/// Default [`Options::typo_penalty`] and [`Options::typo_penalty_invalid`], tuned on the forum
/// test sets with typos injected (`zhuin eval --inject-typos`): a typo into a real syllable must
/// make the sentence far likelier to win (at -9 correct input loses 0.03 selections per 100
/// characters); into no syllable it only competes with raw Bopomofo, so any cost below that works.
pub const TYPO_PENALTY: f64 = -9.0;
pub const TYPO_PENALTY_INVALID: f64 = -2.0;
/// Cost (ln) of a typo of a syllable listed as typed on purpose (欸 ㄟˋ, see
/// [`Engine::add_extra_readings`]): the correction stays in the candidate list, never the default.
const DELIBERATE_TYPO_PENALTY: f64 = -30.0;
/// Cost (ln) of correcting a toneless syllable that cannot exist as typed by one neighbouring key.
/// Higher than [`TYPO_PENALTY_INVALID`]: without tones many more segmentations compete, and any
/// cheaper correction measurably hurts clean typing (Dcard toneless stream: 3.79 selections per
/// 100 characters at -2, 3.74 = no correction at -9; with 5% injected typos 7.89 -> 6.52).
pub const TONELESS_TYPO_PENALTY: f64 = -9.0;

/// Other values of syllable part `slot` (0 initial, 1 medial, 2 final; 1-based value, 0 = none)
/// typed by a key next to the one for `v` that types the same part.
fn neighbour_parts(slot: usize, v: u8) -> Vec<u8> {
    use crate::bopomofo::{FINALS, INITIALS, MEDIALS};
    use crate::keyboard::{adjacent_keys_slice, dachen_key};
    let table: &[char] = match slot {
        0 => &INITIALS,
        1 => &MEDIALS,
        _ => &FINALS,
    };
    let Some(&sym) = (v as usize).checked_sub(1).and_then(|i| table.get(i)) else { return Vec::new() };
    const KEYS: &str = "1qaz2wsxedcrfv5tgbyhnujm8ik,9ol.0p;/-";
    let Some(key) = KEYS.chars().find(|&k| dachen_key(k) == Some(sym)) else { return Vec::new() };
    adjacent_keys_slice(key)
        .iter()
        .filter_map(|&k| dachen_key(k))
        .filter_map(|b| table.iter().position(|&x| x == b))
        .map(|i| i as u8 + 1)
        .collect()
}

impl Default for Options {
    fn default() -> Self {
        Options {
            beam: 64,
            unk_penalty: 15.0,
            user_weight: 5.0,
            prior_gamma: 0.0,
            prior_gamma_short: 0.8,
            short_len: 2,
            light_tone_lenient: true,
            fuzzy: 0,
            typo: false,
            typo_penalty: TYPO_PENALTY,
            typo_penalty_invalid: TYPO_PENALTY_INVALID,
            lone_mix: 0.2,
            user_margin: USER_CONTEXT_MARGIN,
            learned_max_loss: 2.0,
        }
    }
}

#[derive(Clone, Debug)]
pub struct Segment {
    pub start: usize,
    pub end: usize,
    pub text: String,
    /// True when no lexicon word matched and raw Bopomofo is shown.
    pub unk: bool,
    /// A word matched through an adjacent-key typo of a real syllable (ㄌㄧˇ read as ㄋㄧˇ).
    pub typo: bool,
}

#[derive(Clone, Debug)]
pub struct Candidate {
    pub text: String,
    pub segments: Vec<Segment>,
    pub score: f64,
}

/// A single Bopomofo body symbol in a raw keystream for joint syllable segmentation + decoding.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct StreamToken {
    /// 0 = initial, 1 = medial, 2 = final.
    pub slot: u8,
    /// 1-based index into `INITIALS` / `MEDIALS` / `FINALS`.
    pub val: u8,
    /// Prefix light tone (`5` = `˙`) immediately preceding this symbol (forces a syllable start).
    pub prefix_tone: u8,
    /// Explicit tone (`1..=5`) immediately following this symbol (forces a syllable end).
    pub suffix_tone: u8,
}

impl StreamToken {
    pub fn body_char(self) -> char {
        crate::bopomofo::body_char(self.slot, self.val).unwrap_or('?')
    }

    /// Bopomofo representation of this raw token (including any attached tone mark).
    pub fn display_str(self) -> String {
        let mut s = String::new();
        if self.prefix_tone == 5 {
            s.push(crate::bopomofo::TONE5);
        }
        s.push(self.body_char());
        match self.suffix_tone {
            2 => s.push(crate::bopomofo::TONE2),
            3 => s.push(crate::bopomofo::TONE3),
            4 => s.push(crate::bopomofo::TONE4),
            5 => s.push(crate::bopomofo::TONE5),
            _ => {}
        }
        s
    }
}

/// Parse a Bopomofo symbol string (with optional tone marks / spaces) into [`StreamToken`]s.
pub fn bopomofo_to_stream_tokens(s: &str) -> Vec<StreamToken> {
    use crate::bopomofo::{classify_sym, BopomofoSym};
    let mut out: Vec<StreamToken> = Vec::new();
    let mut pending_prefix: u8 = 0;
    for c in s.chars() {
        match classify_sym(c) {
            Some(BopomofoSym::Body(slot, val)) => {
                out.push(StreamToken { slot, val, prefix_tone: pending_prefix, suffix_tone: 0 });
                pending_prefix = 0;
            }
            Some(BopomofoSym::Tone(t)) => {
                if let Some(last) = out.last_mut().filter(|tok| tok.suffix_tone == 0 && (tok.prefix_tone == 0 || t == 5)) {
                    last.suffix_tone = t;
                } else if t == 5 {
                    pending_prefix = 5;
                }
            }
            Some(BopomofoSym::Space) => {
                if let Some(last_idx) = out.len().checked_sub(1) {
                    if out[last_idx].suffix_tone == 0 {
                        // Check if this syllable was started with a prefix light tone (`˙`).
                        let mut has_prefix_light = out[last_idx].prefix_tone == 5;
                        let mut cur_slot = out[last_idx].slot;
                        let mut j = last_idx;
                        while !has_prefix_light && j > 0 && last_idx - j < 2 {
                            let prev = out[j - 1];
                            if prev.suffix_tone != 0 || prev.slot >= cur_slot {
                                break;
                            }
                            if prev.prefix_tone == 5 {
                                has_prefix_light = true;
                                break;
                            }
                            cur_slot = prev.slot;
                            j -= 1;
                        }
                        out[last_idx].suffix_tone = if has_prefix_light { 5 } else { 1 };
                    }
                }
            }
            None => {}
        }
    }
    out
}

/// A decoded word segment inside a [`StreamCandidate`], indexed by token offsets `[start, end)`.
#[derive(Clone, Debug)]
pub struct StreamSegment {
    pub start: usize,
    pub end: usize,
    pub text: String,
    /// Decoded syllables covered by this segment (one per character for normal lexicon words).
    pub syls: Vec<Syllable>,
    /// Token end index (exclusive, in `[start + 1 ..= end]`) of each syllable in `syls`.
    pub syl_ends: Vec<usize>,
    /// True when no lexicon word matched and raw Bopomofo is shown.
    pub unk: bool,
    pub typo: bool,
}

#[derive(Clone, Debug)]
pub struct StreamCandidate {
    pub text: String,
    pub segments: Vec<StreamSegment>,
    pub score: f64,
}

/// Cap on non-user single-character nodes per untoned syllable edge during symbol-level decoding,
/// keeping beam search fast while `stream_word_candidates` still exposes the full lexicon.
const TOP_K_TONELESS_CHAR: usize = 48;
/// Cap on DFS paths explored from one token position in the symbol-level syllable DAG.
const MAX_STREAM_PATHS: usize = 256;

#[derive(Clone, Copy, Debug)]
struct SylEdge {
    end: usize,
    syl: Syllable,
}

struct StreamNode {
    start: usize,
    end: usize,
    word: u32,
    emit: f64,
    text: Option<String>,
    custom: bool,
    chain: Option<Vec<u32>>,
    syls: Vec<Syllable>,
    syl_ends: Vec<usize>,
}

struct Node {
    start: usize,
    end: usize,
    word: u32,
    emit: f64,
    text: Option<String>,
    /// Text chosen by the user that is not a lexicon word (e.g. an emoji): not "unknown".
    custom: bool,
    /// A user word of several characters: its characters (as words). Its language-model score is
    /// at least that of those characters in sequence (see [`Engine::user_lm`]).
    chain: Option<Vec<u32>>,
    /// Matched through an adjacent-key typo of a real syllable.
    typo: bool,
}

#[derive(Clone, Copy)]
struct Hyp {
    score: f64,
    node: u32,
    prev: u32,
    /// The next best hypothesis that ends here with the same last two words ([`merge_states`]).
    alt: u32,
}

const NO_NODE: u32 = u32::MAX;

/// Hypotheses merged into a better one with the same last two words are kept for the n-best list
/// up to this far (ln) below it (a path through one is then as far below the best one, further than
/// the reranker looks: [`crate::rerank::MAX_LOSS`]), and at most this many of them.
const ALT_MARGIN: f64 = crate::rerank::MAX_LOSS;
const ALT_MAX: usize = 32;
/// Different segmentations can give the same text: how many paths may be looked at per text asked for.
const MAX_PATHS: usize = 16;

/// Prune the hypotheses that end at one position. Those with the same last two words (`state`)
/// get the same scores for whatever follows, so only the best of them is searched on; the others
/// are chained to it (`alt`) for [`k_best`]. Returns the best `limit`, best first.
fn merge_states(hyps: &mut [Hyp], mut list: Vec<u32>, limit: usize, state: impl Fn(&[Hyp], u32) -> (u32, u32)) -> Vec<u32> {
    list.sort_by(|&a, &b| hyps[b as usize].score.total_cmp(&hyps[a as usize].score));
    // state -> (score of its best, last one chained, how many are chained)
    let mut seen: HashMap<(u32, u32), (f64, u32, usize)> = HashMap::new();
    let mut out: Vec<u32> = Vec::new();
    for h in list {
        let score = hyps[h as usize].score;
        match seen.entry(state(hyps, h)) {
            std::collections::hash_map::Entry::Occupied(mut e) => {
                let (best, last, n) = e.get_mut();
                if *n < ALT_MAX && score >= *best - ALT_MARGIN {
                    hyps[*last as usize].alt = h;
                    *last = h;
                    *n += 1;
                }
            }
            std::collections::hash_map::Entry::Vacant(e) => {
                if out.len() < limit {
                    e.insert((score, h, 0));
                    out.push(h);
                }
            }
        }
    }
    out
}

/// The complete paths of a search pruned with [`merge_states`], best first: `emit(nodes, score)`
/// is called for each until it returns false. `ends` are the hypotheses at the last position.
fn k_best(hyps: &[Hyp], ends: &[u32], mut emit: impl FnMut(&[u32], f64) -> bool) {
    /// A path that ends with the nodes of `tail` and gets to them by the best way through `hyp`.
    struct Path {
        score: f64,
        hyp: u32,
        tail: u32,
    }
    impl PartialEq for Path {
        fn eq(&self, o: &Self) -> bool {
            self.cmp(o).is_eq()
        }
    }
    impl Eq for Path {}
    impl PartialOrd for Path {
        fn partial_cmp(&self, o: &Self) -> Option<std::cmp::Ordering> {
            Some(self.cmp(o))
        }
    }
    impl Ord for Path {
        fn cmp(&self, o: &Self) -> std::cmp::Ordering {
            // Ties: the one found first in the search.
            self.score.total_cmp(&o.score).then(o.hyp.cmp(&self.hyp)).then(o.tail.cmp(&self.tail))
        }
    }
    let mut tails: Vec<(u32, u32)> = Vec::new(); // (node, the tail after it)
    let mut heap: std::collections::BinaryHeap<Path> =
        ends.iter().map(|&h| Path { score: hyps[h as usize].score, hyp: h, tail: NO_NODE }).collect();
    let mut nodes: Vec<u32> = Vec::new();
    while let Some(Path { score, hyp, tail }) = heap.pop() {
        nodes.clear();
        let mut cur = hyp;
        while hyps[cur as usize].node != NO_NODE {
            nodes.push(hyps[cur as usize].node);
            cur = hyps[cur as usize].prev;
        }
        nodes.reverse();
        let mut t = tail;
        while t != NO_NODE {
            nodes.push(tails[t as usize].0);
            t = tails[t as usize].1;
        }
        if !emit(&nodes, score) {
            return;
        }
        // The next paths: this one with the next best way to `hyp`, or to one before it.
        let (mut cur, mut tail) = (hyp, tail);
        loop {
            let hy = hyps[cur as usize];
            if hy.alt != NO_NODE {
                heap.push(Path { score: score - hy.score + hyps[hy.alt as usize].score, hyp: hy.alt, tail });
            }
            if hy.node == NO_NODE {
                break;
            }
            tails.push((hy.node, tail));
            tail = tails.len() as u32 - 1;
            cur = hy.prev;
        }
    }
}

/// How many recent toneless beam searches [`Engine::decode_stream`] keeps for prefix reuse:
/// one key can run dozens of decodes (the extra-keystroke trials, each with one key removed),
/// and each of them is resumed near its end on the next key only if it is still cached.
const STREAM_BEAM_CACHE_SIZE: usize = 64;
/// Upper bound on the node signatures plus hypotheses kept in all cached beam searches together
/// (about 40 bytes each, so a few MB at most, also in 32-bit processes).
const STREAM_BEAM_CACHE_ITEMS: usize = 160_000;

/// Everything about a [`StreamNode`] that the beam search reads, so two lattices can be
/// compared node by node (text, chain and syllables folded into a hash).
#[derive(Clone, Copy, PartialEq, Eq)]
struct StreamNodeSig {
    start: u32,
    end: u32,
    word: u32,
    emit: u64,
    custom: bool,
    rest: u64,
}

impl StreamNodeSig {
    fn of(nd: &StreamNode) -> Self {
        use std::hash::{Hash, Hasher};
        let mut h = crate::fxhash::FxHasher::default();
        nd.text.hash(&mut h);
        nd.chain.hash(&mut h);
        for s in &nd.syls {
            s.raw().hash(&mut h);
        }
        nd.syl_ends.hash(&mut h);
        StreamNodeSig {
            start: nd.start as u32,
            end: nd.end as u32,
            word: nd.word,
            emit: nd.emit.to_bits(),
            custom: nd.custom,
            rest: h.finish(),
        }
    }
}

/// The pruned beam of one toneless decode, kept so that the next decode of a stream with the
/// same beginning (the next keystroke, or a trial with one key removed) resumes from the first
/// position whose lattice differs instead of searching from position 0.
///
/// Reuse is exact: the beam at position `p` depends only on the nodes ending at or before `p`
/// (and on the context, the options and the learned state), which are all compared first.
struct StreamBeamCache {
    gen: u64,
    opts: String,
    ctx_u: u32,
    ctx_v: u32,
    ctx_joins: Vec<(String, (u32, u32), u64)>,
    tokens: Vec<StreamToken>,
    sigs: Vec<StreamNodeSig>,
    /// Hypotheses referenced by `kept` (their ancestors are always kept too); `node` indexes
    /// `sigs`, `prev` indexes `hyps`.
    hyps: Vec<Hyp>,
    /// `kept[p]` for `p < tokens.len()`: the beam at position `p` after pruning, in order.
    kept: Vec<Vec<u32>>,
}

fn ctx_joins_key(ctx: &Context) -> Vec<(String, (u32, u32), u64)> {
    ctx.joins.iter().map(|(t, b, lp)| (t.clone(), *b, lp.to_bits())).collect()
}

/// Can a typed tone match a lexicon tone? `Some(penalty)` (ln-scale, <= 0) if so.
///
/// * typed tone `0` (not typed) matches anything;
/// * an exact match costs nothing;
/// * a light-tone entry (5) also matches a typed first tone (space), since many
///   people end neutral-tone syllables like 的/了/嗎 with Space; this costs a little
///   so exact matches still win;
/// * a light-tone entry also matches the other typed tones, at a higher cost.
fn tone_match(typed: u8, entry: u8, lenient: bool, single: bool) -> Option<f64> {
    if typed == 0 || typed == entry {
        Some(0.0)
    } else if entry == 5 && typed == 1 {
        // A character on its own (嗎, 哪, 啦) is typed with the light-tone key; with Space or
        // another tone the user means a character with that tone (ㄇㄚ 媽, ㄇㄚˊ 麻).
        Some(if single { -3.0 } else { -0.7 })
    } else if entry == 5 && lenient {
        // Many people type a light-tone syllable with the character's own tone (這個 as
        // ㄓㄜˋ ㄍㄜˋ, 桌子 with ㄗˇ). Measured on held-out text typed that way: 6.89 -> 3.34
        // selections per 100 characters, and the ordinary test sets improve too.
        Some(if single { -4.0 } else { -1.5 })
    } else {
        None
    }
}

/// Words that usually follow a number (measure words and units).
const MEASURE_WORDS: &[&str] = &[
    "個", "位", "年", "月", "日", "號", "天", "週", "周", "歲", "次", "元", "塊", "度", "分", "秒", "點", "倍", "名", "人",
    "本", "張", "隻", "件", "台", "臺", "輛", "部", "支", "條", "首", "篇", "頁", "層", "樓", "間", "家", "份", "杯", "碗",
    "瓶", "包", "盒", "箱", "斤", "公斤", "公克", "克", "公尺", "公分", "公里", "毫米", "米", "升", "毫升", "小時", "分鐘",
    "種", "顆", "粒", "片", "雙", "對", "組", "套", "場", "趟", "遍", "下", "名", "成", "折", "萬", "億", "千", "百", "多",
];
/// Bonus (ln) for a word or character the user defined, in conversion and in the candidate list,
/// on top of scoring a user word at least like its own characters in sequence (see
/// `Engine::user_lm`). A user word used to get only a unigram boost: where the corpus has real
/// word sequences for another reading of the same syllables (選自 for ㄒㄩㄢˇ ㄗˋ) that hardly
/// counted, even at 100 times the weight. Now the user's word wins unless the context is clearly
/// against it (這首詩選自詩經 keeps 選自).
pub const USER_WORD_BONUS: f64 = 3.0;

/// Bonus (ln) for a built-in word added on top of the trained lexicon (see
/// [`Engine::add_builtin_words`]): enough to beat other characters with the same syllables.
pub const BUILTIN_WORD_BONUS: f64 = 2.0;

/// Cost (ln) of typing a light-tone syllable of a word with the character's own tone (上面 as
/// ㄕㄤˋ ㄇㄧㄢˋ): about what the light-tone key costs with Space, far less than another tone.
pub const OWN_TONE_PENALTY: f64 = -0.3;

/// A user word wins wherever it matches the syllables, unless the surrounding sentence (not the
/// corpus frequency of the other word) makes the other choice more than e^3 ≈ 20 times as
/// likely: 算式 for ㄙㄨㄢˋ ㄕˋ alone or in 這個算式, but 我算是學生, 這樣算是不錯.
pub const USER_CONTEXT_MARGIN: f64 = 3.0;

/// Cost (ln) of a dictionary reading that is hardly ever meant, see [`Engine::demote_readings`].
pub const DEMOTED_READING_PENALTY: f64 = -8.0;
/// Share of a word's uses given to a reading the lexicon has but hardly ever counted, when
/// [`Engine::add_extra_readings`] lists it: enough for a typed ㄟˋ to be 欸, while 欸 typed ㄞ keeps
/// nearly all of its weight (at a half it lost sentence-final 欸 to 唉 on the Dcard set).
pub const RARE_READING_SHARE: f64 = 0.1;

/// A user word seen at least this often in the corpus has a reliable context preference of its
/// own; one seen less is neutral.
const USER_SEEN_COUNT: f64 = 20.0;

/// User-word spans checked per conversion (each costs an extra search).
const MAX_USER_SPANS: usize = 6;

/// Most word sequences kept from the user file (the most frequent ones).
pub const MAX_USER_TRIGRAMS: usize = 30_000;
/// Most picked candidates remembered.
pub const MAX_PICKS: usize = 20_000;
/// Most multi-character last-chosen words remembered.
pub const MAX_LAST_WORDS: usize = 10_000;
/// Most mixed Chinese-English preferences / personal English words remembered (F1).
pub const MAX_MIXED_PREFS: usize = 5_000;
/// Bonus (ln) for a measure word right after a number.
const MEASURE_BONUS: f64 = 6.5;

pub struct Engine {
    pub lex: Lexicon,
    pub lm: Lm,
    pub opts: Options,
    /// Word sequences learned from committed text: how often each (word, word, word) occurred.
    /// Kept as counts (not in the order typed) and capped at [`MAX_USER_TRIGRAMS`].
    user_counts: HashMap<(String, String, String), u32>,
    /// Learned since the user file was last appended to.
    user_unsaved: Vec<(String, String, String)>,
    user_words_seen: HashSet<String>,
    /// How often the user picked each candidate text from the list (for ordering).
    picks: HashMap<String, u32>,
    user_word_texts: HashSet<String>,
    /// User words that are not in the dictionary (deleting them hides them completely).
    user_only: HashSet<String>,
    /// Words hidden from conversion and candidates (deleted user-only words).
    hidden: HashSet<u32>,
    /// Lexicon entries (word + reading) the user defined in user_words.tsv: they get
    /// [`USER_WORD_BONUS`] and no penalty for an uncommon reading.
    user_entries: HashSet<u32>,
    /// Lexicon entry ids physically created by `add_user_word` (not in the base dictionary),
    /// so custom readings added to existing words can also be cleanly hidden upon removal.
    user_added_entries: HashSet<u32>,
    /// Entries of built-in words the trained lexicon lacked (see [`Engine::add_builtin_words`]).
    builtin_entries: HashSet<u32>,
    /// Entries of readings hardly ever meant, with the reading (see [`Engine::demote_readings`]).
    demoted_entries: HashMap<u32, Vec<Syllable>>,
    /// Syllables (with tone) of the rare readings raised by [`Engine::add_extra_readings`]: people
    /// type them on purpose, so they are not taken for typos (ㄎㄜˇ ㄟˋ is 可欸, not 可愛; see
    /// [`DELIBERATE_TYPO_PENALTY`]).
    deliberate_syl: HashSet<u16>,
    /// Readings of user-only words that were removed or changed in user_words.tsv: the lexicon
    /// keeps their entries, so they are skipped instead.
    hidden_entries: HashSet<u32>,
    /// Single characters the user defined, by syllable (typed alone, they come first).
    user_chars: HashMap<u16, String>,
    unsaved_picks: Vec<String>,
    /// Last character the user chose for a single syllable (keyed by the syllable as typed).
    last_choice: HashMap<u16, String>,
    unsaved_last_choice: Vec<(u16, String)>,
    /// Words of two or more characters the user chose from the list, keyed by toned reading
    /// (in toned mode) or toneless reading (in toneless mode / legacy files).
    last_words: HashMap<Vec<u16>, String>,
    /// Reference-counted set of texts present in `last_words` for O(1) rerank lookup.
    last_word_text_counts: HashMap<String, u32>,
    unsaved_last_words: Vec<(Vec<u16>, String)>,
    /// User mixed-input preferences and personal English words (F1), keyed by lowercase ASCII:
    /// `true` = prefer English / known personal English word, `false` = prefer Chinese.
    mixed_prefs: HashMap<String, bool>,
    unsaved_mixed_prefs: Vec<(String, Option<bool>)>,
    /// Words whose sentence learning was forgotten since the user file was last appended to.
    user_forgotten: Vec<String>,
    learning: bool,
    /// Use the words chosen from the list for their reading anywhere (see `record_last_word`);
    /// off only for measurements.
    pub use_last_words: bool,
    /// Toneless syllables that exist in the lexicon, and partial syllables (initial / initial+medial).
    valid_syl: HashSet<u16>,
    prefix_syl: HashSet<u16>,
    /// Neural reranker of the sentence shown while typing (prototype, see [`crate::rerank`]).
    /// Set once, possibly from a loader thread after the engine is already in use.
    pub rerank: std::sync::Arc<std::sync::OnceLock<crate::rerank::Rerank>>,
    /// Use the reranker for the preedit (the setting; it may still be loading).
    pub use_rerank: bool,
    /// Built-in words (internet / game terms): the neural model often does not know them, so the
    /// reranker never replaces one of them (nor a user word) that the n-gram result contains.
    rerank_keep: HashSet<String>,
    /// Monotonic counter incremented on any state mutation (learning, user words, picks, etc.)
    /// so `Session` can safely cache decoded runs across cursor moves and menu navigation.
    mutation_gen: u64,
    /// Reuse the beam search of the previous toneless decode for a stream with the same
    /// beginning (see [`StreamBeamCache`]); results are identical either way. Off only for
    /// measurements and tests.
    pub stream_beam_cache: bool,
    /// Recent toneless beam searches for prefix reuse (see [`StreamBeamCache`]).
    stream_beams: std::sync::Mutex<Vec<std::sync::Arc<StreamBeamCache>>>,
}

impl Engine {
    pub fn new(lex: Lexicon, lm: Lm) -> Self {
        // Valid syllables: the built-in table of Mandarin syllables plus anything the lexicon uses.
        let mut valid_syl = HashSet::new();
        let mut prefix_syl = HashSet::new();
        let builtin = include_str!("../data/syllables.txt")
            .lines()
            .filter(|l| !l.is_empty() && !l.starts_with('#'))
            .flat_map(|l| crate::bopomofo::parse_reading(l));
        let from_lex = lex.real_entries().flat_map(|e| e.reading.iter().copied()).collect::<Vec<_>>();
        for s in builtin.chain(from_lex) {
            let t = s.toneless();
            valid_syl.insert(t.raw());
            prefix_syl.insert(Syllable::from_parts(t.initial(), 0, 0, 0).raw());
            prefix_syl.insert(Syllable::from_parts(t.initial(), t.medial(), 0, 0).raw());
        }
        Engine {
            lex,
            lm,
            opts: Options::default(),
            user_counts: HashMap::new(),
            user_unsaved: Vec::new(),
            user_words_seen: HashSet::new(),
            picks: HashMap::new(),
            user_word_texts: HashSet::new(),
            user_entries: HashSet::new(),
            user_added_entries: HashSet::new(),
            builtin_entries: HashSet::new(),
            demoted_entries: HashMap::new(),
            deliberate_syl: HashSet::new(),
            hidden_entries: HashSet::new(),
            user_chars: HashMap::new(),
            user_only: HashSet::new(),
            hidden: HashSet::new(),
            unsaved_picks: Vec::new(),
            last_choice: HashMap::new(),
            unsaved_last_choice: Vec::new(),
            last_words: HashMap::new(),
            last_word_text_counts: HashMap::new(),
            unsaved_last_words: Vec::new(),
            mixed_prefs: HashMap::new(),
            unsaved_mixed_prefs: Vec::new(),
            user_forgotten: Vec::new(),
            learning: true,
            use_last_words: true,
            valid_syl,
            prefix_syl,
            rerank: Default::default(),
            use_rerank: false,
            rerank_keep: HashSet::new(),
            mutation_gen: 0,
            stream_beam_cache: true,
            stream_beams: Default::default(),
        }
    }

    /// Monotonic counter incremented whenever user words, learning, picks, or choices change.
    pub fn mutation_gen(&self) -> u64 {
        self.mutation_gen
    }

    #[inline]
    fn bump_gen(&mut self) {
        self.mutation_gen = self.mutation_gen.wrapping_add(1);
    }

    /// Minimum per-syllable log-probability gain required to collapse a suspected duplicate
    /// keystroke into fewer syllables (protects genuine missed-tone words like 意義 / 事實).
    const COLLAPSE_AVG_MARGIN: f64 = 0.35;

    /// The most likely sentence, as [`Engine::convert_in_context`] gives it, then reranked by the
    /// neural model when it is on ([`Engine::use_rerank`]) and loaded (only for two or more
    /// syllables: a single syllable keeps the user's last choice and the common-character order).
    pub fn convert_best_in_context(
        &self,
        input: &[Syllable],
        pins: &[(usize, usize, String)],
        after_number: bool,
        ctx: &Context,
    ) -> Option<Candidate> {
        let mut best = match self.rerank.get().filter(|_| self.use_rerank) {
            Some(r) if input.len() >= 2 => {
                let mut out = self.convert_in_context(input, r.search_size(r.nbest), pins, after_number, ctx);
                self.rerank_candidates_in_context_for_input(&mut out, &ctx.neural, Some(input));
                out.into_iter().next()
            }
            _ => self.convert_in_context(input, 1, pins, after_number, ctx).into_iter().next(),
        }?;
        if input.len() >= 2 {
            self.fix_candidate_pronouns(&mut best, &ctx.neural, pins);
        }
        Some(best)
    }

    /// Decide whether collapsing a suspected duplicate keystroke (`del_syls` instead of
    /// `keep_syls`) after `prefix` yields a substantially better whole-sentence conversion.
    pub fn prefer_collapsed(
        &self,
        prefix: &[Syllable],
        keep_syls: &[Syllable],
        del_syls: &[Syllable],
        after_number: bool,
        ctx: &Context,
    ) -> bool {
        if del_syls.is_empty() || keep_syls.len() <= del_syls.len() {
            return false;
        }
        let mut full_keep = Vec::with_capacity(prefix.len() + keep_syls.len());
        full_keep.extend_from_slice(prefix);
        full_keep.extend_from_slice(keep_syls);

        let mut full_del = Vec::with_capacity(prefix.len() + del_syls.len());
        full_del.extend_from_slice(prefix);
        full_del.extend_from_slice(del_syls);

        // Evaluate both hypotheses with the same `gamma` so `short_len` does not penalize a
        // collapsed 2-syllable word (e.g. 朋友) against an uncollapsed 3-syllable sequence (彭亦有).
        let gamma = if full_keep.len() <= self.opts.short_len {
            self.opts.prior_gamma_short
        } else {
            self.opts.prior_gamma
        };

        let Some(del_cand) = self.decode_with_gamma(&full_del, 1, &[], &[], after_number, ctx, Some(gamma)).into_iter().next() else {
            return false;
        };
        if del_cand.segments.iter().any(|s| s.unk) {
            return false;
        }
        if !keep_syls.iter().all(|&s| self.is_valid_syllable(s)) {
            return true;
        }
        let Some(keep_cand) = self.decode_with_gamma(&full_keep, 1, &[], &[], after_number, ctx, Some(gamma)).into_iter().next() else {
            return true;
        };
        if keep_cand.segments.iter().any(|s| s.end > prefix.len() && s.unk) {
            return true;
        }

        // If `keep_cand` merges the duplicate boundary into a multi-character lexicon word
        // (e.g. `意義`, `事實`, `已有`), require a clear per-syllable gain to collapse; otherwise
        // two disconnected 1-char words (e.g. `你以`, `好拗`) are much likelier a duplicate key.
        let split_pos = prefix.len();
        let merged_word = keep_cand.segments.iter().any(|s| {
            s.end - s.start >= 2 && s.start <= split_pos && s.end > split_pos
        });
        let margin = if merged_word { Self::COLLAPSE_AVG_MARGIN } else { -0.15 };

        let avg_keep = keep_cand.score / full_keep.len() as f64;
        let avg_del = del_cand.score / full_del.len() as f64;
        avg_del > avg_keep + margin
    }

    /// Rerank an n-best list with the neural model, if one is loaded. Only candidates that keep
    /// every built-in word, user word and word chosen from the list in the first one compete;
    /// the others move behind them.
    pub fn rerank_candidates(&self, cands: &mut Vec<Candidate>) {
        self.rerank_candidates_in_context(cands, "");
    }

    /// Like [`Engine::rerank_candidates`], conditioned on up to 64 characters of preceding text.
    pub fn rerank_candidates_in_context(&self, cands: &mut Vec<Candidate>, prefix: &str) {
        self.rerank_candidates_in_context_for_input(cands, prefix, None);
    }

    fn rerank_candidates_in_context_for_input(&self, cands: &mut Vec<Candidate>, prefix: &str, input: Option<&[Syllable]>) {
        let Some(r) = self.rerank.get() else { return };
        if cands.len() < 2 {
            return;
        }
        let check_last = self.learning && self.use_last_words;
        let keep: Vec<(usize, usize, String)> = cands[0]
            .segments
            .iter()
            .filter(|g| {
                self.rerank_keep.contains(&g.text)
                    || self.user_word_texts.contains(&g.text)
                    || (check_last
                        && match input {
                            Some(inp) if g.end <= inp.len() => self.last_word(&inp[g.start..g.end]) == Some(g.text.as_str()),
                            _ => self.last_word_text_counts.contains_key(&g.text),
                        })
            })
            .map(|g| (g.start, g.end, g.text.clone()))
            .collect();
        // A typo read into a real syllable (ㄌㄧˇ as ㄋㄧˇ) is the n-gram model's call: the reranker
        // may not bring one in (it would undo correctly typed words), only keep one already first.
        let top_typo = cands[0].segments.iter().any(|g| g.typo);
        let ok = |c: &Candidate| {
            (top_typo || !c.segments.iter().any(|g| g.typo))
                && keep.iter().all(|(a, b, t)| c.segments.iter().any(|g| g.start == *a && g.end == *b && g.text == *t))
        };
        let mut allowed = Vec::with_capacity(cands.len());
        let mut rest = Vec::new();
        for (i, c) in cands.drain(..).enumerate() {
            if i == 0 || ok(&c) {
                allowed.push(c);
            } else {
                rest.push(c);
            }
        }
        let first = allowed[0].text.clone();
        r.reorder_with_prefix(prefix, &mut allowed);
        // 他／她／它 are told apart by meaning, not by what the model saw most (encyclopedia and
        // news text, where 它 is common): a change of only those keeps the n-gram choice
        // (he or she is then decided by who is mentioned before, see `fix_pronouns`).
        let pron = |t: &str| t.chars().map(|c| if c == '她' || c == '它' { '他' } else { c }).collect::<String>();
        if allowed[0].text != first && pron(&allowed[0].text) == pron(&first) {
            if let Some(i) = allowed.iter().position(|c| c.text == first) {
                let c = allowed.remove(i);
                allowed.insert(0, c);
            }
        }
        allowed.extend(rest);
        *cands = allowed;
    }

    /// Whether 他／她 at `(start, end)` of the input may be set from the text before it: not when
    /// the user chose it, has a word of their own there, or hid the other one.
    fn pronoun_free(&self, start: usize, end: usize, to: char, pins: &[(usize, usize, String)]) -> bool {
        !pins.iter().any(|p| p.0 < end && start < p.1)
            && !self.user_word_texts.contains("他")
            && !self.user_word_texts.contains("她")
            && self.lex.word_id(to.encode_utf8(&mut [0; 4])).is_some_and(|id| id > UNK && !self.hidden.contains(&id))
    }

    /// Set each 他／她 of a conversion (its words as `(start, end, text)`) to the one the text before
    /// it asks for ([`crate::pronoun::pronoun_after`]); returns whether anything changed.
    fn fix_pronouns<'a>(
        &self,
        before: &str,
        pins: &[(usize, usize, String)],
        words: impl Iterator<Item = (usize, usize, &'a mut String)>,
    ) -> bool {
        let mut left = before.to_string();
        let mut words = words.peekable();
        let mut changed = false;
        while let Some((start, end, text)) = words.next() {
            // 他／她 alone, or the one in a word where it is a pronoun (他說, 帶他; not 其他).
            let at = text.find(['他', '她']).filter(|&i| {
                let after = &text[i + '他'.len_utf8()..];
                !after.starts_with('們') && !(after.is_empty() && words.peek().is_some_and(|w| w.2.starts_with('們')))
            });
            if let Some(i) = at {
                if let Some(c) = crate::pronoun::pronoun_after(&format!("{left}{}", &text[..i])) {
                    let new = format!("{}{c}{}", &text[..i], &text[i + c.len_utf8()..]);
                    let is_word = || self.lex.exact_word_id(&new).is_some() || crate::pronoun::replaceable(text);
                    if new != *text && is_word() && self.pronoun_free(start, end, c, pins) {
                        *text = new;
                        changed = true;
                    }
                }
                // What was only guessed here must not decide the next one.
                if !pins.iter().any(|p| p.0 < end && start < p.1) {
                    left.push_str(&text.replace(['他', '她'], "x"));
                    continue;
                }
            }
            left.push_str(text);
        }
        changed
    }

    /// [`Engine::fix_pronouns`] for a sentence converted after `before`.
    pub fn fix_candidate_pronouns(&self, cand: &mut Candidate, before: &str, pins: &[(usize, usize, String)]) {
        if self.fix_pronouns(before, pins, cand.segments.iter_mut().map(|g| (g.start, g.end, &mut g.text))) {
            cand.text = cand.segments.iter().map(|g| g.text.as_str()).collect();
        }
    }

    /// [`Engine::fix_pronouns`] for a toneless conversion.
    pub fn fix_stream_pronouns(&self, cand: &mut StreamCandidate, before: &str, pins: &[(usize, usize, String)]) {
        if self.fix_pronouns(before, pins, cand.segments.iter_mut().map(|g| (g.start, g.end, &mut g.text))) {
            cand.text = cand.segments.iter().map(|g| g.text.as_str()).collect();
        }
    }

    fn build_nodes(&self, input: &[Syllable], gamma_override: Option<f64>) -> Vec<Node> {
        let n = input.len();
        let gamma = gamma_override.unwrap_or(if n <= self.opts.short_len {
            self.opts.prior_gamma_short
        } else {
            self.opts.prior_gamma
        });
        let mut nodes: Vec<Node> = Vec::new();
        for s in 0..n {
            // Deduplicate identical (end, word) keeping the highest emit score so alias/fuzzy/typo
            // duplicates do not crowd out distinct candidates in the beam.
            let mut best_for: HashMap<(usize, u32), usize> = HashMap::new();
            for (len, eid, penalty, typo) in self.matches_at_ex(input, s) {
                let e = self.lex.entry(eid);
                if !self.hidden.contains(&e.word) {
                    let (prior, chain) = self.user_prior_chain(eid, e.word);
                    let emit = e.lp_reading + penalty + gamma * prior + self.user_adjust(eid, e.lp_reading);
                    let end = s + len;
                    if let Some(&idx) = best_for.get(&(end, e.word)) {
                        if emit > nodes[idx].emit {
                            nodes[idx].emit = emit;
                            nodes[idx].chain = chain;
                            nodes[idx].typo = typo;
                        }
                    } else {
                        let idx = nodes.len();
                        best_for.insert((end, e.word), idx);
                        nodes.push(Node {
                            start: s,
                            end,
                            word: e.word,
                            emit,
                            text: None,
                            custom: false,
                            chain,
                            typo,
                        });
                    }
                }
            }
            // Fallback so every input converts, even unknown syllables.
            nodes.push(Node {
                start: s,
                end: s + 1,
                word: UNK,
                emit: -self.opts.unk_penalty,
                text: Some(input[s].to_string()),
                custom: false,
                chain: None,
                typo: false,
            });
        }
        nodes
    }

    /// Convert syllables to the `n_best` most likely sentences.
    pub fn convert(&self, input: &[Syllable], n_best: usize) -> Vec<Candidate> {
        self.convert_pinned(input, n_best, &[])
    }

    /// Like [`Engine::convert`], but each pin `(start, end, text)` forces the
    /// syllable span `[start, end)` to be exactly the word `text`.
    pub fn convert_pinned(&self, input: &[Syllable], n_best: usize, pins: &[(usize, usize, String)]) -> Vec<Candidate> {
        self.convert_ex(input, n_best, pins, false)
    }

    /// Like [`Engine::convert_pinned`]; `after_number`: the syllables follow a typed number, so a
    /// measure word at the start (個, 年, 元 ...) is preferred (30個, not 30各).
    pub fn convert_ex(&self, input: &[Syllable], n_best: usize, pins: &[(usize, usize, String)], after_number: bool) -> Vec<Candidate> {
        self.convert_in_context(input, n_best, pins, after_number, &Context::bos())
    }

    /// Like [`Engine::convert_ex`], continuing the text before the cursor (`ctx`, see
    /// [`Engine::context_of`]).
    pub fn convert_in_context(
        &self,
        input: &[Syllable],
        n_best: usize,
        pins: &[(usize, usize, String)],
        after_number: bool,
        ctx: &Context,
    ) -> Vec<Candidate> {
        let out = self.decode(input, n_best, pins, &[], after_number, ctx);
        if (self.user_entries.is_empty() && (self.last_words.is_empty() || !self.learning || !self.use_last_words)) || out.is_empty() {
            return out;
        }
        // User words come first: wherever one matches the syllables it is used, unless the
        // sentence around it (not how common the other word is) asks for something else (see
        // USER_CONTEXT_MARGIN). Decided the same way whether the search chose it or not.
        let mut pins = pins.to_vec();
        let mut excludes: Vec<(usize, usize, u32)> = Vec::new();
        let mut best = out;
        let mut changed = false;
        for (start, end, text, learned) in self.user_spans(input) {
            if pins.iter().any(|(ps, pe, _)| *ps < end && start < *pe) {
                continue; // the user chose something there
            }
            let Some(wid) = self.lex.word_id(&text) else { continue };
            let top = &best[0];
            if learned {
                // A word chosen from the list before: used when it costs the sentence little
                // (another homophone), not against what the rest of the sentence clearly says.
                if top.segments.iter().any(|g| g.start == start && g.end == end && g.text == text) {
                    continue;
                }
                let mut with = pins.clone();
                with.push((start, end, text.clone()));
                let Some(forced) = self.decode(input, 1, &with, &excludes, after_number, ctx).into_iter().next() else { continue };
                if top.score - forced.score < self.opts.learned_max_loss {
                    pins = with;
                    changed = true;
                    best = vec![forced];
                }
                continue;
            }
            if top.segments.iter().any(|g| g.start == start && g.end == end && g.text == text) {
                // Chosen: keep it unless the context asks for the best choice without it.
                let mut ex = excludes.clone();
                ex.push((start, end, wid));
                let Some(alt) = self.decode(input, 1, &pins, &ex, after_number, ctx).into_iter().next() else { continue };
                if alt.text == top.text {
                    continue;
                }
                let context = self.context_support(&alt, start, end, ctx) - self.context_support(top, start, end, ctx);
                if context >= self.opts.user_margin {
                    excludes = ex;
                    changed = true;
                    best = vec![alt];
                }
            } else {
                // Not chosen: use it unless the context asks for what was chosen.
                let mut with = pins.clone();
                with.push((start, end, text.clone()));
                let Some(forced) = self.decode(input, 1, &with, &excludes, after_number, ctx).into_iter().next() else { continue };
                if forced.text == top.text {
                    continue;
                }
                let context = self.context_support(top, start, end, ctx) - self.context_support(&forced, start, end, ctx);
                if context < self.opts.user_margin {
                    pins = with;
                    changed = true;
                    best = vec![forced];
                }
            }
        }
        if changed {
            let mut again = self.decode(input, n_best, &pins, &excludes, after_number, ctx);
            if again.is_empty() {
                again = best;
            }
            return again;
        }
        best // unchanged: the original n-best list
    }

    /// How much the context supports a conversion's words at syllables `[start, end)`: the
    /// first of them as continuation of what precedes (probability here relative to its usual
    /// frequency; nothing at a sentence start, and a user word the corpus hardly has is neutral),
    /// plus the probability of the next two words after them. Not the words inside the span:
    /// how common they are, or how well they go together, is not context.
    fn context_support(&self, cand: &Candidate, start: usize, end: usize, ctx: &Context) -> f64 {
        let (mut u, mut v) = ctx.pair();
        let (mut total, mut after) = (0.0, 0);
        for g in &cand.segments {
            let w = self.lex.word_id(&g.text).filter(|&id| id > UNK).unwrap_or(UNK);
            if g.start <= start && g.end > start {
                // the word that enters the span
                let neutral = (u, v) == (BOS, BOS) || w == UNK || (self.is_user_word(&g.text) && self.lm.count(w) < USER_SEEN_COUNT);
                if !neutral {
                    total += self.lm.log_prob_unboosted(u, v, w) - self.lm.log_freq(w);
                }
            } else if g.start >= end && after < 2 {
                total += self.lm.log_prob_unboosted(u, v, w);
                after += 1;
            }
            u = v;
            v = w;
        }
        total
    }

    /// Where user words match the syllables exactly: (start, end, text), longest first, then
    /// left to right; at most a few.
    fn user_spans(&self, input: &[Syllable]) -> Vec<(usize, usize, String, bool)> {
        let mut out = Vec::new();
        let want_learned = self.learning && self.use_last_words && !self.last_words.is_empty();
        let mut learned = Vec::new();
        for s in 0..input.len() {
            for (len, eid, penalty) in self.matches_at(input, s) {
                if penalty != 0.0 {
                    continue;
                }
                let e = self.lex.entry(eid);
                if self.hidden.contains(&e.word) {
                    continue;
                }
                if self.user_entries.contains(&e.source(eid)) {
                    out.push((s, s + len, self.lex.word_str(e.word).to_string(), false));
                } else if want_learned && len >= 2 {
                    let text = self.lex.word_str(e.word);
                    if self.last_word(&input[s..s + len]) == Some(text) {
                        let span = (s, s + len, text.to_string(), true);
                        if !learned.contains(&span) {
                            learned.push(span);
                        }
                    }
                }
            }
        }
        out.sort_by(|a, b| (b.1 - b.0).cmp(&(a.1 - a.0)).then(a.0.cmp(&b.0)));
        out.dedup();
        out.truncate(MAX_USER_SPANS);
        if !learned.is_empty() {
            learned.retain(|span| !out.iter().any(|o| o.0 == span.0 && o.1 == span.1 && o.2 == span.2));
            learned.sort_by(|a, b| (b.1 - b.0).cmp(&(a.1 - a.0)).then(a.0.cmp(&b.0)));
            learned.truncate(MAX_USER_SPANS);
            out.extend(learned);
        }
        out
    }

    /// The search. `excludes`: (start, end, word) that may not be used there.
    fn decode(
        &self,
        input: &[Syllable],
        n_best: usize,
        pins: &[(usize, usize, String)],
        excludes: &[(usize, usize, u32)],
        after_number: bool,
        ctx: &Context,
    ) -> Vec<Candidate> {
        self.decode_with_gamma(input, n_best, pins, excludes, after_number, ctx, None)
    }

    fn decode_with_gamma(
        &self,
        input: &[Syllable],
        n_best: usize,
        pins: &[(usize, usize, String)],
        excludes: &[(usize, usize, u32)],
        after_number: bool,
        ctx: &Context,
        gamma_override: Option<f64>,
    ) -> Vec<Candidate> {
        let n = input.len();
        if n == 0 || n_best == 0 {
            return Vec::new();
        }
        let mut nodes = self.build_nodes(input, gamma_override);
        if !excludes.is_empty() {
            nodes.retain(|nd| nd.text.is_some() || !excludes.iter().any(|&(s, e, w)| nd.start == s && nd.end == e && nd.word == w));
        }
        if after_number {
            for nd in nodes.iter_mut().filter(|nd| nd.start == 0 && nd.text.is_none()) {
                if MEASURE_WORDS.contains(&self.lex.word_str(nd.word)) {
                    nd.emit += MEASURE_BONUS;
                }
            }
        }
        if !pins.is_empty() {
            nodes.retain(|nd| {
                pins.iter().all(|(ps, pe, pt)| {
                    let overlap = nd.start < *pe && *ps < nd.end;
                    if !overlap {
                        return true;
                    }
                    let text = nd.text.as_deref().unwrap_or_else(|| self.lex.word_str(nd.word));
                    nd.start == *ps && nd.end == *pe && text == pt && nd.text.is_none()
                })
            });
            // A pin whose text is not a lexicon word for that span (an emoji, say) becomes its own node.
            for (ps, pe, pt) in pins {
                let have = nodes.iter().any(|nd| nd.start == *ps && nd.end == *pe);
                if !have && *pe <= n && ps < pe {
                    let wid = self.lex.word_id(pt).unwrap_or(UNK);
                    nodes.push(Node { start: *ps, end: *pe, word: wid, emit: 0.0, text: Some(pt.clone()), custom: true, chain: None, typo: false });
                }
            }
        }
        let mut starts: Vec<Vec<u32>> = vec![Vec::new(); n + 1];
        for (i, nd) in nodes.iter().enumerate() {
            starts[nd.start].push(i as u32);
        }

        let mut hyps: Vec<Hyp> = vec![Hyp { score: 0.0, node: NO_NODE, prev: NO_NODE, alt: NO_NODE }];
        let mut beams: Vec<Vec<u32>> = vec![Vec::new(); n + 1];
        beams[0].push(0);

        // Before the first word: the context (two words back is ctx.0, the last word ctx.1).
        let word_of = |hyps: &[Hyp], h: u32| -> u32 {
            if h == NO_NODE {
                return ctx.u;
            }
            let nd = hyps[h as usize].node;
            if nd == NO_NODE { ctx.v } else { nodes[nd as usize].word }
        };
        // (two-words-back, last word) of a hypothesis
        let ctx_of = |hyps: &[Hyp], h: u32| -> (u32, u32) {
            let prev = hyps[h as usize].prev;
            (word_of(hyps, prev), word_of(hyps, h))
        };

        for pos in 0..=n {
            let list = std::mem::take(&mut beams[pos]);
            let list = merge_states(&mut hyps, list, self.opts.beam, ctx_of);
            if pos == n {
                beams[pos] = list;
                break;
            }
            for &h in &list {
                let hy = hyps[h as usize];
                let (pw2, pw1) = ctx_of(&hyps, h);
                for &ni in &starts[pos] {
                    let nd = &nodes[ni as usize];
                    let lm = match &nd.chain {
                        Some(chars) => self.user_lm(pw2, pw1, nd.word, chars),
                        None if pos == 0 => self.lm_first(ctx, nd.word, n == 1),
                        None => self.lm.log_prob(pw2, pw1, nd.word),
                    };
                    let score = hy.score + lm + nd.emit;
                    let id = hyps.len() as u32;
                    hyps.push(Hyp { score, node: ni, prev: h, alt: NO_NODE });
                    beams[nd.end].push(id);
                }
            }
        }

        let mut out: Vec<Candidate> = Vec::new();
        let mut seen: HashSet<String> = HashSet::new();
        let word = |i: u32| nodes[i as usize].text.as_deref().unwrap_or_else(|| self.lex.word_str(nodes[i as usize].word));
        let mut paths = 0;
        k_best(&hyps, &beams[n], |path, score| {
            let text: String = path.iter().map(|&i| word(i)).collect();
            if seen.insert(text.clone()) {
                let segments = path
                    .iter()
                    .map(|&i| {
                        let nd = &nodes[i as usize];
                        Segment { start: nd.start, end: nd.end, text: word(i).to_string(), unk: nd.text.is_some() && !nd.custom, typo: nd.typo }
                    })
                    .collect();
                out.push(Candidate { text, segments, score });
            }
            paths += 1;
            out.len() < n_best && paths < n_best * MAX_PATHS
        });
        out
    }

    /// Lexicon words that start at syllable `start` (every length), scored in
    /// the context of the two preceding word ids `(u, v)`. Returns
    /// `(length_in_syllables, text, score)`, unsorted, duplicates possible.
    pub fn word_candidates(&self, input: &[Syllable], start: usize, ctx: &Context) -> Vec<(usize, String, f64)> {
        let mut out = Vec::new();
        let gamma = if input.len() <= self.opts.short_len { self.opts.prior_gamma_short } else { self.opts.prior_gamma };
        for (len, eid, penalty) in self.matches_at(input, start) {
            let e = self.lex.entry(eid);
            if self.hidden.contains(&e.word) {
                continue;
            }
            let (prior, chain) = self.user_prior_chain(eid, e.word);
            let lm = match &chain {
                Some(chars) => self.user_lm(ctx.u, ctx.v, e.word, chars),
                None => self.lm_first(ctx, e.word, input.len() == 1),
            };
            let score = lm + e.lp_reading + penalty + gamma * prior + self.user_adjust(eid, e.lp_reading);
            out.push((len, self.lex.word_str(e.word).to_string(), score));
        }
        out
    }

    /// The document before the cursor as a context for [`Engine::convert_in_context`]: its last
    /// two words (`BOS` when the text ends a sentence: punctuation, a line break, nothing, or an
    /// unknown word), its last one or two characters that a typed word may complete, and up to 64
    /// characters of the current paragraph for neural long-context reranking.
    pub fn context_of(&self, text: &str) -> Context {
        let neural = trim_neural_prefix(text);
        let tail: Vec<char> = text.chars().rev().take_while(|&c| is_han(c)).take(8).collect();
        if tail.is_empty() {
            return Context { u: BOS, v: BOS, joins: Vec::new(), neural };
        }
        let tail: Vec<char> = tail.into_iter().rev().collect();
        let (u, v) = self.last_words(&tail);
        let mut joins = Vec::new();
        for k in 1..=tail.len().min(2) {
            let end: String = tail[tail.len() - k..].iter().collect();
            let Some(id) = self.lex.word_id(&end).filter(|&id| id > UNK && self.lex.has_entries(id)) else {
                continue;
            };
            let before = self.last_words(&tail[..tail.len() - k]);
            joins.push((end, before, self.lm.log_prob(before.0, before.1, id)));
        }
        Context { u, v, joins, neural }
    }

    fn last_words(&self, chars: &[char]) -> (u32, u32) {
        if chars.is_empty() {
            return (BOS, BOS);
        }
        let text: String = chars.iter().collect();
        let words: Vec<u32> = self.lex.segment(&text);
        let known = |w: u32| if w > UNK && self.lex.has_entries(w) { w } else { BOS };
        match words.as_slice() {
            [] => (BOS, BOS),
            [v] => (BOS, known(*v)),
            [.., u, v] => {
                let v = known(*v);
                (if v == BOS { BOS } else { known(*u) }, v)
            }
        }
    }

    /// ln P(w) for the first word typed after the context: the usual trigram, or, when `w`
    /// completes the end of the text into a known word (一 + 個), the chance that the text's last
    /// characters continue as that word, whichever is larger. `lone`: w is all that is typed.
    fn lm_first(&self, ctx: &Context, w: u32, lone: bool) -> f64 {
        let mut best = if lone && ctx.pair() == (BOS, BOS) {
            self.lm.log_prob_lone(w, self.opts.lone_mix)
        } else {
            self.lm.log_prob(ctx.u, ctx.v, w)
        };
        if !ctx.joins.is_empty() && w > UNK {
            let ws = self.lex.word_str(w);
            for (end, before, lp_end) in &ctx.joins {
                let joined = format!("{end}{ws}");
                if let Some(id) = self.lex.word_id(&joined) {
                    if id > UNK && self.lex.has_entries(id) && !self.hidden.contains(&id) {
                        best = best.max((self.lm.log_prob(before.0, before.1, id) - lp_end).min(0.0));
                    }
                }
            }
        }
        best
    }

    /// The syllable and, with fuzzy sounds on, its counterparts (ㄣ/ㄥ, ㄓ/ㄗ, ㄔ/ㄘ, ㄕ/ㄙ).
    fn fuzzy_alts(&self, syl: Syllable) -> Vec<Syllable> {
        let mut out = vec![syl];
        let f = self.opts.fuzzy;
        if f == 0 {
            return out;
        }
        let (i, m, fin, t) = (syl.initial(), syl.medial(), syl.final_(), syl.tone());
        // 1-based indices into INITIALS / FINALS: ㄓ15 ㄔ16 ㄕ17 ㄗ19 ㄘ20 ㄙ21, ㄣ10 ㄥ12
        let swap_init = |i: u8| -> Option<u8> {
            match i {
                15 | 19 if f & FUZZY_ZH_Z != 0 => Some(if i == 15 { 19 } else { 15 }),
                16 | 20 if f & FUZZY_CH_C != 0 => Some(if i == 16 { 20 } else { 16 }),
                17 | 21 if f & FUZZY_SH_S != 0 => Some(if i == 17 { 21 } else { 17 }),
                _ => None,
            }
        };
        let swap_fin = |x: u8| -> Option<u8> {
            match x {
                10 | 12 if f & FUZZY_EN_ENG != 0 => Some(if x == 10 { 12 } else { 10 }),
                _ => None,
            }
        };
        let i2 = swap_init(i);
        let f2 = swap_fin(fin);
        if let Some(i2) = i2 {
            out.push(Syllable::from_parts(i2, m, fin, t));
        }
        if let Some(f2) = f2 {
            out.push(Syllable::from_parts(i, m, f2, t));
            if let Some(i2) = i2 {
                out.push(Syllable::from_parts(i2, m, f2, t));
            }
        }
        out
    }

    /// The syllable with one symbol typed by a neighbouring key of the same kind (initial for
    /// initial, medial for medial, final for final): ㄎㄧ for ㄋㄧ (d is next to s).
    pub fn typo_alts(&self, syl: Syllable) -> Vec<Syllable> {
        let (i, m, f, t) = (syl.initial(), syl.medial(), syl.final_(), syl.tone());
        let mut out = Vec::new();
        for a in neighbour_parts(0, i) {
            out.push(Syllable::from_parts(a, m, f, t));
        }
        for a in neighbour_parts(1, m) {
            out.push(Syllable::from_parts(i, a, f, t));
        }
        for a in neighbour_parts(2, f) {
            out.push(Syllable::from_parts(i, m, a, t));
        }
        out
    }

    /// With adjacent-key typos on: is `syl` (tone ignored) one key away from a syllable that is,
    /// or can still grow into, a real one?
    pub fn typo_fixable(&self, syl: Syllable) -> bool {
        self.opts.typo && self.typo_alts(syl).into_iter().any(|a| self.is_valid_syllable(a) || self.is_syllable_prefix(a))
    }

    /// Lexicon entries matching the input from syllable `s`, as `(length, entry, penalty)`:
    /// the typed tones checked against each entry, fuzzy spellings tried when switched on, and
    /// with adjacent-key typos on, one syllable per word typed with a neighbouring key.
    fn matches_at(&self, input: &[Syllable], s: usize) -> Vec<(usize, u32, f64)> {
        self.matches_at_ex(input, s).into_iter().map(|(l, e, p, _)| (l, e, p)).collect()
    }

    /// [`Engine::matches_at`], also telling whether a typo of a real syllable was used.
    fn matches_at_ex(&self, input: &[Syllable], s: usize) -> Vec<(usize, u32, f64, bool)> {
        let mut out = Vec::new();
        let max = self.lex.max_len().min(input.len().saturating_sub(s));
        let cap = if self.opts.typo { MAX_TYPO_KEYS } else { MAX_FUZZY_KEYS };
        // Short inputs weigh how common a word is 1 + prior_gamma_short times (see `build_nodes`);
        // for a single character a typo of a real syllable costs as much more there. Otherwise a
        // very common character one key away replaces what was typed correctly: ㄟˋ 欸 became 按,
        // ㄗㄢˋ 讚 became 在. A longer word that fits is evidence of its own and costs the same.
        let lone_typo = if input.len() <= self.opts.short_len { self.opts.typo_penalty * self.opts.prior_gamma_short } else { 0.0 };
        // Toneless spellings of the span so far, with their cost (fuzzy sounds, a typo) and
        // whether a typo was used.
        let mut keys: Vec<(Vec<u16>, f64, bool, bool)> = vec![(Vec::new(), 0.0, false, false)];
        for len in 1..=max {
            let typed = input[s + len - 1];
            let real = self.is_valid_syllable(typed);
            let deliberate = self.deliberate_syl.contains(&typed.raw());
            let mut alts: Vec<(Syllable, f64, bool)> = self
                .fuzzy_alts(typed)
                .into_iter()
                .enumerate()
                .map(|(i, a)| (a, if i > 0 { FUZZY_PENALTY } else { 0.0 }, false))
                .collect();
            if self.opts.typo {
                let cost = match real {
                    true if deliberate => DELIBERATE_TYPO_PENALTY,
                    true => self.opts.typo_penalty,
                    false => self.opts.typo_penalty_invalid,
                };
                alts.extend(self.typo_alts(typed).into_iter().map(|a| (a, cost, true)));
            }
            let mut next = Vec::with_capacity(keys.len() * alts.len());
            'grow: for (k, cost, typo, real_typo) in &keys {
                for (a, c, t) in &alts {
                    if *t && *typo {
                        continue; // one typo per word
                    }
                    if next.len() >= cap {
                        break 'grow;
                    }
                    let mut k2 = k.clone();
                    k2.push(a.toneless().raw());
                    if self.lex.has_prefix(&k2) {
                        next.push((k2, cost + c, *typo || *t, *real_typo || (*t && real)));
                    }
                }
            }
            if next.is_empty() {
                break; // no word continues any spelling of this span
            }
            keys = next;
            for (key, cost, _, real_typo) in &keys {
                for &eid in self.lex.lookup_cow(key).iter() {
                    if self.hidden_entries.contains(&self.lex.entry(eid).source(eid)) {
                        continue;
                    }
                    let e = self.lex.entry(eid);
                    let mut penalty = if len == 1 && *real_typo && !deliberate { cost + lone_typo } else { *cost };
                    let ok = (0..len).all(|j| match self.tone_match_at(input, s, e, j, len) {
                        Some(p) => {
                            penalty += p;
                            true
                        }
                        None => false,
                    });
                    if ok {
                        out.push((len, eid, penalty, *real_typo));
                    }
                }
            }
        }
        out
    }

    /// [`tone_match`] for syllable `j` of entry `e` matched at input position `s`, plus two ways
    /// people type a light-tone syllable of a word that are as good as the light-tone key:
    /// * the character's own tone (上面 typed ㄕㄤˋ ㄇㄧㄢˋ: 面 is ㄇㄧㄢˋ), costing
    ///   [`OWN_TONE_PENALTY`] whether or not "light tones with any tone" is switched on;
    /// * in a doubled character (試試看, 謝謝, 媽媽) the tone typed for the first one, free.
    fn tone_match_at(&self, input: &[Syllable], s: usize, e: &crate::lexicon::Entry, j: usize, len: usize) -> Option<f64> {
        let (typed, entry) = (input[s + j].tone(), e.reading[j].tone());
        let base = tone_match(typed, entry, self.opts.light_tone_lenient, len == 1);
        if entry != 5 || typed == 0 || typed == 5 || len == 1 || base == Some(0.0) {
            return base;
        }
        let text = self.lex.word_str(e.word);
        let Some(c) = text.chars().nth(j) else { return base };
        let own = if j > 0 && text.chars().nth(j - 1) == Some(c) && input[s + j - 1].tone() == typed {
            Some(0.0)
        } else if self.has_own_reading(c, e.reading[j], typed) {
            Some(OWN_TONE_PENALTY)
        } else {
            None
        };
        match (base, own) {
            (Some(a), Some(b)) => Some(a.max(b)),
            (a, b) => a.or(b),
        }
    }

    /// Does character `c` on its own read like `syl` with tone `tone`?
    fn has_own_reading(&self, c: char, syl: Syllable, tone: u8) -> bool {
        let mut buf = [0u8; 4];
        let Some(id) = self.lex.word_id(c.encode_utf8(&mut buf)) else { return false };
        let want = syl.toneless().raw();
        self.lex.word_entry_ids(id).any(|eid| {
            let r = &self.lex.entry(eid).reading;
            r.len() == 1 && r[0].toneless().raw() == want && r[0].tone() == tone
        })
    }

    /// Add built-in words the trained lexicon lacks (`word<TAB>reading` lines; `#` comments).
    /// Like user words they score at least like their own characters in sequence (an unknown
    /// word is not in the corpus statistics), with a smaller bonus ([`BUILTIN_WORD_BONUS`]), so
    /// that a name such as 巴哈姆特 is not split into characters that join their neighbours. Words
    /// the lexicon already has are skipped. Returns how many were added.
    pub fn add_builtin_words(&mut self, tsv: &str) -> usize {
        let mut newly_added: Vec<(&str, Vec<Syllable>)> = Vec::new();
        for line in tsv.lines() {
            let t = line.trim();
            if t.is_empty() || t.starts_with('#') {
                continue;
            }
            let Some((word, reading)) = t.split_once('\t') else { continue };
            self.rerank_keep.insert(word.to_string());
            let reading = crate::bopomofo::parse_reading(reading.trim());
            if reading.len() != word.chars().count() || self.lex.exact_word_id(word).is_some_and(|id| id > UNK && self.lex.has_entries(id)) {
                continue;
            }
            self.lex.add(word, reading.clone(), 1.0);
            newly_added.push((word, reading));
        }
        let added = newly_added.len();
        if added > 0 {
            self.lex.finalize();
            // entry ids are final only after finalize
            for (word, reading) in newly_added {
                if let Some(eid) = self.lex.exact_word_id(word).and_then(|id| self.lex.find_entry(id, &reading)) {
                    self.builtin_entries.insert(eid);
                }
            }
        }
        added
    }

    /// Add readings that the trained lexicon lacks for words it has (`word<TAB>reading` lines,
    /// e.g. 妮 ㄋㄧ, which the dictionary only lists as ㄋㄧˊ), or has as a hardly ever used one
    /// (欸 ㄟˋ, which the corpus counts nearly all gave to ㄞ). A missing one becomes another reading
    /// of the existing word, as likely as its other readings together; a rare one is raised to
    /// [`RARE_READING_SHARE`] (one already likelier is left alone); unlike [`Engine::add_builtin_words`]
    /// it gets no word bonus and no rerank protection. Returns the number of readings added or raised.
    pub fn add_extra_readings(&mut self, tsv: &str) -> usize {
        let mut added = 0;
        for line in tsv.lines() {
            let t = line.trim();
            if t.is_empty() || t.starts_with('#') {
                continue;
            }
            let Some((word, reading)) = t.split_once('\t') else { continue };
            let reading = crate::bopomofo::parse_reading(reading.trim());
            if reading.is_empty() || reading.len() != word.chars().count() {
                continue;
            }
            let Some(id) = self.lex.exact_word_id(word).filter(|&id| id > UNK && self.lex.has_entries(id)) else {
                continue;
            };
            let total = self.lex.word_totals().get(id as usize).copied().unwrap_or(0.0);
            // `add` adds to the count of a reading that is there.
            let missing = match self.lex.find_entry(id, &reading) {
                Some(eid) => {
                    let count = self.lex.entry(eid).count;
                    if count < total * RARE_READING_SHARE {
                        self.deliberate_syl.extend(reading.iter().map(|s| s.raw()));
                    }
                    (total - count) * RARE_READING_SHARE / (1.0 - RARE_READING_SHARE) - count
                }
                None if total > 0.0 => total,
                None => 1.0,
            };
            if missing <= total * 1e-6 {
                continue;
            }
            self.lex.add(word, reading.clone(), missing);
            for s in &reading {
                let t = s.toneless();
                self.valid_syl.insert(t.raw());
                self.prefix_syl.insert(Syllable::from_parts(t.initial(), 0, 0, 0).raw());
                self.prefix_syl.insert(Syllable::from_parts(t.initial(), t.medial(), 0, 0).raw());
            }
            added += 1;
        }
        if added > 0 {
            self.lex.finalize();
            self.bump_gen();
        }
        added
    }

    /// Make dictionary readings that are hardly ever meant a last resort (`word<TAB>reading`
    /// lines, e.g. 那裡 ㄋㄚˇ ㄌㄧˇ, where people mean 哪裡): the word stays in the candidate list but
    /// is not the default for that reading. Its other readings (ㄋㄚˋ ㄌㄧˇ) are unchanged. Call after
    /// the lexicon is complete (entry ids). Returns the number of readings found.
    pub fn demote_readings(&mut self, tsv: &str) -> usize {
        self.demoted_entries.clear();
        for line in tsv.lines() {
            let t = line.trim();
            if t.is_empty() || t.starts_with('#') {
                continue;
            }
            let Some((word, reading)) = t.split_once('\t') else { continue };
            let reading = crate::bopomofo::parse_reading(reading.trim());
            if let Some(eid) = self.lex.exact_word_id(word).and_then(|id| self.lex.find_entry(id, &reading)) {
                self.demoted_entries.insert(eid, reading);
            }
        }
        self.bump_gen();
        self.demoted_entries.len()
    }

    /// Score adjustment for lexicon entry `eid` as a user entry: the bonus, and its reading
    /// probability replaced by 0 (a reading the user chose is not a rare reading).
    fn user_adjust(&self, eid: u32, lp_reading: f64) -> f64 {
        let e = self.lex.entry(eid);
        if self.user_entries.contains(&e.source(eid)) {
            USER_WORD_BONUS - lp_reading.min(0.0)
        } else if self.builtin_entries.contains(&e.source(eid)) {
            BUILTIN_WORD_BONUS - lp_reading.min(0.0)
        } else if let Some(reading) = self.demoted_entries.get(&e.source(eid)) {
            // Only the default changes: once the user picked the word for this reading, it counts
            // like any other.
            let picked = self.learning && self.use_last_words && self.last_word(reading) == Some(self.lex.word_str(e.word));
            if picked { 0.0 } else { DEMOTED_READING_PENALTY }
        } else {
            0.0
        }
    }

    /// Prior (log) and, for a user word of several known characters, those characters. A user
    /// word is at least as likely as its own characters in sequence: the corpus rarely has it as
    /// one word (選字), so on its own it would lose to any other reading built from characters
    /// (選自), above all at the start of a sentence and in short input where the prior counts.
    fn user_prior_chain(&self, eid: u32, word: u32) -> (f64, Option<Vec<u32>>) {
        let own = self.lm.log_prior(word);
        let src = self.lex.entry(eid).source(eid);
        if !self.user_entries.contains(&src) && !self.builtin_entries.contains(&src) {
            return (own, None);
        }
        let text = self.lex.word_str(word);
        if text.chars().count() < 2 {
            return (own, None);
        }
        let mut chars = Vec::new();
        for c in text.chars() {
            match self.lex.word_id(&c.to_string()) {
                Some(id) if id > UNK && self.lex.has_entries(id) => chars.push(id),
                _ => return (own, None),
            }
        }
        let chain_prior: f64 = chars.iter().map(|&c| self.lm.log_prior(c)).sum();
        (own.max(chain_prior), Some(chars))
    }

    /// Language-model score of user word `word` after `(u, v)`: the better of the word itself and
    /// its characters in sequence.
    fn user_lm(&self, u: u32, v: u32, word: u32, chars: &[u32]) -> f64 {
        let (mut a, mut b, mut chain) = (u, v, 0.0);
        for &c in chars {
            chain += self.lm.log_prob(a, b, c);
            a = b;
            b = c;
        }
        self.lm.log_prob(u, v, word).max(chain)
    }

    /// The character the user defined for syllable `syl` (typed with this tone), if any: the
    /// default when that syllable is typed alone.
    /// The lexicon (read-only).
    pub fn lexicon(&self) -> &Lexicon {
        &self.lex
    }

    pub fn user_char(&self, syl: Syllable) -> Option<&str> {
        self.user_chars.get(&syl.raw()).map(|s| s.as_str())
    }

    /// Add a user word and boost it. `weight` is a pseudo-frequency.
    /// Returns false if the word or reading is empty. Call
    /// [`Engine::finish_user_words`] after a batch.
    pub fn add_user_word(&mut self, word: &str, reading: Vec<Syllable>, weight: f64) -> bool {
        if word.is_empty() || reading.is_empty() || reading.len() != word.chars().count() || !weight.is_finite() || weight <= 0.0 {
            return false;
        }
        let existing_id = self.lex.exact_word_id(word);
        let has_base_entry = existing_id.is_some_and(|id| {
            id > UNK && self.lex.word_entry_ids(id).any(|eid| !self.user_added_entries.contains(&eid))
        });
        if !has_base_entry {
            self.user_only.insert(word.to_string());
        }
        let had_reading = existing_id.and_then(|id| self.lex.find_entry(id, &reading)).is_some();
        self.lex.add(word, reading.clone(), 1.0);
        if let Some(id) = self.lex.exact_word_id(word) {
            self.lm.add_boost(id, weight);
            self.hidden.remove(&id);
            if let Some(eid) = self.lex.find_entry(id, &reading) {
                self.user_entries.insert(eid);
                if !had_reading {
                    self.user_added_entries.insert(eid);
                }
                self.hidden_entries.remove(&eid);
            }
            if reading.len() == 1 {
                self.user_chars.insert(reading[0].raw(), word.to_string());
            }
        }
        self.user_word_texts.insert(word.to_string());
        self.bump_gen();
        true
    }

    /// Keep only the user words in `keep` (the words still in user_words.tsv): the others lose
    /// their boost, so they rank like ordinary dictionary words again.
    pub fn retain_user_words(&mut self, keep: &HashSet<String>) {
        let gone: Vec<String> = self.user_word_texts.iter().filter(|w| !keep.contains(*w)).cloned().collect();
        for w in gone {
            if let Some(id) = self.lex.exact_word_id(&w).or_else(|| self.lex.word_id(&w)) {
                self.lm.remove_boost(id);
                let lex = &self.lex;
                self.user_entries.retain(|&eid| lex.entry(eid).word != id);
                self.user_chars.retain(|_, t| *t != w);
                // Hide any custom readings physically added by the user for this word.
                let added_eids: Vec<u32> = self
                    .lex
                    .word_entry_ids(id)
                    .filter(|eid| self.user_added_entries.contains(eid))
                    .collect();
                self.hidden_entries.extend(added_eids);
                // A word the base dictionary does not have disappears completely.
                if self.user_only.remove(&w) {
                    self.hidden.insert(id);
                }
            }
            self.user_word_texts.remove(&w);
            // so that adding the word again loads it again
            self.user_words_seen.retain(|line| line.split('\t').next().map(str::trim) != Some(w.as_str()));
            self.bump_gen();
        }
    }

    /// Reload the user words from the full text of user_words.tsv: words no longer in it lose
    /// their boost, and a word whose line changed (another reading or weight) is loaded again
    /// with the new line, so every edit applies at once. Returns (added, rejected).
    pub fn reload_user_words(&mut self, text: &str) -> io::Result<(usize, usize)> {
        let lines: HashSet<&str> = text
            .lines()
            .map(|l| l.trim().trim_start_matches('\u{feff}'))
            .filter(|l| !l.is_empty() && !l.starts_with('#'))
            .collect();
        let changed: HashSet<String> = self
            .user_words_seen
            .iter()
            .filter(|l| !lines.contains(l.as_str()))
            .filter_map(|l| l.split('\t').next().map(|w| w.trim().to_string()))
            .collect();
        let keep: HashSet<String> = lines
            .iter()
            .filter_map(|l| l.split('\t').next().map(|w| w.trim().to_string()))
            .filter(|w| !changed.contains(w))
            .collect();
        self.retain_user_words(&keep);
        self.load_user_words(io::BufReader::new(text.as_bytes()))
    }

    /// Forget what was learned: `picks` = candidate pick counts and single-character defaults,
    /// `sentences` = the word sequences learned from committed text. User words are kept.
    pub fn reset_learning(&mut self, picks: bool, sentences: bool) {
        if picks {
            self.picks.clear();
            self.unsaved_picks.clear();
            self.last_choice.clear();
            self.unsaved_last_choice.clear();
            self.last_words.clear();
            self.last_word_text_counts.clear();
            self.unsaved_last_words.clear();
            self.mixed_prefs.clear();
            self.unsaved_mixed_prefs.clear();
        }
        if sentences {
            self.lm.clear_overlay();
            self.user_counts.clear();
            self.user_unsaved.clear();
        }
        if picks || sentences {
            self.bump_gen();
        }
    }

    /// Is `text` one of the user's own words (user_words.tsv)?
    pub fn is_user_word(&self, text: &str) -> bool {
        self.user_word_texts.contains(text)
    }

    /// True if any user-defined words are currently loaded.
    pub fn has_user_words(&self) -> bool {
        !self.user_word_texts.is_empty()
    }

    /// Associated phrases: words that most often follow `text` (a word just committed),
    /// most frequent first, at most `n`. Empty when `text` is not a known word.
    pub fn associations(&self, text: &str, n: usize) -> Vec<String> {
        let Some(v) = self.lex.word_id(text).filter(|&id| id > UNK) else { return Vec::new() };
        let mut next: Vec<(u32, f64)> = self
            .lm
            .successors(v)
            .into_iter()
            .filter(|&(w, c)| w > UNK && c >= 2.0 && self.lex.has_entries(w) && !self.hidden.contains(&w))
            .map(|(w, c)| (w, c as f64 * (1.0 + self.pick_count(self.lex.word_str(w)) as f64)))
            .collect();
        next.sort_by(|a, b| b.1.total_cmp(&a.1));
        next.into_iter().take(n).map(|(w, _)| self.lex.word_str(w).to_string()).collect()
    }

    /// Context-aware next-word prediction (associated phrases) using up to 64 characters of
    /// preceding text (`context_text`) when the neural model (`ZLM1`) is loaded and enabled.
    ///
    /// Pools bigram successors of `last_word` together with lexicon-grounded 1–3 char neural
    /// continuations decoded directly from `context_text`, then ranks all candidates jointly by
    /// length-normalized conditional `log P(word | context_text)` plus user pick history.
    /// Falls back cleanly to [`Engine::associations`] when neural reranking is off or unavailable.
    pub fn associations_in_context(&self, last_word: Option<&str>, context_text: &str, n: usize) -> Vec<String> {
        if n == 0 {
            return Vec::new();
        }
        // Cap prefix to 44 chars so `base`, `base+c1`, `base+w2`, and `score_continuations` all
        // stay within `ZlmScorer::stable_prefix_cap()` (48) with zero KV-cache left-shift thrashing.
        let prefix_full = trim_neural_prefix(context_text);
        let prefix: String = {
            let chars: Vec<char> = prefix_full.chars().collect();
            if chars.len() > 44 {
                chars[chars.len() - 44..].iter().collect()
            } else {
                prefix_full
            }
        };
        let Some(r) = self.rerank.get().filter(|_| self.use_rerank && !prefix.is_empty()) else {
            return last_word.map(|w| self.associations(w, n)).unwrap_or_default();
        };

        let mut pool: Vec<String> = Vec::with_capacity(48);
        let mut seen_norm: HashSet<String> = HashSet::with_capacity(64);
        let mut known_lps: HashMap<String, f64> = HashMap::with_capacity(48);
        let mut push_word = |w: String, lp: Option<f64>| {
            if w.is_empty() || !w.chars().all(is_han) {
                return;
            }
            let norm = w.replace('臺', "台");
            if let Some(v) = lp {
                known_lps.entry(norm.clone()).or_insert(v);
            }
            if seen_norm.insert(norm) {
                pool.push(w);
            }
        };

        // 1. Bigram successors of the last committed word (includes 2–4 char phrases and learned overlay).
        if let Some(lw) = last_word {
            for w in self.associations(lw, 28) {
                push_word(w, None);
            }
        }

        // 2. Neural 1–3 char lexicon-grounded continuations conditioned on the prefix.
        let known_word = |s: &str, min_freq: f64| -> bool {
            let Some(id) = self.lex.word_id(s).filter(|&id| id > UNK && self.lex.has_entries(id) && !self.hidden.contains(&id)) else {
                return false;
            };
            self.lm.count(id) >= min_freq || self.user_word_texts.contains(s) || self.rerank_keep.contains(s)
        };

        if let Some(first_chars) = r.next_chars(&prefix, 14) {
            let mut top2: Vec<(String, f64)> = Vec::new();
            for (idx, (c1, lp1)) in first_chars.into_iter().enumerate() {
                if lp1 < -5.5 {
                    break;
                }
                let s1 = c1.to_string();
                if known_word(&s1, 50.0) {
                    push_word(s1.clone(), Some(lp1));
                }
                if idx < 10 {
                    let p1 = format!("{prefix}{c1}");
                    if let Some(second_chars) = r.next_chars(&p1, 8) {
                        for (c2, lp2) in second_chars {
                            if lp1 + lp2 < -7.5 {
                                break;
                            }
                            let mut w2 = String::with_capacity(6);
                            w2.push(c1);
                            w2.push(c2);
                            if known_word(&w2, 2.0) {
                                push_word(w2.clone(), Some(lp1 + lp2));
                                if top2.len() < 4 && lp1 + lp2 > -6.0 {
                                    top2.push((w2, lp1 + lp2));
                                }
                            }
                        }
                    }
                }
            }
            // Extend top 2 two-character continuations by 1 step to catch common 3-char phrases.
            top2.sort_by(|a, b| b.1.total_cmp(&a.1));
            for (w2, lp12) in top2.into_iter().take(2) {
                let p2 = format!("{prefix}{w2}");
                if let Some(third_chars) = r.next_chars(&p2, 6) {
                    for (c3, lp3) in third_chars {
                        if lp12 + lp3 < -8.0 {
                            break;
                        }
                        let w3 = format!("{w2}{c3}");
                        if known_word(&w3, 2.0) {
                            push_word(w3, Some(lp12 + lp3));
                        }
                    }
                }
            }
        }

        if pool.is_empty() {
            return Vec::new();
        }

        // Reuse exact logprobs already computed by `next_chars`; only score remaining bigram pool items.
        let mut lps: Vec<Option<f64>> = Vec::with_capacity(pool.len());
        let mut missing_idx: Vec<usize> = Vec::new();
        let mut missing_refs: Vec<&str> = Vec::new();
        for (i, w) in pool.iter().enumerate() {
            let norm = w.replace('臺', "台");
            if let Some(&v) = known_lps.get(&norm) {
                lps.push(Some(v));
            } else {
                lps.push(None);
                missing_idx.push(i);
                missing_refs.push(w.as_str());
            }
        }
        if !missing_refs.is_empty() {
            let Some(scored_missing) = r.score_continuations(&prefix, &missing_refs) else {
                return last_word.map(|w| self.associations(w, n)).unwrap_or_default();
            };
            for (idx, lp) in missing_idx.into_iter().zip(scored_missing) {
                lps[idx] = Some(lp);
            }
        }
        let lps: Vec<f64> = lps.into_iter().map(|v| v.unwrap_or(-20.0)).collect();

        // Light penalty on bare 1-char grammatical particles and bound prefixes so meaningful
        // multi-character next words rank above single-character fragments.
        const PARTICLES: &[char] = &['的', '了', '著', '得', '地', '在', '把', '將', '從', '向', '與', '及', '而', '之'];
        let multi_initials: HashSet<char> = pool
            .iter()
            .filter(|w| w.chars().count() >= 2)
            .filter_map(|w| w.chars().next())
            .collect();
        let mut scored: Vec<(String, f64)> = pool
            .into_iter()
            .zip(lps)
            .map(|(w, lp)| {
                let len = w.chars().count().max(1);
                // Fixed per-extra-char reward avoids discounting improbable first characters.
                let len_bonus = 1.55 * (len.saturating_sub(1) as f64);
                let first_c = w.chars().next();
                let particle_pen = if len == 1 && first_c.is_some_and(|c| PARTICLES.contains(&c)) {
                    -1.4
                } else if len == 1 && first_c.is_some_and(|c| multi_initials.contains(&c)) {
                    -0.4
                } else {
                    0.0
                };
                let pick_bonus = 0.5 * (1.0 + self.pick_count(&w) as f64).ln();
                (w, lp + len_bonus + particle_pen + pick_bonus)
            })
            .collect();
        scored.sort_by(|a, b| b.1.total_cmp(&a.1));
        scored.into_iter().take(n).map(|(w, _)| w).collect()
    }

    /// Recompute lexicon statistics after adding user words.
    pub fn finish_user_words(&mut self) {
        self.lex.finalize();
    }

    /// Load user words: `word[<TAB>reading[<TAB>weight]]` per line. When the
    /// reading is missing it is derived from the most frequent reading of each
    /// character. Lines already loaded are skipped. Returns (added, rejected).
    pub fn load_user_words<R: BufRead>(&mut self, r: R) -> io::Result<(usize, usize)> {
        let (mut added, mut rejected) = (0, 0);
        for line in r.lines() {
            let line = line?;
            let t = line.trim().trim_start_matches('\u{feff}');
            if t.is_empty() || t.starts_with('#') {
                continue;
            }
            if self.user_words_seen.contains(t) {
                continue;
            }
            let mut it = t.split('\t');
            let word = it.next().unwrap_or("").trim();
            let reading_s = it.next().map(str::trim).unwrap_or("");
            let weight = it
                .next()
                .and_then(|w| w.trim().parse::<f64>().ok())
                .filter(|w| w.is_finite() && *w > 0.0)
                .unwrap_or(20000.0);
            let reading = if reading_s.is_empty() {
                self.lex.auto_reading(word)
            } else {
                Some(crate::bopomofo::parse_reading(reading_s))
            };
            let ok = match reading {
                Some(r) => self.add_user_word(word, r, weight),
                None => false,
            };
            if ok {
                self.user_words_seen.insert(t.to_string());
                added += 1;
            } else {
                rejected += 1;
            }
        }
        if added > 0 {
            self.finish_user_words();
        }
        Ok((added, rejected))
    }

    /// Learn from a committed sentence (list of words the user accepted).
    /// Is `s` (tone ignored) a syllable of the language?
    pub fn is_valid_syllable(&self, s: Syllable) -> bool {
        self.valid_syl.contains(&s.toneless().raw())
    }
    /// Is `s` (with its tone; any tone when it has none) how a measure word or unit starts: 個, 年,
    /// 公(斤)? Such a syllable right after digits means a number (10個), see `MEASURE_WORDS`.
    pub fn starts_measure_word(&self, s: Syllable) -> bool {
        self.lex.lookup(&[s.toneless().raw()]).iter().any(|&id| {
            let e = self.lex.entry(id);
            let w = self.lex.word_str(e.word);
            !e.is_alias()
                && (s.tone() == 0 || e.reading.first().is_some_and(|r| r.tone() == s.tone()))
                && MEASURE_WORDS.iter().any(|m| m.starts_with(w))
        })
    }
    /// Can `s` (tone ignored) still grow into a valid syllable (initial, or initial + medial)?
    pub fn is_syllable_prefix(&self, s: Syllable) -> bool {
        self.prefix_syl.contains(&s.toneless().raw())
    }

    /// Turn learning from the user's choices on or off. Off: nothing new is learned and what was
    /// learned before (n-gram overlay, pick counts) is ignored until it is turned back on.
    /// User-defined words are not affected.
    pub fn set_learning(&mut self, on: bool) {
        self.learning = on;
        self.lm.use_overlay = on;
        self.bump_gen();
    }
    pub fn learning(&self) -> bool {
        self.learning
    }

    /// The user picked `text` from a candidate list.
    pub fn record_pick(&mut self, text: &str) {
        if !self.learning {
            return;
        }
        let e = self.picks.entry(text.to_string()).or_default();
        *e = e.saturating_add(1);
        self.unsaved_picks.push(text.to_string());
        self.bump_gen();
        if self.picks.len() > MAX_PICKS + 1024 {
            let mut all: Vec<(String, u32)> = self.picks.drain().collect();
            all.sort_by(|x, y| y.1.cmp(&x.1).then_with(|| x.0.cmp(&y.0)));
            all.truncate(MAX_PICKS);
            self.picks = all.into_iter().collect();
        }
    }
    pub fn pick_count(&self, text: &str) -> u32 {
        if self.learning { self.picks.get(text).copied().unwrap_or(0) } else { 0 }
    }
    /// Ordering bonus (log scale) for candidates the user picked before.
    pub fn pick_bonus(&self, text: &str) -> f64 {
        3.0 * (1.0 + self.pick_count(text) as f64).ln()
    }
    /// The user chose `text` for the single syllable `syl` and committed it: next time that
    /// syllable is typed alone, `text` is the default.
    pub fn record_last_choice(&mut self, syl: Syllable, text: &str) {
        if !self.learning {
            return;
        }
        self.last_choice.insert(syl.raw(), text.to_string());
        self.unsaved_last_choice.push((syl.raw(), text.to_string()));
        self.bump_gen();
    }
    pub fn last_choice(&self, syl: Syllable) -> Option<&str> {
        if !self.learning {
            return None;
        }
        self.last_choice.get(&syl.raw()).map(|s| s.as_str())
    }
    /// Forget what was learned about `text`: its pick count and any syllable for which it is the
    /// remembered single-character choice. (Recorded so the files can replay it.)
    /// Only that word: what was learned about other words (and the user words) stays.
    pub fn forget(&mut self, text: &str) {
        if self.picks.remove(text).is_some() {
            self.unsaved_picks.push(format!("\t{text}")); // a line starting with TAB resets the count
        }
        let syls: Vec<u16> = self.last_choice.iter().filter(|(_, t)| t.as_str() == text).map(|(&k, _)| k).collect();
        for k in syls {
            self.last_choice.remove(&k);
            self.unsaved_last_choice.push((k, String::new())); // an empty text removes the entry
        }
        let keys: Vec<Vec<u16>> = self.last_words.iter().filter(|(_, t)| t.as_str() == text).map(|(k, _)| k.clone()).collect();
        for k in keys {
            self.remove_last_word_key(&k);
            self.unsaved_last_words.push((k, String::new()));
        }
        let mk = text.trim().to_ascii_lowercase();
        if !mk.is_empty() && self.mixed_prefs.remove(&mk).is_some() {
            self.unsaved_mixed_prefs.push((mk, None));
        }
        // Sentence learning: match both `text` and its canonical lexicon form (台/臺).
        let canon = self.lex.word_id(text).filter(|&id| id > UNK).map(|id| self.lex.word_str(id).to_string());
        let matches_word = |s: &str| s == text || canon.as_deref() == Some(s);
        let has = |k: &(String, String, String)| matches_word(&k.0) || matches_word(&k.1) || matches_word(&k.2);
        let before = self.user_counts.len();
        self.user_counts.retain(|k, _| !has(k));
        self.user_unsaved.retain(|k| !has(k));
        if self.user_counts.len() != before {
            self.user_forgotten.push(text.to_string());
            if let Some(c) = canon.filter(|c| c != text) {
                self.user_forgotten.push(c);
            }
            self.rebuild_overlay();
        }
        self.bump_gen();
    }

    fn insert_last_word_key(&mut self, key: Vec<u16>, text: String) {
        if let Some(old) = self.last_words.insert(key, text.clone()) {
            if let Some(c) = self.last_word_text_counts.get_mut(&old) {
                *c = c.saturating_sub(1);
                if *c == 0 {
                    self.last_word_text_counts.remove(&old);
                }
            }
        }
        *self.last_word_text_counts.entry(text).or_default() += 1;
        if self.last_words.len() > MAX_LAST_WORDS + 1024 {
            let mut all: Vec<(Vec<u16>, String)> = self.last_words.drain().collect();
            all.sort_by(|a, b| a.0.cmp(&b.0));
            all.truncate(MAX_LAST_WORDS);
            self.last_word_text_counts.clear();
            for (k, v) in all {
                *self.last_word_text_counts.entry(v.clone()).or_default() += 1;
                self.last_words.insert(k, v);
            }
        }
    }

    fn remove_last_word_key(&mut self, key: &[u16]) {
        if let Some(old) = self.last_words.remove(key) {
            if let Some(c) = self.last_word_text_counts.get_mut(&old) {
                *c = c.saturating_sub(1);
                if *c == 0 {
                    self.last_word_text_counts.remove(&old);
                }
            }
        }
    }

    /// The model overlay again from the learned word sequences (after some were forgotten).
    fn rebuild_overlay(&mut self) {
        self.lm.clear_overlay();
        let all: Vec<((String, String, String), u32)> = self.user_counts.iter().map(|(k, &n)| (k.clone(), n)).collect();
        for ((a, b, c), n) in all {
            if let (Some(ia), Some(ib), Some(ic)) = (self.lex.word_id(&a), self.lex.word_id(&b), self.lex.word_id(&c)) {
                if ic > UNK {
                    self.lm.add_observation(ia, ib, ic, self.opts.user_weight * n as f64);
                }
            }
        }
    }

    /// The user chose `text` (two or more characters, one per syllable) for `syls` and committed
    /// it: from now on it is used wherever that reading is typed, unless the context asks for
    /// another word (as for a user word).
    ///
    /// When all syllables have explicit tones (standard mode), the exact toned reading is used so
    /// unrelated tone patterns (e.g. 時間 vs 事件) do not overwrite each other. When any syllable
    /// is untoned (toneless mode), the toneless key is used.
    pub fn record_last_word(&mut self, syls: &[Syllable], text: &str) {
        if !self.learning || syls.len() < 2 || text.chars().count() != syls.len() {
            return;
        }
        let all_toned = syls.iter().all(|s| s.tone() != 0);
        let key: Vec<u16> = if all_toned {
            syls.iter().map(|s| s.raw()).collect()
        } else {
            syls.iter().map(|s| s.toneless().raw()).collect()
        };
        if self.last_words.get(&key).map(|t| t.as_str()) == Some(text) {
            return;
        }
        self.insert_last_word_key(key.clone(), text.to_string());
        self.unsaved_last_words.push((key, text.to_string()));
        self.bump_gen();
    }
    /// The word the user chose last for this reading, preferring an exact toned match and falling
    /// back to a toneless entry (for toneless mode and legacy `last_choice.tsv` records).
    pub fn last_word(&self, syls: &[Syllable]) -> Option<&str> {
        if !self.learning || syls.len() < 2 {
            return None;
        }
        if syls.iter().all(|s| s.tone() != 0) {
            let toned: Vec<u16> = syls.iter().map(|s| s.raw()).collect();
            if let Some(t) = self.last_words.get(&toned) {
                return Some(t.as_str());
            }
        }
        let toneless: Vec<u16> = syls.iter().map(|s| s.toneless().raw()).collect();
        self.last_words.get(&toneless).map(|s| s.as_str())
    }

    /// Remember a user's mixed Chinese-English preference or personal English word (F1):
    /// `english = true` marks `keys` as preferred/known English; `english = false` marks `keys`
    /// as preferred Chinese (when the user converted an English item back to Bopomofo).
    pub fn record_mixed_pref(&mut self, keys: &str, english: bool) {
        if !self.learning {
            return;
        }
        let k = keys.trim().to_ascii_lowercase();
        if k.is_empty() || k.len() > 32 || !k.is_ascii() || k.bytes().any(|b| b <= b' ' || b == 0x7f) {
            return;
        }
        if self.mixed_prefs.get(&k) == Some(&english) {
            return;
        }
        if self.mixed_prefs.len() >= MAX_MIXED_PREFS && !self.mixed_prefs.contains_key(&k) {
            return;
        }
        self.mixed_prefs.insert(k.clone(), english);
        self.unsaved_mixed_prefs.push((k, Some(english)));
        self.bump_gen();
    }

    /// Learned mixed-input preference for `keys` (`Some(true)` = English, `Some(false)` = Chinese).
    pub fn mixed_pref(&self, keys: &str) -> Option<bool> {
        if !self.learning {
            return None;
        }
        let k = keys.trim().to_ascii_lowercase();
        self.mixed_prefs.get(&k).copied()
    }

    /// True when `word` is in the built-in English lexicon or learned as a personal English word
    /// (and not explicitly overridden to Chinese by the user).
    pub fn is_known_english(&self, word: &str) -> bool {
        match self.mixed_pref(word) {
            Some(v) => v,
            None => crate::english::is_word(word),
        }
    }

    /// True when `word` is a common English word (`tier >= min_tier`) or learned personal English.
    pub fn is_common_english(&self, word: &str, min_tier: u8) -> bool {
        match self.mixed_pref(word) {
            Some(v) => v,
            None => crate::english::is_common_word(word, min_tier),
        }
    }

    /// True when `word` is a known (built-in or personal) English word (len >= 2) plus trailing digits.
    pub fn is_english_plus_digits(&self, word: &str) -> bool {
        let bytes = word.as_bytes();
        let mut split = bytes.len();
        while split > 0 && bytes[split - 1].is_ascii_digit() {
            split -= 1;
        }
        if split == bytes.len() || split < 2 {
            return false;
        }
        self.is_known_english(&word[..split])
    }

    /// New last-choice records as `syllable<TAB>text` lines (syllable = packed number); marks them saved.
    pub fn take_unsaved_last_choices(&mut self) -> String {
        let mut out = String::new();
        for (k, t) in self.unsaved_last_choice.drain(..) {
            out.push_str(&format!("{}\t{}\n", k, t));
        }
        for (k, t) in self.unsaved_last_words.drain(..) {
            out.push_str(&format!("{}\t{}\n", word_key(&k), t));
        }
        for (k, v) in self.unsaved_mixed_prefs.drain(..) {
            let val = match v {
                Some(true) => "1",
                Some(false) => "0",
                None => "",
            };
            out.push_str(&format!("en:{}\t{}\n", k, val));
        }
        out
    }
    /// The whole last-choice file, compacted (one line per syllable, sorted).
    pub fn save_last_choices<W: Write>(&self, mut w: W) -> io::Result<()> {
        let mut all: Vec<_> = self.last_choice.iter().collect();
        all.sort();
        for (k, t) in all {
            writeln!(w, "{k}\t{t}")?;
        }
        let mut words: Vec<_> = self.last_words.iter().map(|(k, t)| (word_key(k), t)).collect();
        words.sort();
        for (k, t) in words {
            writeln!(w, "{k}\t{t}")?;
        }
        let mut prefs: Vec<_> = self.mixed_prefs.iter().collect();
        prefs.sort();
        for (k, &v) in prefs {
            writeln!(w, "en:{k}\t{}", if v { "1" } else { "0" })?;
        }
        Ok(())
    }
    pub fn last_choices_len(&self) -> usize {
        self.last_choice.len() + self.last_words.len() + self.mixed_prefs.len()
    }
    /// Load last-choice records; later lines win. Returns the number of lines read.
    pub fn load_last_choices<R: BufRead>(&mut self, r: R) -> io::Result<usize> {
        let mut n = 0;
        for line in r.lines() {
            let line = line?;
            if let Some((k, t)) = line.trim_end_matches(['\r', '\n']).split_once('\t') {
                if let Some(mk) = k.strip_prefix("en:") {
                    if !mk.is_empty() && mk.len() <= 32 && mk.is_ascii() {
                        n += 1;
                        match t {
                            "1" => {
                                if self.mixed_prefs.len() < MAX_MIXED_PREFS || self.mixed_prefs.contains_key(mk) {
                                    self.mixed_prefs.insert(mk.to_string(), true);
                                }
                            }
                            "0" => {
                                if self.mixed_prefs.len() < MAX_MIXED_PREFS || self.mixed_prefs.contains_key(mk) {
                                    self.mixed_prefs.insert(mk.to_string(), false);
                                }
                            }
                            "" => {
                                self.mixed_prefs.remove(mk);
                            }
                            _ => {}
                        }
                    }
                } else if let Ok(k) = k.parse::<u16>() {
                    n += 1;
                    if t.is_empty() {
                        self.last_choice.remove(&k); // forgotten
                    } else {
                        self.last_choice.insert(k, t.to_string());
                    }
                } else if k.contains(',') {
                    // a word: syllables joined by commas (older versions skip these lines)
                    let Ok(key) = k.split(',').map(|x| x.parse::<u16>()).collect::<Result<Vec<u16>, _>>() else { continue };
                    n += 1;
                    if t.is_empty() {
                        self.remove_last_word_key(&key);
                    } else {
                        self.insert_last_word_key(key, t.to_string());
                    }
                }
            }
        }
        if n > 0 {
            self.bump_gen();
        }
        Ok(n)
    }

    /// New picks as lines to append to the picks file; marks them saved.
    pub fn take_unsaved_picks(&mut self) -> String {
        let mut out = String::new();
        for p in self.unsaved_picks.drain(..) {
            out.push_str(&p);
            out.push('\n');
        }
        out
    }
    /// Load a picks file: lines `text<TAB>count`, or just `text` (one line per pick, older files);
    /// a line `<TAB>text` forgets the text. Returns the number of lines read.
    pub fn load_picks<R: BufRead>(&mut self, r: R) -> io::Result<usize> {
        let mut lines = 0;
        for line in r.lines() {
            let line = line?;
            let t = line.trim_end_matches(['\r', '\n']);
            if t.is_empty() {
                continue;
            }
            lines += 1;
            if let Some(forgotten) = t.strip_prefix('\t') {
                self.picks.remove(forgotten);
            } else {
                let (text, n) = match t.split_once('\t') {
                    Some((text, n)) => (text, n.trim().parse::<u32>().unwrap_or(1).max(1)),
                    None => (t, 1),
                };
                let e = self.picks.entry(text.to_string()).or_default();
                *e = e.saturating_add(n);
            }
        }
        if self.picks.len() > MAX_PICKS {
            let mut all: Vec<(String, u32)> = self.picks.drain().collect();
            all.sort_by(|x, y| y.1.cmp(&x.1).then_with(|| x.0.cmp(&y.0)));
            all.truncate(MAX_PICKS);
            self.picks = all.into_iter().collect();
        }
        if lines > 0 {
            self.bump_gen();
        }
        Ok(lines)
    }

    /// The whole picks file, compacted (`text<TAB>count`, sorted).
    pub fn save_picks<W: Write>(&self, mut w: W) -> io::Result<()> {
        let mut all: Vec<_> = self.picks.iter().collect();
        all.sort();
        for (t, n) in all {
            writeln!(w, "{t}\t{n}")?;
        }
        Ok(())
    }
    pub fn picks_len(&self) -> usize {
        self.picks.len()
    }

    pub fn learn(&mut self, words: &[&str]) {
        if !self.learning {
            return;
        }
        let (mut u, mut v) = (BOS, BOS);
        for w in words {
            match self.lex.word_id(w) {
                Some(id) if id > UNK => {
                    self.lm.add_observation(u, v, id, self.opts.user_weight);
                    let key = (
                        self.lex.word_str(u).to_string(),
                        self.lex.word_str(v).to_string(),
                        self.lex.word_str(id).to_string(),
                    );
                    let e = self.user_counts.entry(key.clone()).or_default();
                    *e = e.saturating_add(1);
                    self.user_unsaved.push(key);
                    u = v;
                    v = id;
                }
                _ => {
                    u = v;
                    v = UNK;
                }
            }
        }
        if self.user_counts.len() > MAX_USER_TRIGRAMS + 1024 {
            let mut all: Vec<((String, String, String), u32)> = self.user_counts.drain().collect();
            all.sort_by(|x, y| y.1.cmp(&x.1).then_with(|| x.0.cmp(&y.0)));
            all.truncate(MAX_USER_TRIGRAMS);
            self.user_counts = all.into_iter().collect();
            self.rebuild_overlay();
        }
        self.bump_gen();
    }

    /// TSV lines (`word<TAB>word<TAB>word<TAB>count`) for what was learned since the last call,
    /// sorted (not in the order typed); marks them persisted. Append the result to the user file.
    pub fn take_unsaved_user_lines(&mut self) -> String {
        let mut counts: Vec<((String, String, String), u32)> = Vec::new();
        self.user_unsaved.sort();
        for k in self.user_unsaved.drain(..) {
            match counts.last_mut() {
                Some((last, n)) if *last == k => *n += 1,
                _ => counts.push((k, 1)),
            }
        }
        // Forgotten words first ("<TAB><TAB><TAB>word": drop what was read before for it), then
        // what was learned after.
        let mut out: String = self.user_forgotten.drain(..).map(|w| format!("\t\t\t{w}\n")).collect();
        out.extend(counts.iter().map(|((a, b, c), n)| format!("{a}\t{b}\t{c}\t{n}\n")));
        out
    }

    /// The whole user file, compacted: one line per word sequence with its count, sorted.
    pub fn save_user<W: Write>(&self, mut w: W) -> io::Result<()> {
        let mut all: Vec<_> = self.user_counts.iter().collect();
        all.sort();
        for ((a, b, c), n) in all {
            writeln!(w, "{a}\t{b}\t{c}\t{n}")?;
        }
        Ok(())
    }

    /// Number of distinct learned word sequences.
    pub fn user_sequences(&self) -> usize {
        self.user_counts.len()
    }

    /// Load a user file: lines `word<TAB>word<TAB>word[<TAB>count]` (older files have one line per
    /// occurrence). Beyond [`MAX_USER_TRIGRAMS`] distinct sequences the most frequent are kept.
    /// Returns the number of lines read.
    pub fn load_user<R: BufRead>(&mut self, r: R) -> io::Result<usize> {
        let mut lines = 0;
        let mut counts: HashMap<(String, String, String), u32> = HashMap::new();
        let mut forgotten: Vec<String> = Vec::new();
        for line in r.lines() {
            let line = line?;
            let mut it = line.trim_end_matches('\r').split('\t');
            let (Some(a), Some(b), Some(c)) = (it.next(), it.next(), it.next()) else { continue };
            if a.is_empty() && b.is_empty() && c.is_empty() {
                // a forgotten word: what was read before about it no longer counts
                if let Some(w) = it.next().map(str::trim).filter(|w| !w.is_empty()) {
                    lines += 1;
                    counts.retain(|k, _| k.0 != w && k.1 != w && k.2 != w);
                    forgotten.push(w.to_string());
                }
                continue;
            }
            let n: u32 = it.next().and_then(|n| n.trim().parse().ok()).unwrap_or(1).max(1);
            lines += 1;
            let e = counts.entry((a.to_string(), b.to_string(), c.to_string())).or_default();
            *e = e.saturating_add(n);
        }
        // Forgotten after what was loaded before (e.g. read again while another program forgot it).
        if !forgotten.is_empty() {
            let before = self.user_counts.len();
            self.user_counts.retain(|k, _| !forgotten.iter().any(|w| k.0 == *w || k.1 == *w || k.2 == *w));
            if self.user_counts.len() != before {
                self.rebuild_overlay();
            }
        }
        let mut all: Vec<_> = counts.into_iter().collect();
        if all.len() > MAX_USER_TRIGRAMS {
            all.sort_by(|x, y| y.1.cmp(&x.1).then_with(|| x.0.cmp(&y.0)));
            all.truncate(MAX_USER_TRIGRAMS);
        }
        for (k, n) in all {
            let (Some(ia), Some(ib), Some(ic)) = (self.lex.word_id(&k.0), self.lex.word_id(&k.1), self.lex.word_id(&k.2)) else {
                continue;
            };
            if ic > UNK {
                self.lm.add_observation(ia, ib, ic, self.opts.user_weight * n as f64);
                let e = self.user_counts.entry(k).or_default();
                *e = e.saturating_add(n);
            }
        }
        if self.user_counts.len() > MAX_USER_TRIGRAMS {
            let mut merged: Vec<((String, String, String), u32)> = self.user_counts.drain().collect();
            merged.sort_by(|x, y| y.1.cmp(&x.1).then_with(|| x.0.cmp(&y.0)));
            merged.truncate(MAX_USER_TRIGRAMS);
            self.user_counts = merged.into_iter().collect();
            self.rebuild_overlay();
        }
        self.bump_gen();
        Ok(lines)
    }

    // ------------------------------------------------- symbol-level lattice (toneless stream)

    /// Build the symbol-level syllable DAG over `tokens`: at each token position `i`, list all
    /// valid 1–3 symbol syllables starting at `i` that respect strict slot order (`initial <
    /// medial < final`), explicit tone boundaries, and lexicon/Mandarin syllable validity.
    fn build_syllable_dag(&self, tokens: &[StreamToken]) -> Vec<Vec<SylEdge>> {
        let m = tokens.len();
        let mut dag = vec![Vec::new(); m];
        for i in 0..m {
            let mut parts = [0u8; 3];
            let mut prev_slot: i8 = -1;
            let pt = tokens[i].prefix_tone;
            for k in 1..=3 {
                if i + k > m {
                    break;
                }
                let tok = tokens[i + k - 1];
                if k > 1 && tok.prefix_tone != 0 {
                    break; // prefix light tone forces a new syllable start
                }
                if (tok.slot as i8) <= prev_slot {
                    break; // slot order violated
                }
                parts[tok.slot as usize] = tok.val;
                prev_slot = tok.slot as i8;
                let st = tok.suffix_tone;
                // Space after a prefix-light-tone syllable (`˙ㄇㄣ `) terminates the light-tone syllable.
                let tone_ok = pt == 0 || st == 0 || pt == st || (pt == 5 && st == 1);
                if tone_ok {
                    let tone = if pt == 5 && st == 1 { 5 } else if st != 0 { st } else { pt };
                    let syl = Syllable::from_parts(parts[0], parts[1], parts[2], tone);
                    let valid = self.is_valid_syllable(syl)
                        || (self.opts.fuzzy != 0
                            && self.fuzzy_alts(syl).into_iter().skip(1).any(|a| self.is_valid_syllable(a)))
                        || (self.opts.typo && self.typo_alts(syl).into_iter().any(|a| self.is_valid_syllable(a)));
                    if valid {
                        dag[i].push(SylEdge { end: i + k, syl });
                    }
                }
                if st != 0 {
                    break; // explicit suffix tone forces syllable end here
                }
            }
        }
        dag
    }

    /// Minimum number of syllables (or UNK fallback steps) needed to cover `tokens[0..m]`.
    fn min_stream_syllables(dag: &[Vec<SylEdge>]) -> usize {
        let m = dag.len();
        let mut dp = vec![usize::MAX / 2; m + 1];
        dp[0] = 0;
        for i in 0..m {
            let cur = dp[i];
            if cur >= usize::MAX / 4 {
                continue;
            }
            if dag[i].is_empty() {
                dp[i + 1] = dp[i + 1].min(cur + 1);
            } else {
                for e in &dag[i] {
                    dp[e.end] = dp[e.end].min(cur + 1);
                }
                dp[i + 1] = dp[i + 1].min(cur + 1);
            }
        }
        dp[m]
    }

    /// Enumerate all lexicon entries matching any valid syllable path in `dag` starting at `start`.
    /// When `prune_single` is true (during beam search), untoned single-character entries are
    /// pruned to [`TOP_K_TONELESS_CHAR`] highest-frequency entries (always retaining user/builtin/
    /// measure entries) to keep decoding latency low.
    fn matches_at_stream(
        &self,
        dag: &[Vec<SylEdge>],
        start: usize,
        after_number: bool,
        prune_single: bool,
    ) -> Vec<(usize, u32, f64, Vec<Syllable>, Vec<usize>)> {
        let mut out = Vec::new();
        let max_depth = self.lex.max_len();
        // Explore exact (non-fuzzy) paths first via BFS queue so fuzzy alternatives can never
        // exhaust `MAX_STREAM_PATHS` before exact dictionary words are found.
        // Queue items: (position, toneless key, typed syllables, their ends, cost, typo used).
        type Item = (usize, Vec<u16>, Vec<Syllable>, Vec<usize>, f64, bool);
        let mut exact_q: std::collections::VecDeque<Item> = std::collections::VecDeque::new();
        let mut fuzzy_q: std::collections::VecDeque<Item> = std::collections::VecDeque::new();
        exact_q.push_back((start, Vec::new(), Vec::new(), Vec::new(), 0.0, false));
        let mut explored = 0usize;

        while let Some((pos, key, syls, ends, cost, typo_used)) = exact_q.pop_front().or_else(|| fuzzy_q.pop_front()) {
            if pos >= dag.len() {
                continue;
            }
            for &edge in &dag[pos] {
                // Fuzzy spellings, then (adjacent-key typos on, at most one per word) the syllable
                // with one symbol typed by a neighbouring key, as in `matches_at_ex`.
                let mut alts: Vec<(Syllable, f64, bool)> = self
                    .fuzzy_alts(edge.syl)
                    .into_iter()
                    .enumerate()
                    .map(|(i, a)| (a, if i > 0 { FUZZY_PENALTY } else { 0.0 }, false))
                    .collect();
                // Without tones a real syllable is too ambiguous to second-guess (it measurably hurts
                // clean typing), so only a syllable that cannot exist as typed is corrected.
                if self.opts.typo && !typo_used && !self.is_valid_syllable(edge.syl) {
                    let c = TONELESS_TYPO_PENALTY;
                    alts.extend(self.typo_alts(edge.syl).into_iter().filter(|&a| self.is_valid_syllable(a)).map(|a| (a, c, true)));
                }
                for (alt, fcost, is_typo) in alts {
                    if explored >= MAX_STREAM_PATHS {
                        return out;
                    }
                    let mut next_key = Vec::with_capacity(key.len() + 1);
                    next_key.extend_from_slice(&key);
                    next_key.push(alt.toneless().raw());
                    if !self.lex.has_prefix(&next_key) {
                        continue;
                    }
                    explored += 1;
                    let mut next_syls = Vec::with_capacity(syls.len() + 1);
                    next_syls.extend_from_slice(&syls);
                    next_syls.push(edge.syl);
                    let mut next_ends = Vec::with_capacity(ends.len() + 1);
                    next_ends.extend_from_slice(&ends);
                    next_ends.push(edge.end);
                    let next_cost = cost + fcost;
                    let slen = next_syls.len();

                    let eids = self.lex.lookup_cow(&next_key);
                    if !eids.is_empty() {
                        let mut matched: Vec<(u32, f64)> = Vec::new();
                        for &eid in eids.iter() {
                            let e = self.lex.entry(eid);
                            if self.hidden_entries.contains(&e.source(eid)) || self.hidden.contains(&e.word) {
                                continue;
                            }
                            let mut pen = next_cost;
                            let ok = (0..slen).all(|j| match self.tone_match_at(&next_syls, 0, e, j, slen) {
                                Some(p) => {
                                    pen += p;
                                    true
                                }
                                None => false,
                            });
                            if ok {
                                matched.push((eid, pen));
                            }
                        }

                        if prune_single && slen == 1 && edge.syl.tone() == 0 && matched.len() > TOP_K_TONELESS_CHAR {
                            let mut must_keep = Vec::new();
                            let mut scored = Vec::new();
                            let mut fallback_zero = Vec::new();
                            for (eid, pen) in matched {
                                let e = self.lex.entry(eid);
                                let src = e.source(eid);
                                let special = self.user_entries.contains(&src)
                                    || self.builtin_entries.contains(&src)
                                    || (start == 0 && after_number && MEASURE_WORDS.contains(&self.lex.word_str(e.word)));
                                if special {
                                    must_keep.push((eid, pen));
                                } else if self.lm.count(e.word) > 0.0 {
                                    let rank = self.lm.log_freq(e.word) + e.lp_reading + pen;
                                    scored.push((eid, pen, rank));
                                } else {
                                    fallback_zero.push((eid, pen));
                                }
                            }
                            scored.sort_by(|a, b| b.2.total_cmp(&a.2));
                            scored.truncate(TOP_K_TONELESS_CHAR);
                            for (eid, pen) in must_keep {
                                out.push((edge.end, eid, pen, next_syls.clone(), next_ends.clone()));
                            }
                            if scored.is_empty() {
                                for (eid, pen) in fallback_zero.into_iter().take(TOP_K_TONELESS_CHAR) {
                                    out.push((edge.end, eid, pen, next_syls.clone(), next_ends.clone()));
                                }
                            } else {
                                for (eid, pen, _) in scored {
                                    out.push((edge.end, eid, pen, next_syls.clone(), next_ends.clone()));
                                }
                            }
                        } else {
                            for (eid, pen) in matched {
                                out.push((edge.end, eid, pen, next_syls.clone(), next_ends.clone()));
                            }
                        }
                    }

                    if slen < max_depth && edge.end < dag.len() {
                        let item = (edge.end, next_key, next_syls, next_ends, next_cost, typo_used || is_typo);
                        if next_cost == 0.0 {
                            exact_q.push_back(item);
                        } else {
                            fuzzy_q.push_back(item);
                        }
                    }
                }
            }
        }
        out
    }

    fn build_stream_nodes(
        &self,
        tokens: &[StreamToken],
        dag: &[Vec<SylEdge>],
        after_number: bool,
        gamma_override: Option<f64>,
    ) -> Vec<StreamNode> {
        let m = tokens.len();
        let min_syls = Self::min_stream_syllables(dag);
        let gamma = gamma_override.unwrap_or(if min_syls <= self.opts.short_len {
            self.opts.prior_gamma_short
        } else {
            self.opts.prior_gamma
        });
        let mut nodes: Vec<StreamNode> = Vec::new();
        for s in 0..m {
            // Deduplicate identical (end, word) keeping the highest emit score.
            let mut best_for: HashMap<(usize, u32), usize> = HashMap::new();
            for (end, eid, penalty, syls, syl_ends) in self.matches_at_stream(dag, s, after_number, true) {
                let e = self.lex.entry(eid);
                let (prior, chain) = self.user_prior_chain(eid, e.word);
                let emit = e.lp_reading + penalty + gamma * prior + self.user_adjust(eid, e.lp_reading);
                if let Some(&idx) = best_for.get(&(end, e.word)) {
                    if emit > nodes[idx].emit {
                        nodes[idx].emit = emit;
                        nodes[idx].chain = chain;
                        nodes[idx].syls = syls;
                        nodes[idx].syl_ends = syl_ends;
                    }
                } else {
                    let idx = nodes.len();
                    best_for.insert((end, e.word), idx);
                    nodes.push(StreamNode {
                        start: s,
                        end,
                        word: e.word,
                        emit,
                        text: None,
                        custom: false,
                        chain,
                        syls,
                        syl_ends,
                    });
                }
            }
            // Fallback so every input token can advance, even mid-typing prefixes (e.g. lone ㄐ).
            let mut parts = [0u8; 3];
            parts[tokens[s].slot as usize] = tokens[s].val;
            let raw_tone = if tokens[s].suffix_tone != 0 { tokens[s].suffix_tone } else { tokens[s].prefix_tone };
            nodes.push(StreamNode {
                start: s,
                end: s + 1,
                word: UNK,
                emit: -self.opts.unk_penalty,
                text: Some(tokens[s].display_str()),
                custom: false,
                chain: None,
                syls: vec![Syllable::from_parts(parts[0], parts[1], parts[2], raw_tone)],
                syl_ends: vec![s + 1],
            });
        }
        nodes
    }

    /// Find any valid syllable path in `dag` covering `[ps, pe)` (for reconstructing syllables of
    /// a pinned rare word or custom pin).
    fn find_dag_path(dag: &[Vec<SylEdge>], ps: usize, pe: usize) -> Option<(Vec<Syllable>, Vec<usize>)> {
        let mut stack = vec![(ps, Vec::new(), Vec::new())];
        let mut visited = vec![false; dag.len() + 1];
        while let Some((pos, syls, ends)) = stack.pop() {
            if pos == pe {
                return Some((syls, ends));
            }
            if pos >= dag.len() || pos > pe || visited[pos] {
                continue;
            }
            visited[pos] = true;
            for &e in &dag[pos] {
                if e.end <= pe {
                    let mut ns = syls.clone();
                    ns.push(e.syl);
                    let mut ne = ends.clone();
                    ne.push(e.end);
                    stack.push((e.end, ns, ne));
                }
            }
        }
        None
    }

    fn user_spans_stream(&self, dag: &[Vec<SylEdge>]) -> Vec<(usize, usize, String, bool)> {
        let mut out = Vec::new();
        let want_learned = self.learning && self.use_last_words && !self.last_words.is_empty();
        let mut learned = Vec::new();
        for s in 0..dag.len() {
            for (end, eid, penalty, syls, _) in self.matches_at_stream(dag, s, false, true) {
                if penalty != 0.0 {
                    continue;
                }
                let e = self.lex.entry(eid);
                if self.hidden.contains(&e.word) {
                    continue;
                }
                if self.user_entries.contains(&e.source(eid)) {
                    out.push((s, end, self.lex.word_str(e.word).to_string(), false));
                } else if want_learned && syls.len() >= 2 {
                    let text = self.lex.word_str(e.word);
                    if self.last_word(&syls) == Some(text) {
                        let span = (s, end, text.to_string(), true);
                        if !learned.contains(&span) {
                            learned.push(span);
                        }
                    }
                }
            }
        }
        out.sort_by(|a, b| (b.1 - b.0).cmp(&(a.1 - a.0)).then(a.0.cmp(&b.0)));
        out.dedup();
        out.truncate(MAX_USER_SPANS);
        if !learned.is_empty() {
            learned.retain(|span| !out.iter().any(|o| o.0 == span.0 && o.1 == span.1 && o.2 == span.2));
            learned.sort_by(|a, b| (b.1 - b.0).cmp(&(a.1 - a.0)).then(a.0.cmp(&b.0)));
            learned.truncate(MAX_USER_SPANS);
            out.extend(learned);
        }
        out
    }

    fn context_support_stream(&self, cand: &StreamCandidate, start: usize, end: usize, ctx: &Context) -> f64 {
        let (mut u, mut v) = ctx.pair();
        let (mut total, mut after) = (0.0, 0);
        for g in &cand.segments {
            let w = self.lex.word_id(&g.text).filter(|&id| id > UNK).unwrap_or(UNK);
            if g.start <= start && g.end > start {
                let neutral = (u, v) == (BOS, BOS) || w == UNK || (self.is_user_word(&g.text) && self.lm.count(w) < USER_SEEN_COUNT);
                if !neutral {
                    total += self.lm.log_prob_unboosted(u, v, w) - self.lm.log_freq(w);
                }
            } else if g.start >= end && after < 2 {
                total += self.lm.log_prob_unboosted(u, v, w);
                after += 1;
            }
            u = v;
            v = w;
        }
        total
    }

    /// Find the cached beam search that can be resumed furthest for `tokens`: the position `p`
    /// to resume at, the cache entry, and the map from its node indexes to those of the same
    /// nodes in `sigs`.
    fn stream_beam_lookup(
        &self,
        tokens: &[StreamToken],
        sigs: &[StreamNodeSig],
        opts_key: &str,
        ctx: &Context,
        joins_key: &[(String, (u32, u32), u64)],
    ) -> Option<(usize, std::sync::Arc<StreamBeamCache>, Vec<u32>)> {
        let entries: Vec<std::sync::Arc<StreamBeamCache>> = self.stream_beams.lock().ok()?.clone();
        let m = tokens.len();
        let mut best: Option<(usize, std::sync::Arc<StreamBeamCache>)> = None;
        for c in entries {
            if c.gen != self.mutation_gen || c.ctx_u != ctx.u || c.ctx_v != ctx.v || c.opts != opts_key || c.ctx_joins != joins_key {
                continue;
            }
            let common = c.tokens.iter().zip(tokens).take_while(|(a, b)| a == b).count();
            // Both searches must be short of their last position at `p` (which is pruned
            // differently).
            let p = common.min(c.tokens.len() - 1).min(m - 1);
            if p >= 1 && best.as_ref().is_none_or(|b| p > b.0) {
                best = Some((p, c));
            }
        }
        let (p, c) = best?;
        // The beams up to `p` depend only on the nodes ending at or before `p`: they must be the
        // same nodes, in the same order.
        let mut map = vec![NO_NODE; c.sigs.len()];
        let mut new_iter = sigs.iter().enumerate().filter(|(_, s)| s.end as usize <= p);
        for (oi, os) in c.sigs.iter().enumerate().filter(|(_, s)| s.end as usize <= p) {
            let (ni, ns) = new_iter.next()?;
            if ns != os {
                return None;
            }
            map[oi] = ni as u32;
        }
        if new_iter.next().is_some() {
            return None;
        }
        Some((p, c, map))
    }

    /// Remember the pruned beams of a finished toneless decode (see [`StreamBeamCache`]).
    #[allow(clippy::too_many_arguments)]
    fn stream_beam_store(
        &self,
        tokens: &[StreamToken],
        sigs: Vec<StreamNodeSig>,
        opts: String,
        ctx: &Context,
        ctx_joins: Vec<(String, (u32, u32), u64)>,
        hyps: &[Hyp],
        kept: Vec<Vec<u32>>,
    ) {
        // Keep only the hypotheses still in a beam (their ancestors always are) and those merged
        // into them.
        let mut remap = vec![NO_NODE; hyps.len()];
        let mut compact: Vec<Hyp> = Vec::new();
        for list in &kept {
            for &h in list {
                let mut h = h;
                while h != NO_NODE && remap[h as usize] == NO_NODE {
                    remap[h as usize] = compact.len() as u32;
                    compact.push(hyps[h as usize]);
                    h = hyps[h as usize].alt;
                }
            }
        }
        for h in &mut compact {
            if h.prev != NO_NODE {
                h.prev = remap[h.prev as usize];
            }
            if h.alt != NO_NODE {
                h.alt = remap[h.alt as usize];
            }
        }
        let kept: Vec<Vec<u32>> = kept.into_iter().map(|l| l.into_iter().map(|h| remap[h as usize]).collect()).collect();
        let entry = std::sync::Arc::new(StreamBeamCache {
            gen: self.mutation_gen,
            opts,
            ctx_u: ctx.u,
            ctx_v: ctx.v,
            ctx_joins,
            tokens: tokens.to_vec(),
            sigs,
            hyps: compact,
            kept,
        });
        if let Ok(mut v) = self.stream_beams.lock() {
            v.retain(|c| !(c.tokens == entry.tokens && c.gen == entry.gen && c.opts == entry.opts));
            v.insert(0, entry);
            v.truncate(STREAM_BEAM_CACHE_SIZE);
            let mut items = 0;
            let keep = v
                .iter()
                .take_while(|c| {
                    items += c.sigs.len() + c.hyps.len();
                    items <= STREAM_BEAM_CACHE_ITEMS
                })
                .count()
                .max(1);
            v.truncate(keep);
        }
    }

    fn decode_stream(
        &self,
        tokens: &[StreamToken],
        dag: &[Vec<SylEdge>],
        n_best: usize,
        pins: &[(usize, usize, String)],
        excludes: &[(usize, usize, u32)],
        after_number: bool,
        ctx: &Context,
        gamma_override: Option<f64>,
    ) -> Vec<StreamCandidate> {
        let m = tokens.len();
        if m == 0 || n_best == 0 {
            return Vec::new();
        }
        let mut nodes = self.build_stream_nodes(tokens, dag, after_number, gamma_override);
        if !excludes.is_empty() {
            nodes.retain(|nd| nd.text.is_some() || !excludes.iter().any(|&(s, e, w)| nd.start == s && nd.end == e && nd.word == w));
        }
        if after_number {
            for nd in nodes.iter_mut().filter(|nd| nd.start == 0 && nd.text.is_none()) {
                if MEASURE_WORDS.contains(&self.lex.word_str(nd.word)) {
                    nd.emit += MEASURE_BONUS;
                }
            }
        }
        if !pins.is_empty() {
            nodes.retain(|nd| {
                pins.iter().all(|(ps, pe, pt)| {
                    let overlap = nd.start < *pe && *ps < nd.end;
                    if !overlap {
                        return true;
                    }
                    let text = nd.text.as_deref().unwrap_or_else(|| self.lex.word_str(nd.word));
                    nd.start == *ps && nd.end == *pe && text == pt && nd.text.is_none()
                })
            });
            for (ps, pe, pt) in pins {
                let have = nodes.iter().any(|nd| nd.start == *ps && nd.end == *pe);
                if !have && *pe <= m && ps < pe {
                    let wid = self.lex.word_id(pt).unwrap_or(UNK);
                    let (syls, syl_ends) = Self::find_dag_path(dag, *ps, *pe)
                        .unwrap_or_else(|| (Vec::new(), vec![*pe]));
                    nodes.push(StreamNode {
                        start: *ps,
                        end: *pe,
                        word: wid,
                        emit: 0.0,
                        text: Some(pt.clone()),
                        custom: true,
                        chain: None,
                        syls,
                        syl_ends,
                    });
                }
            }
        }

        let mut starts: Vec<Vec<u32>> = vec![Vec::new(); m + 1];
        for (i, nd) in nodes.iter().enumerate() {
            starts[nd.start].push(i as u32);
        }

        let word_of = |hyps: &[Hyp], h: u32| -> u32 {
            if h == NO_NODE {
                return ctx.u;
            }
            let nd = hyps[h as usize].node;
            if nd == NO_NODE { ctx.v } else { nodes[nd as usize].word }
        };
        let ctx_of = |hyps: &[Hyp], h: u32| -> (u32, u32) {
            let prev = hyps[h as usize].prev;
            (word_of(hyps, prev), word_of(hyps, h))
        };

        let is_lone = Self::min_stream_syllables(dag) == 1 && m <= 3;

        // Resume from a cached beam search of a stream with the same beginning, if any
        // (`is_lone` streams of up to 3 tokens are never cached).
        let use_cache = self.stream_beam_cache && m > 3;
        let sigs: Vec<StreamNodeSig> = if use_cache { nodes.iter().map(StreamNodeSig::of).collect() } else { Vec::new() };
        let opts_key = if use_cache { format!("{:?}", self.opts) } else { String::new() };
        let joins_key = if use_cache { ctx_joins_key(ctx) } else { Vec::new() };
        let mut hyps: Vec<Hyp> = vec![Hyp { score: 0.0, node: NO_NODE, prev: NO_NODE, alt: NO_NODE }];
        let mut beams: Vec<Vec<u32>> = vec![Vec::new(); m + 1];
        let mut kept: Vec<Vec<u32>> = Vec::new();
        let mut first_pos = 0;
        let resumed = if use_cache { self.stream_beam_lookup(tokens, &sigs, &opts_key, ctx, &joins_key) } else { None };
        if let Some((p, cached, map)) = resumed {
            hyps = cached
                .hyps
                .iter()
                .map(|h| Hyp { score: h.score, node: if h.node == NO_NODE { NO_NODE } else { map[h.node as usize] }, prev: h.prev, alt: h.alt })
                .collect();
            kept = cached.kept[..p].to_vec();
            beams[p] = cached.kept[p].clone();
            // Expansions from the reused positions into nodes that end past `p` (those ending at
            // or before `p` are already in the reused beams), in the order a full search makes them.
            for (pos, list) in kept.iter().enumerate() {
                let far: Vec<u32> = starts[pos].iter().copied().filter(|&ni| nodes[ni as usize].end > p).collect();
                if far.is_empty() {
                    continue;
                }
                for &h in list {
                    let hy = hyps[h as usize];
                    let (pw2, pw1) = ctx_of(&hyps, h);
                    for &ni in &far {
                        let nd = &nodes[ni as usize];
                        let lm = match &nd.chain {
                            Some(chars) => self.user_lm(pw2, pw1, nd.word, chars),
                            None if pos == 0 => self.lm_first(ctx, nd.word, is_lone && nd.end == m),
                            None => self.lm.log_prob(pw2, pw1, nd.word),
                        };
                        let score = hy.score + lm + nd.emit;
                        let id = hyps.len() as u32;
                        hyps.push(Hyp { score, node: ni, prev: h, alt: NO_NODE });
                        beams[nd.end].push(id);
                    }
                }
            }
            first_pos = p;
        } else {
            beams[0].push(0);
        }

        for pos in first_pos..=m {
            let list = std::mem::take(&mut beams[pos]);
            let list = merge_states(&mut hyps, list, self.opts.beam, ctx_of);
            if pos == m {
                beams[pos] = list;
                break;
            }
            if use_cache {
                kept.push(list.clone());
            }
            for &h in &list {
                let hy = hyps[h as usize];
                let (pw2, pw1) = ctx_of(&hyps, h);
                for &ni in &starts[pos] {
                    let nd = &nodes[ni as usize];
                    let lm = match &nd.chain {
                        Some(chars) => self.user_lm(pw2, pw1, nd.word, chars),
                        None if pos == 0 => self.lm_first(ctx, nd.word, is_lone && nd.end == m),
                        None => self.lm.log_prob(pw2, pw1, nd.word),
                    };
                    let score = hy.score + lm + nd.emit;
                    let id = hyps.len() as u32;
                    hyps.push(Hyp { score, node: ni, prev: h, alt: NO_NODE });
                    beams[nd.end].push(id);
                }
            }
        }

        if use_cache {
            self.stream_beam_store(tokens, sigs, opts_key, ctx, joins_key, &hyps, kept);
        }

        let mut out: Vec<StreamCandidate> = Vec::new();
        let mut seen: HashSet<String> = HashSet::new();
        let word = |i: u32| nodes[i as usize].text.as_deref().unwrap_or_else(|| self.lex.word_str(nodes[i as usize].word));
        let mut paths = 0;
        k_best(&hyps, &beams[m], |path, score| {
            let text: String = path.iter().map(|&i| word(i)).collect();
            if seen.insert(text.clone()) {
                let segments = path
                    .iter()
                    .map(|&i| {
                        let nd = &nodes[i as usize];
                        StreamSegment {
                            start: nd.start,
                            end: nd.end,
                            text: word(i).to_string(),
                            syls: nd.syls.clone(),
                            syl_ends: nd.syl_ends.clone(),
                            unk: nd.text.is_some() && !nd.custom,
                            typo: false,
                        }
                    })
                    .collect();
                out.push(StreamCandidate { text, segments, score });
            }
            paths += 1;
            out.len() < n_best && paths < n_best * MAX_PATHS
        });
        out
    }

    fn convert_stream_raw(
        &self,
        tokens: &[StreamToken],
        n_best: usize,
        pins: &[(usize, usize, String)],
        after_number: bool,
        ctx: &Context,
        gamma_override: Option<f64>,
    ) -> Vec<StreamCandidate> {
        let dag = self.build_syllable_dag(tokens);
        let out = self.decode_stream(tokens, &dag, n_best, pins, &[], after_number, ctx, gamma_override);
        if (self.user_entries.is_empty() && (self.last_words.is_empty() || !self.learning || !self.use_last_words)) || out.is_empty() {
            return out;
        }
        let mut pins = pins.to_vec();
        let mut excludes: Vec<(usize, usize, u32)> = Vec::new();
        let mut best = out;
        let mut changed = false;
        for (start, end, text, learned) in self.user_spans_stream(&dag) {
            if pins.iter().any(|(ps, pe, _)| *ps < end && start < *pe) {
                continue;
            }
            let Some(wid) = self.lex.word_id(&text) else { continue };
            let top = &best[0];
            if learned {
                if top.segments.iter().any(|g| g.start == start && g.end == end && g.text == text) {
                    continue;
                }
                let mut with = pins.clone();
                with.push((start, end, text.clone()));
                let Some(forced) = self.decode_stream(tokens, &dag, 1, &with, &excludes, after_number, ctx, gamma_override).into_iter().next() else {
                    continue;
                };
                if top.score - forced.score < self.opts.learned_max_loss {
                    pins = with;
                    changed = true;
                    best = vec![forced];
                }
                continue;
            }
            if top.segments.iter().any(|g| g.start == start && g.end == end && g.text == text) {
                let mut ex = excludes.clone();
                ex.push((start, end, wid));
                let Some(alt) = self.decode_stream(tokens, &dag, 1, &pins, &ex, after_number, ctx, gamma_override).into_iter().next() else {
                    continue;
                };
                if alt.text == top.text {
                    continue;
                }
                let context = self.context_support_stream(&alt, start, end, ctx) - self.context_support_stream(top, start, end, ctx);
                if context >= self.opts.user_margin {
                    excludes = ex;
                    changed = true;
                    best = vec![alt];
                }
            } else {
                let mut with = pins.clone();
                with.push((start, end, text.clone()));
                let Some(forced) = self.decode_stream(tokens, &dag, 1, &with, &excludes, after_number, ctx, gamma_override).into_iter().next() else {
                    continue;
                };
                if forced.text == top.text {
                    continue;
                }
                let context = self.context_support_stream(top, start, end, ctx) - self.context_support_stream(&forced, start, end, ctx);
                if context < self.opts.user_margin {
                    pins = with;
                    changed = true;
                    best = vec![forced];
                }
            }
        }
        if changed {
            let mut again = self.decode_stream(tokens, &dag, n_best, &pins, &excludes, after_number, ctx, gamma_override);
            if again.is_empty() {
                again = best;
            }
            return again;
        }
        best
    }

    /// Jointly segment and convert a raw Bopomofo symbol stream `tokens` into up to `n_best`
    /// candidates, respecting user words, learned words, pins, and preceding `ctx`.
    /// Also detects and skips accidental extra keystrokes (repeated or keyboard-adjacent keys)
    /// when removing them eliminates `UNK` or substantially improves sentence fluency.
    pub fn convert_stream_in_context(
        &self,
        tokens: &[StreamToken],
        n_best: usize,
        pins: &[(usize, usize, String)],
        after_number: bool,
        ctx: &Context,
    ) -> Vec<StreamCandidate> {
        let base_cands = self.convert_stream_raw(tokens, n_best, pins, after_number, ctx, None);
        if tokens.len() < 2 || base_cands.is_empty() {
            return base_cands;
        }

        let same_body = |a: StreamToken, b: StreamToken| a.slot == b.slot && a.val == b.val;
        let dachen_of = |t: StreamToken| -> Option<char> {
            const KEYS: &str = "1qaz2wsxedcrfv5tgbyhnujm8ik,9ol.0p;/-";
            let ch = t.body_char();
            KEYS.chars().find(|&k| crate::keyboard::dachen_key(k) == Some(ch))
        };
        let adj_body = |a: StreamToken, b: StreamToken| -> bool {
            let (Some(ka), Some(kb)) = (dachen_of(a), dachen_of(b)) else { return false };
            crate::keyboard::adjacent_keys_slice(kb).contains(&ka)
        };

        #[derive(Clone, Copy, PartialEq, Eq)]
        enum ExtraKind {
            Unk,
            Dup,
            Adj,
        }
        #[derive(Clone, Copy)]
        enum MergeDir {
            Next,
            Prev,
        }

        let mut cur_tokens = tokens.to_vec();
        let mut token_spans: Vec<(usize, usize)> = (0..tokens.len()).map(|i| (i, i + 1)).collect();
        let mut cur_pins = pins.to_vec();
        let mut removed_any = false;
        let mut cached_top: Option<StreamCandidate> = Some(base_cands[0].clone());

        for _ in 0..4 {
            if cur_tokens.len() < 2 {
                break;
            }
            let Some(cur_cand) = cached_top.take().or_else(|| {
                self.convert_stream_raw(&cur_tokens, 1, &cur_pins, after_number, ctx, None)
                    .into_iter()
                    .next()
            }) else {
                break;
            };

            let mut suspects: Vec<(usize, ExtraKind, MergeDir)> = Vec::new();
            for idx in 0..cur_tokens.len() {
                let tok = cur_tokens[idx];
                if tok.prefix_tone != 0 || tok.suffix_tone != 0 {
                    continue;
                }
                if cur_pins.iter().any(|(ps, pe, _)| *ps <= idx && idx < *pe) {
                    continue;
                }
                let seg = cur_cand.segments.iter().find(|s| s.start <= idx && idx < s.end);
                let in_unk = seg.is_some_and(|s| s.unk);
                let near_unk = (idx > 0
                    && cur_cand.segments.iter().any(|s| s.unk && s.end == idx)
                    && (same_body(tok, cur_tokens[idx - 1]) || adj_body(tok, cur_tokens[idx - 1])))
                    || (idx + 1 < cur_tokens.len()
                        && cur_cand.segments.iter().any(|s| s.unk && s.start == idx + 1)
                        && (same_body(tok, cur_tokens[idx + 1]) || adj_body(tok, cur_tokens[idx + 1])));
                let dup_next = idx + 1 < cur_tokens.len() && same_body(tok, cur_tokens[idx + 1]);
                let dup_prev = idx > 0 && same_body(tok, cur_tokens[idx - 1]);
                let adj_next = idx + 1 < cur_tokens.len() && adj_body(tok, cur_tokens[idx + 1]);
                let adj_prev = idx > 0 && adj_body(tok, cur_tokens[idx - 1]);

                // Do not strip a lone trailing consonant/prefix while the user is mid-typing unless
                // it is an adjacent duplicate (e.g. `sucll`).
                let trailing_lone_unk = in_unk
                    && idx + 1 == cur_tokens.len()
                    && seg.is_some_and(|s| s.end - s.start == 1)
                    && !dup_prev;
                if trailing_lone_unk {
                    continue;
                }

                let kind = if in_unk || near_unk {
                    ExtraKind::Unk
                } else if dup_next || dup_prev {
                    ExtraKind::Dup
                } else if (adj_next || adj_prev) && seg.is_some_and(|s| s.syls.len() <= 1) {
                    ExtraKind::Adj
                } else {
                    continue;
                };

                let merge_dir = if dup_next || (adj_next && !dup_prev) || idx == 0 {
                    MergeDir::Next
                } else {
                    MergeDir::Prev
                };
                suspects.push((idx, kind, merge_dir));
            }
            if suspects.is_empty() {
                break;
            }

            let base_syls: usize = cur_cand.segments.iter().map(|s| s.syls.len().max(1)).sum();
            let base_unk: usize = cur_cand.segments.iter().filter(|s| s.unk).count();
            let cur_min_syls = Self::min_stream_syllables(&self.build_syllable_dag(&cur_tokens));
            let default_gamma = if cur_min_syls <= self.opts.short_len {
                self.opts.prior_gamma_short
            } else {
                self.opts.prior_gamma
            };
            let gamma = if base_syls <= self.opts.short_len {
                self.opts.prior_gamma_short
            } else {
                self.opts.prior_gamma
            };
            let base_cmp = if (gamma - default_gamma).abs() < 1e-12 {
                cur_cand
            } else {
                self.convert_stream_raw(&cur_tokens, 1, &cur_pins, after_number, ctx, Some(gamma))
                    .into_iter()
                    .next()
                    .unwrap_or(cur_cand)
            };

            let mut best_choice: Option<(usize, MergeDir, f64)> = None;
            let mut prev_trial: Option<(Vec<StreamToken>, Vec<(usize, usize, String)>, Option<StreamCandidate>)> = None;
            for &(idx, kind, merge_dir) in &suspects {
                let merged_word = base_cmp
                    .segments
                    .iter()
                    .any(|s| s.syls.len() >= 2 && s.start <= idx && idx < s.end);
                // `ExtraKind::Adj` requires `del_unk == 0 && !merged_word`; skip before decoding.
                if kind == ExtraKind::Adj && merged_word {
                    continue;
                }
                // If `base_cmp` already has an UNK segment more than 3 tokens away from `idx`,
                // deleting `idx` cannot alter the syllable DAG around that UNK, so `del_unk` stays >= 1
                // and any non-`Unk` suspect (`Dup` / `Adj`, which requires `del_unk == 0`) cannot win.
                if kind != ExtraKind::Unk
                    && base_unk > 0
                    && base_cmp.segments.iter().any(|s| s.unk && (idx + 3 < s.start || idx > s.end + 2))
                {
                    continue;
                }

                let mut trial_tokens = cur_tokens.clone();
                trial_tokens.remove(idx);
                let mut trial_pins = cur_pins.clone();
                for p in trial_pins.iter_mut() {
                    if p.0 > idx {
                        p.0 -= 1;
                        p.1 -= 1;
                    }
                }
                // `Dup` and `Adj` require `del_syls < base_syls`. When there are no custom pins,
                // every candidate path has `>= min_stream_syllables(&trial_dag)` syllables, so
                // check the lightweight syllable DAG (~2 us) before running full lexicon + beam search.
                if kind != ExtraKind::Unk && trial_pins.is_empty() {
                    let trial_dag = self.build_syllable_dag(&trial_tokens);
                    if Self::min_stream_syllables(&trial_dag) >= base_syls {
                        continue;
                    }
                }

                let del_opt = if let Some((ref pt, ref pp, ref pc)) = prev_trial {
                    if *pt == trial_tokens && *pp == trial_pins {
                        pc.clone()
                    } else {
                        let c = self
                            .convert_stream_raw(&trial_tokens, 1, &trial_pins, after_number, ctx, Some(gamma))
                            .into_iter()
                            .next();
                        prev_trial = Some((trial_tokens.clone(), trial_pins.clone(), c.clone()));
                        c
                    }
                } else {
                    let c = self
                        .convert_stream_raw(&trial_tokens, 1, &trial_pins, after_number, ctx, Some(gamma))
                        .into_iter()
                        .next();
                    prev_trial = Some((trial_tokens.clone(), trial_pins.clone(), c.clone()));
                    c
                };
                let Some(del_cmp) = del_opt else {
                    continue;
                };
                let del_unk: usize = del_cmp.segments.iter().filter(|s| s.unk).count();
                if del_unk > base_unk {
                    continue;
                }

                let mut gain = None;
                if kind == ExtraKind::Unk && del_unk < base_unk {
                    let probe = idx.min(trial_tokens.len() - 1);
                    let probe_still_unk = del_cmp.segments.iter().any(|s| s.unk && s.start <= probe && probe < s.end);
                    if !probe_still_unk {
                        // Compare eliminated UNK paths by full score so e.g. `朋友` beats `盟友`.
                        gain = Some(1000.0 * (base_unk - del_unk) as f64 + del_cmp.score);
                    }
                } else if del_unk == 0 {
                    let del_syls: usize = del_cmp.segments.iter().map(|s| s.syls.len().max(1)).sum();
                    if del_syls == 0 || del_syls >= base_syls {
                        continue;
                    }
                    let avg_base = base_cmp.score / base_syls as f64;
                    let avg_del = del_cmp.score / del_syls as f64;
                    let diff = avg_del - avg_base;
                    let ok = match kind {
                        ExtraKind::Unk => false,
                        ExtraKind::Dup => {
                            let margin = if merged_word { Self::COLLAPSE_AVG_MARGIN } else { -0.15 };
                            diff > margin
                        }
                        ExtraKind::Adj => !merged_word && diff > 1.2,
                    };
                    if ok {
                        gain = Some(diff);
                    }
                }

                if let Some(g) = gain {
                    if best_choice.is_none_or(|b| g > b.2) {
                        best_choice = Some((idx, merge_dir, g));
                    }
                }
            }

            let Some((idx, merge_dir, _)) = best_choice else {
                break;
            };
            match merge_dir {
                MergeDir::Next if idx + 1 < token_spans.len() => {
                    token_spans[idx + 1].0 = token_spans[idx].0;
                }
                _ if idx > 0 => {
                    token_spans[idx - 1].1 = token_spans[idx].1;
                }
                _ => break,
            }
            token_spans.remove(idx);
            cur_tokens.remove(idx);
            for p in cur_pins.iter_mut() {
                if p.0 > idx {
                    p.0 -= 1;
                    p.1 -= 1;
                }
            }
            removed_any = true;
        }

        if !removed_any {
            return base_cands;
        }
        let mut out = self.convert_stream_raw(&cur_tokens, n_best, &cur_pins, after_number, ctx, None);
        for cand in &mut out {
            for seg in &mut cand.segments {
                if seg.start < token_spans.len() && seg.end > 0 && seg.end <= token_spans.len() {
                    seg.start = token_spans[seg.start].0;
                    seg.end = token_spans[seg.end - 1].1;
                    for se in &mut seg.syl_ends {
                        if *se > 0 && *se <= token_spans.len() {
                            *se = token_spans[*se - 1].1;
                        }
                    }
                }
            }
        }
        out
    }

    /// Rerank an n-best list of [`StreamCandidate`]s with the neural model (same protection rules
    /// as [`Engine::rerank_candidates_in_context`]).
    pub fn rerank_stream_candidates_in_context(&self, cands: &mut Vec<StreamCandidate>, prefix: &str, limit: usize) {
        let Some(r) = self.rerank.get() else { return };
        if cands.len() < 2 {
            return;
        }
        let check_last = self.learning && self.use_last_words;
        let keep: Vec<(usize, usize, String)> = cands[0]
            .segments
            .iter()
            .filter(|g| {
                self.rerank_keep.contains(&g.text)
                    || self.user_word_texts.contains(&g.text)
                    || (check_last && self.last_word(&g.syls) == Some(g.text.as_str()))
            })
            .map(|g| (g.start, g.end, g.text.clone()))
            .collect();
        let ok = |c: &StreamCandidate| {
            keep.iter().all(|(a, b, t)| c.segments.iter().any(|g| g.start == *a && g.end == *b && g.text == *t))
        };
        let mut allowed = Vec::with_capacity(cands.len());
        let mut rest = Vec::new();
        for (i, c) in cands.drain(..).enumerate() {
            if i == 0 || ok(&c) {
                allowed.push(c);
            } else {
                rest.push(c);
            }
        }
        let first = allowed[0].text.clone();
        let mut proxy: Vec<Candidate> = allowed
            .iter()
            .map(|c| Candidate { text: c.text.clone(), segments: Vec::new(), score: c.score })
            .collect();
        r.reorder_with_prefix_limit(prefix, &mut proxy, limit);
        let mut by_text: HashMap<String, StreamCandidate> = allowed.into_iter().map(|c| (c.text.clone(), c)).collect();
        let mut ordered: Vec<StreamCandidate> = proxy.into_iter().filter_map(|p| by_text.remove(&p.text)).collect();
        let pron = |t: &str| t.chars().map(|c| if c == '她' || c == '它' { '他' } else { c }).collect::<String>();
        if ordered.len() >= 2 && ordered[0].text != first && pron(&ordered[0].text) == pron(&first) {
            if let Some(i) = ordered.iter().position(|c| c.text == first) {
                let c = ordered.remove(i);
                ordered.insert(0, c);
            }
        }
        ordered.extend(rest);
        *cands = ordered;
    }

    /// Best conversion of a raw Bopomofo symbol stream `tokens`, with neural reranking when
    /// enabled and loaded (for inputs with at least 2 characters / syllables).
    pub fn convert_stream_best_in_context(
        &self,
        tokens: &[StreamToken],
        pins: &[(usize, usize, String)],
        after_number: bool,
        ctx: &Context,
    ) -> Option<StreamCandidate> {
        let mut best = match self.rerank.get().filter(|_| self.use_rerank) {
            Some(r) if tokens.len() >= 2 => {
                let limit = r.nbest_toneless;
                let mut out = self.convert_stream_in_context(tokens, r.search_size(limit), pins, after_number, ctx);
                if out.first().is_some_and(|c| c.text.chars().count() >= 2) {
                    self.rerank_stream_candidates_in_context(&mut out, &ctx.neural, limit);
                }
                out.into_iter().next()
            }
            _ => self.convert_stream_in_context(tokens, 1, pins, after_number, ctx).into_iter().next(),
        }?;
        if best.text.chars().count() >= 2 {
            self.fix_stream_pronouns(&mut best, &ctx.neural, pins);
        }
        Some(best)
    }

    /// All lexicon words starting at token index `start` across every valid syllable segmentation
    /// of `tokens`, scored in `ctx`. Returns `(token_len, text, score, syls)`.
    pub fn stream_word_candidates(
        &self,
        tokens: &[StreamToken],
        start: usize,
        ctx: &Context,
    ) -> Vec<(usize, String, f64, Vec<Syllable>)> {
        let dag = self.build_syllable_dag(tokens);
        let min_syls = Self::min_stream_syllables(&dag);
        let gamma = if min_syls <= self.opts.short_len { self.opts.prior_gamma_short } else { self.opts.prior_gamma };
        let is_lone = min_syls == 1 && tokens.len() <= 3;
        let mut out = Vec::new();
        for (end, eid, penalty, syls, _) in self.matches_at_stream(&dag, start, false, false) {
            let e = self.lex.entry(eid);
            let (prior, chain) = self.user_prior_chain(eid, e.word);
            let lm = match &chain {
                Some(chars) => self.user_lm(ctx.u, ctx.v, e.word, chars),
                None => self.lm_first(ctx, e.word, is_lone && end == tokens.len()),
            };
            let score = lm + e.lp_reading + penalty + gamma * prior + self.user_adjust(eid, e.lp_reading);
            out.push((end - start, self.lex.word_str(e.word).to_string(), score, syls));
        }
        out
    }

    /// Fill in dictionary tones for any untoned (`tone == 0`) syllable in `syls` for `word`, so
    /// words saved to `user_words.tsv` from toneless input never lose their tones.
    pub fn resolve_word_reading(&self, word: &str, syls: &[Syllable]) -> Vec<Syllable> {
        if syls.iter().all(|s| s.tone() != 0) {
            return syls.to_vec();
        }
        if let Some(wid) = self.lex.word_id(word) {
            let best_word = self
                .lex
                .word_entry_ids(wid)
                .map(|eid| self.lex.entry(eid))
                .filter(|e| {
                    e.reading.len() == syls.len()
                        && e.reading.iter().zip(syls).all(|(er, ts)| {
                            er.toneless() == ts.toneless() && (ts.tone() == 0 || er.tone() == ts.tone())
                        })
                })
                .max_by(|a, b| a.count.total_cmp(&b.count));
            if let Some(e) = best_word {
                return e.reading.to_vec();
            }
        }
        let mut out = Vec::with_capacity(syls.len());
        let mut buf = [0u8; 4];
        for (ch, &ts) in word.chars().zip(syls) {
            if ts.tone() != 0 {
                out.push(ts);
                continue;
            }
            let best_char = self.lex.word_id(ch.encode_utf8(&mut buf)).and_then(|cid| {
                self.lex
                    .word_entry_ids(cid)
                    .map(|eid| self.lex.entry(eid))
                    .filter(|e| e.reading.len() == 1 && e.reading[0].toneless() == ts.toneless())
                    .max_by(|a, b| a.count.total_cmp(&b.count))
                    .map(|e| e.reading[0])
            });
            out.push(best_char.unwrap_or_else(|| ts.with_tone(1)));
        }
        out
    }
}

/// A word's toneless syllables as stored in last_choice.tsv: numbers joined by commas.
fn word_key(k: &[u16]) -> String {
    k.iter().map(|x| x.to_string()).collect::<Vec<_>>().join(",")
}

#[cfg(test)]
mod k_best_tests {
    use super::*;

    /// Every path through a small lattice, by brute force, against the merged search.
    #[test]
    fn merged_search_gives_the_same_n_best_as_every_path() {
        // Words 0..4 at each of 6 positions; the score of a word depends on the two before it.
        let lm = |a: u32, b: u32, c: u32| -(((a * 7 + b * 13 + c * 29 + a * b * c) % 23) as f64) / 4.0;
        let (n, words) = (6usize, 4u32);
        let mut all: Vec<(f64, Vec<u32>)> = vec![(0.0, Vec::new())];
        for _ in 0..n {
            all = all
                .into_iter()
                .flat_map(|(s, w)| {
                    (0..words).map(move |c| {
                        let at = |k: usize| if w.len() >= k { w[w.len() - k] } else { 9 };
                        let mut w2 = w.clone();
                        w2.push(c);
                        (s + lm(at(2), at(1), c), w2)
                    })
                })
                .collect();
        }
        all.sort_by(|a, b| b.0.total_cmp(&a.0));

        let mut hyps = vec![Hyp { score: 0.0, node: NO_NODE, prev: NO_NODE, alt: NO_NODE }];
        let word = |hyps: &[Hyp], h: u32| if h == NO_NODE || hyps[h as usize].node == NO_NODE { 9 } else { hyps[h as usize].node };
        let state = |hyps: &[Hyp], h: u32| (word(hyps, hyps[h as usize].prev), word(hyps, h));
        let mut list = vec![0u32];
        for _ in 0..n {
            let mut next = Vec::new();
            for &h in &list {
                let (a, b) = state(&hyps, h);
                for c in 0..words {
                    next.push(hyps.len() as u32);
                    hyps.push(Hyp { score: hyps[h as usize].score + lm(a, b, c), node: c, prev: h, alt: NO_NODE });
                }
            }
            list = merge_states(&mut hyps, next, 64, state);
            assert!(list.len() <= 16, "one per state");
        }
        let mut got: Vec<(f64, Vec<u32>)> = Vec::new();
        k_best(&hyps, &list, |nodes, score| {
            got.push((score, nodes.to_vec()));
            got.len() < 60
        });
        assert_eq!(got.len(), 60);
        let distinct: HashSet<&Vec<u32>> = got.iter().map(|g| &g.1).collect();
        assert_eq!(distinct.len(), 60, "no path twice");
        for (g, want) in got.iter().zip(&all) {
            assert!((g.0 - want.0).abs() < 1e-9, "{} vs {}", g.0, want.0);
            let own = all.iter().find(|a| a.1 == g.1).unwrap().0;
            assert!((g.0 - own).abs() < 1e-9, "the score is that of the path");
        }
    }
}
