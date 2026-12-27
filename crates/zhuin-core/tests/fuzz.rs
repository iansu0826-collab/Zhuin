//! Random-input stress test of the input session: long sequences of random keys, clicks and
//! option changes must never panic (in the IME a panic would take the host program down) and
//! must keep the session's state consistent.
//!
//! `cargo test --release --test fuzz` runs a short pass on the sample model. A long pass:
//! `ZHUIN_FUZZ_STEPS=200000 ZHUIN_MODEL=model cargo test --release --test fuzz -- --nocapture`
//! (ZHUIN_MODEL: a folder with model.bin, e.g. the real model).

use std::fs::File;
use std::io::BufReader;
use std::time::{Duration, Instant};
use zhuin_core::{load_model, train, Engine, Key, Lexicon, Session};
use zhuin_core::session::Options;

fn sample(name: &str) -> String {
    format!("{}/../../data/sample/{}", env!("CARGO_MANIFEST_DIR"), name)
}

fn engine() -> Engine {
    if let Ok(dir) = std::env::var("ZHUIN_MODEL") {
        let p = std::path::Path::new(&dir);
        let mut e = load_model(p).expect("ZHUIN_MODEL");
        let rr_dir = p.join("rerank");
        if zhuin_core::zlm::ZlmScorer::has_model(&rr_dir) {
            if let Ok(scorer) = zhuin_core::zlm::ZlmScorer::load_dir(&rr_dir) {
                let mut r = zhuin_core::rerank::Rerank::new(Box::new(scorer));
                r.weight = zhuin_core::zlm::ZLM_DEFAULT_WEIGHT;
                let _ = e.rerank.set(r);
                e.use_rerank = true;
            }
        }
        return e;
    }
    let mut lex = Lexicon::new();
    lex.load_tsv(BufReader::new(File::open(sample("lexicon.tsv")).unwrap())).unwrap();
    let lm = train::train(&mut lex, BufReader::new(File::open(sample("corpus.txt")).unwrap())).unwrap();
    Engine::new(lex, lm)
}

/// xorshift64*: deterministic, so a failure can be replayed from its seed and step.
struct Rng(u64);
impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 >> 12;
        self.0 ^= self.0 << 25;
        self.0 ^= self.0 >> 27;
        self.0.wrapping_mul(0x2545F4914F6CDD1D)
    }
    fn below(&mut self, n: u64) -> u64 {
        self.next() % n
    }
    fn chance(&mut self, percent: u64) -> bool {
        self.below(100) < percent
    }
}

// Keys a person types: Dachen keys weighted towards Bopomofo, tone keys, Space, digits, letters
// for English, punctuation and the symbol-menu key.
const TYPING: &str = "1qaz2wsxedcrfv5tgbyhnujm8ik,9ol.0p;/-34677    ";
const OTHER: &str = "abcdefghijklmnopqrstuvwxyz0123456789`[]\\'=,./;-";
const CTRL: &str = ",.';[]/190-";

fn random_key(r: &mut Rng) -> (Key, bool) {
    let shift = r.chance(8);
    let key = match r.below(100) {
        0..=59 => Key::Char(TYPING.as_bytes()[r.below(TYPING.len() as u64) as usize] as char),
        60..=74 => Key::Char(OTHER.as_bytes()[r.below(OTHER.len() as u64) as usize] as char),
        75..=79 => Key::Enter,
        80..=82 => Key::Esc,
        83..=86 => Key::Backspace,
        87 => Key::Delete,
        88 => Key::Left,
        89 => Key::Right,
        90 => Key::Up,
        91..=93 => Key::Down,
        94 => Key::Home,
        95 => Key::End,
        96 => Key::PageUp,
        97 => Key::PageDown,
        _ => Key::Tab,
    };
    (key, shift)
}

fn random_options(r: &mut Rng) -> Options {
    let keys: &[&str] = &["123456789", "1234567890", "asdfghjkl"];
    let mut o = Options::default();
    o.select_keys = keys[r.below(3) as usize].chars().collect();
    o.per_page = 3 + r.below(8) as usize;
    o.commit_on_punct = r.chance(50);
    o.chinese_punct = r.chance(70);
    o.full_width = r.chance(40);
    o.half_width_full_punct = r.chance(70);
    o.emoji = r.chance(70);
    o.emoji_unnumbered = r.chance(60);
    o.mixed_english = r.chance(80);
    o.numbers = r.chance(80);
    o.numbers_first = r.chance(40);
    o.alnum_first = r.chance(50);
    o.assoc = r.chance(50);
    o.auto_pair = r.chance(60);
    o.select_to_word = r.chance(50);
    o.simplified = r.chance(20);
    o.tai = r.chance(80);
    o.toneless = r.chance(35);
    o
}

fn check_utf16_pos(units: &[u16], pos: usize, ctx: &str, name: &str) {
    assert!(pos <= units.len(), "{ctx}: {name} {pos} beyond utf16 len {}", units.len());
    if pos > 0 && pos < units.len() {
        assert!(!(0xDC00..=0xDFFF).contains(&units[pos]), "{ctx}: {name} {pos} splits surrogate pair");
    }
}

fn check(s: &mut Session, e: &Engine, ctx: &str) {
    let ctx = &format!("{ctx}\n  preedit {:?}, title {:?}", s.preedit(), s.title());
    let pre = s.preedit().to_string();
    let units: Vec<u16> = pre.encode_utf16().collect();
    check_utf16_pos(&units, s.cursor_utf16(), ctx, "cursor");
    if let Some((a, b)) = s.selection_utf16() {
        assert!(a <= b, "{ctx}: inverted selection {a}..{b}");
        check_utf16_pos(&units, a, ctx, "selection.start");
        check_utf16_pos(&units, b, ctx, "selection.end");
    }
    if let Some((a, b)) = s.cursor_word_utf16() {
        assert!(a <= b, "{ctx}: inverted cursor_word {a}..{b}");
        check_utf16_pos(&units, a, ctx, "cursor_word.start");
        check_utf16_pos(&units, b, ctx, "cursor_word.end");
    }
    if s.is_choosing() {
        let cands = s.page_candidates();
        let pages = s.page_count();
        assert!(s.page() < pages.max(1), "{ctx}: page {} of {pages}", s.page());
        // usize::MAX: nothing highlighted (associated phrases)
        let sel = s.selected();
        assert!(cands.is_empty() || sel < cands.len() || sel == usize::MAX, "{ctx}: selected {sel} of {}", cands.len());
        assert_eq!(s.page_info(e).len(), cands.len(), "{ctx}: one info per candidate");
    }
    let _ = (s.title(), s.reading(), s.grid_cols(), s.has_commit());
}

fn run(seed: u64, steps: usize) -> (Duration, usize, usize) {
    let mut e = engine();
    let mut s = Session::new();
    let mut r = Rng(seed.wrapping_mul(0x9E3779B97F4A7C15) | 1);
    e.load_user_words("你試\tㄋㄧˇ ㄕˋ\n試\tㄕˋ\n好\tㄏㄠˋ\n".as_bytes()).unwrap(); // user words and characters
    s.set_quick_text(vec!["【】".into(), "台北市信義區".into()]);
    s.set_quick_codes(vec![("addr".into(), "台北市信義區".into()), ("sig".into(), "敬祝 順心".into())]);
    let (mut slowest, mut slow_len, mut longest, mut slow_what) = (Duration::ZERO, 0, 0, String::new());
    let mut history: std::collections::VecDeque<String> = std::collections::VecDeque::new();
    let mut cur_opts = String::from("options default");
    // Every other seed rarely ends the composition: long ones, up to the limit.
    let long = seed % 2 == 0;
    for step in 0..steps {
        let t = Instant::now();
        let what = match r.below(1000) {
            0..=879 => {
                let (mut k, shift) = random_key(&mut r);
                if long && matches!(k, Key::Enter | Key::Esc) && r.chance(97) {
                    k = Key::Char(TYPING.as_bytes()[r.below(TYPING.len() as u64) as usize] as char);
                }
                let _ = s.would_handle(k, shift);
                s.handle_key(&mut e, k, shift);
                format!("key {k:?}{}", if shift { " +shift" } else { "" })
            }
            880..=909 => {
                let c = CTRL.as_bytes()[r.below(CTRL.len() as u64) as usize] as char;
                let shift = r.chance(40);
                if s.would_handle_ctrl(c, shift) {
                    s.ctrl_key(&mut e, c, shift);
                }
                format!("ctrl {c:?}{}", if shift { " +shift" } else { "" })
            }
            910..=939 => {
                let row = r.below(14) as usize;
                s.select_row(&mut e, row);
                format!("click row {row}")
            }
            940..=954 => {
                let d = if r.chance(50) { 1 } else { -1 };
                s.turn_page(&mut e, d);
                format!("turn page {d}")
            }
            955..=964 => {
                let row = r.below(12) as usize;
                s.open_candidate_menu(&mut e, row);
                format!("right click row {row}")
            }
            965..=974 => {
                s.toggle_grid(&mut e);
                "toggle grid".to_string()
            }
            975..=988 if long && r.chance(90) => "nothing".to_string(),
            975..=984 => {
                s.flush(&mut e);
                "flush".to_string()
            }
            985..=988 => {
                s.reset();
                "reset".to_string()
            }
            989..=992 => {
                let o = random_options(&mut r);
                e.opts.typo = r.chance(75);
                e.opts.fuzzy = (r.below(16)) as u8;
                e.use_rerank = r.chance(70);
                let d = format!("options {o:?} typo={} fuzzy={} rerank={}", e.opts.typo, e.opts.fuzzy, e.use_rerank);
                s.set_options(o);
                cur_opts = d.clone();
                d
            }
            993..=995 => {
                let samples = [
                    "今天天氣很好",
                    "ji3vu;3ul4a93u w96iPhone2jo4187",
                    "SU3CL3",
                    "rupwu0wu0fucpcl",
                    "hello 2025",
                    "你𠀀試😀好",
                ];
                let sample_txt = samples[r.below(samples.len() as u64) as usize];
                let ok = s.reconvert(&mut e, sample_txt);
                format!("reconvert {sample_txt:?} -> {ok}")
            }
            996..=997 => {
                let ctxs = [
                    "",
                    "這家餐廳的裝潢很漂亮，可是門口寫著",
                    "我們今天一起去吃飯😀𠀀而且天氣超級好，接下來還要討論專案測試細節與部署流程設定確認無誤",
                ];
                let c = ctxs[r.below(ctxs.len() as u64) as usize];
                if c.is_empty() && r.chance(50) {
                    s.clear_history();
                    "clear_history".to_string()
                } else {
                    s.set_context(&e, c);
                    format!("set_context len={}", c.chars().count())
                }
            }
            _ => {
                let x = s.inspect_xray_json(&e);
                assert!(x.starts_with('{') && x.ends_with('}'), "invalid xray json: {x}");
                let _ = (s.take_clipboard(), s.take_new_user_word(), s.take_removed_user_word(), s.take_notice());
                "xray + take clipboard".to_string()
            }
        };
        let dt = t.elapsed();
        history.push_back(format!("{step}: {what} -> {:?} sel {} page {}", s.preedit(), s.selected(), s.page()));
        if history.len() > 40 {
            history.pop_front();
        }
        let ctx = format!("seed {seed} step {step}\n  last actions:\n    {}", history.iter().cloned().collect::<Vec<_>>().join("\n    "));
        let len = s.preedit().chars().count();
        longest = longest.max(len);
        if dt > slowest && step > 0 {
            slowest = dt;
            slow_len = len;
            slow_what = format!("{what} (preedit {:?}; {cur_opts})", s.preedit());
        }
        check(&mut s, &e, &ctx);
        if r.chance(30) {
            let _ = s.take_commit();
        }
    }
    println!("seed {seed}: slowest action: {slow_what}");
    (slowest, slow_len, longest)
}

#[test]
fn random_input_never_breaks_the_session() {
    let steps: usize = std::env::var("ZHUIN_FUZZ_STEPS").ok().and_then(|s| s.parse().ok()).unwrap_or(20_000);
    let seeds: u64 = std::env::var("ZHUIN_FUZZ_SEEDS").ok().and_then(|s| s.parse().ok()).unwrap_or(4);
    // ZHUIN_FUZZ_SEED_FIRST lets several processes split one long run (e.g. 12 seeds) between them.
    let first: u64 = std::env::var("ZHUIN_FUZZ_SEED_FIRST").ok().and_then(|s| s.parse().ok()).unwrap_or(1);
    for seed in first..first + seeds {
        let (slowest, at_len, longest) = run(seed, steps);
        println!(
            "seed {seed}: {steps} steps, slowest step {:.1} ms (composition of {at_len} characters), longest composition {longest}",
            slowest.as_secs_f64() * 1000.0
        );
    }
}
