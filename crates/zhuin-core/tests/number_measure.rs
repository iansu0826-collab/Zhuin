//! A number followed by a measure word (10個), typed on keys that are Bopomofo too (`10` = ㄅㄢ).
use zhuin_core::bopomofo::parse_reading;
use zhuin_core::lm::LmBuilder;
use zhuin_core::session::Options;
use zhuin_core::{Engine, Key, Lexicon, Session};

fn engine() -> Engine {
    let mut lex = Lexicon::new();
    for &(w, r, c) in &[
        ("個", "ㄍㄜˋ", 9000.0),
        ("各", "ㄍㄜˋ", 2000.0),
        ("年", "ㄋㄧㄢˊ", 5000.0),
        ("天", "ㄊㄧㄢ", 5000.0),
        ("杯", "ㄅㄟ", 800.0),
        ("公", "ㄍㄨㄥ", 900.0),
        ("斤", "ㄐㄧㄣ", 700.0),
        ("公斤", "ㄍㄨㄥ ㄐㄧㄣ", 900.0),
        ("家", "ㄐㄧㄚ", 4000.0),
        ("半", "ㄅㄢˋ", 3000.0),
        ("班", "ㄅㄢ", 2000.0),
        ("辦", "ㄅㄢˋ", 1000.0),
        ("半個", "ㄅㄢˋ ㄍㄜˋ", 5000.0),
        ("半年", "ㄅㄢˋ ㄋㄧㄢˊ", 5000.0),
        ("半天", "ㄅㄢˋ ㄊㄧㄢ", 5000.0),
        ("辦事", "ㄅㄢˋ ㄕˋ", 5000.0),
        ("事", "ㄕˋ", 1000.0),
        ("是", "ㄕˋ", 9000.0),
        ("大", "ㄉㄚˋ", 5000.0),
        ("大家", "ㄉㄚˋ ㄐㄧㄚ", 9000.0),
        ("都", "ㄉㄡ", 9000.0),
        ("之", "ㄓ", 5000.0),
        ("知", "ㄓ", 3000.0),
        ("道", "ㄉㄠˋ", 3000.0),
        ("知道", "ㄓ ㄉㄠˋ", 9000.0),
        ("這", "ㄓㄜˋ", 5000.0),
        ("這個", "ㄓㄜˋ ㄍㄜˋ", 9000.0),
        ("至", "ㄓˋ", 3000.0),
        ("買", "ㄇㄞˇ", 3000.0),
        ("嗎", "˙ㄇㄚ", 5000.0),
        ("我", "ㄨㄛˇ", 9000.0),
    ] {
        lex.add(w, parse_reading(r), c);
    }
    lex.finalize();
    let mut b = LmBuilder::new();
    for (w, n) in [("半個", 50), ("半年", 50), ("半天", 50), ("辦事", 50), ("大家", 90), ("知道", 90), ("這個", 90), ("個", 90), ("年", 50), ("是", 90)] {
        let id = lex.word_id(w).unwrap();
        for _ in 0..n {
            b.add_clause(&[id]);
        }
    }
    let lm = b.build(&lex, Default::default());
    Engine::new(lex, lm)
}

fn session(f: impl Fn(&mut Options)) -> Session {
    let mut s = Session::new();
    let mut o = Options { emoji: false, ..Options::default() };
    f(&mut o);
    s.set_options(o);
    s
}

fn typ(s: &mut Session, e: &mut Engine, keys: &str) -> String {
    for c in keys.chars() {
        s.handle_key(e, Key::Char(c), false);
    }
    s.preedit().to_string()
}

fn fresh(e: &mut Engine, keys: &str) -> String {
    typ(&mut session(|_| ()), e, keys)
}

fn list(s: &mut Session, e: &mut Engine) -> Vec<String> {
    s.handle_key(e, Key::Down, false);
    s.page_candidates().into_iter().map(|(_, t)| t).collect()
}

fn pick(s: &mut Session, e: &mut Engine, text: &str) {
    let l = list(s, e);
    let row = l.iter().position(|t| t == text).unwrap_or_else(|| panic!("{text} not in {l:?}"));
    assert!(s.select_row(e, row));
}

#[test]
fn digits_before_a_measure_word_are_a_number() {
    let mut e = engine();
    for (keys, want) in [
        ("10ek4", "10個"), // was 半個: 10 = ㄅㄢ with its tone left out
        ("20ek4", "20個"),
        ("80ek4", "80個"),
        ("18ek4", "18個"),
        ("8ek4", "8個"),
        ("10su06", "10年"),
        ("10wu0 ", "10天"), // first tone, ended by Space
        ("10ej/ rup ", "10公斤"),
        ("2.5ek4", "2.5個"),
        ("51o ", "5杯"), // the 1 is the ㄅ of 杯
        ("a9310ek4", "買10個"), // inside a sentence
        ("100ek4", "100個"),
    ] {
        assert_eq!(fresh(&mut e, keys), want, "{keys}");
    }
}

#[test]
fn other_syllables_after_digit_keys_stay_chinese() {
    let mut e = engine();
    for (keys, want) in [
        ("104ek4", "半個"), // its tone typed
        ("104wu0 ", "半天"),
        ("284ru8 ", "大家"),
        ("10g4", "辦事"), // a missed tone, and 是 / 事 is no measure word
        ("52l4", "知道"),
        ("5kek4", "這個"),
        ("5k4ek4", "這個"),
        ("5g ", "5g "), // units and codes
        ("4k ", "4k "),
    ] {
        assert_eq!(fresh(&mut e, keys), want, "{keys}");
    }
}

#[test]
fn works_with_mixed_english_off_and_not_with_numbers_off() {
    let mut e = engine();
    for (keys, want) in [("10ek4", "10個"), ("10su06", "10年"), ("10wu0 ", "10天"), ("80ek4", "80個"), ("10g4", "辦事"), ("104ek4", "半個")] {
        assert_eq!(typ(&mut session(|o| o.mixed_english = false), &mut e, keys), want, "{keys}");
    }
    for mixed in [true, false] {
        let mut s = session(|o| {
            o.numbers = false;
            o.mixed_english = mixed;
        });
        assert_eq!(typ(&mut s, &mut e, "10ek4"), "半個");
        assert!(!list(&mut s, &mut e).contains(&"10個".to_string()));
    }
}

#[test]
fn the_list_offers_the_other_reading_and_remembers_it() {
    let mut e = engine();
    for mixed in [true, false] {
        let new = || session(|o| o.mixed_english = mixed);
        let mut s = new();
        typ(&mut s, &mut e, "10ek4");
        pick(&mut s, &mut e, "半個");
        assert_eq!(s.preedit(), "半個");
        assert_eq!(s.cursor_utf16(), 2);
        assert_eq!(typ(&mut new(), &mut e, "10ek4"), "半個"); // chosen before
        assert_eq!(typ(&mut new(), &mut e, "10su06"), "10年"); // only for those keys

        // and back
        let mut s = new();
        typ(&mut s, &mut e, "10ek4");
        pick(&mut s, &mut e, "10個");
        assert_eq!(s.preedit(), "10個");
        assert_eq!(typ(&mut s, &mut e, "g4"), "10個是"); // typing goes on after it
        s.handle_key(&mut e, Key::Enter, false);
        assert_eq!(s.take_commit(), "10個是");
        assert_eq!(typ(&mut new(), &mut e, "10ek4"), "10個");
    }
    // Not only measure words, once chosen.
    let mut s = session(|_| ());
    typ(&mut s, &mut e, "10g4");
    pick(&mut s, &mut e, "10是");
    assert_eq!(s.preedit(), "10是");
    assert_eq!(fresh(&mut e, "10g4"), "10是");
}

#[test]
fn nothing_is_remembered_with_learning_off() {
    let mut e = engine();
    e.set_learning(false);
    let mut s = session(|_| ());
    typ(&mut s, &mut e, "10ek4");
    pick(&mut s, &mut e, "半個");
    assert_eq!(s.preedit(), "半個");
    assert_eq!(fresh(&mut e, "10ek4"), "10個");
}

#[test]
fn a_number_whose_last_digit_is_a_tone_key_is_offered() {
    let mut e = engine();
    for (keys, want) in [("54ek4", "54個"), ("104ek4", "104個"), ("10 ek4", "10個")] {
        let mut s = session(|_| ());
        assert_ne!(typ(&mut s, &mut e, keys), want);
        pick(&mut s, &mut e, want);
        assert_eq!(s.preedit(), want);
        assert_ne!(fresh(&mut e, keys), want, "the typed tone stays the default");
    }
    // full-width mode shows and types the digits full-width
    let mut s = session(|o| o.full_width = true);
    typ(&mut s, &mut e, "54ek4");
    pick(&mut s, &mut e, "５４個");
    assert_eq!(s.preedit(), "５４個");
}

#[test]
fn toneless_mode_keeps_the_chinese_and_offers_the_number() {
    let mut e = engine();
    for keys in ["10ek4", "10ek"] {
        let mut s = session(|o| o.toneless = true);
        assert_eq!(typ(&mut s, &mut e, keys), "半個"); // leaving the tone out is normal here
        pick(&mut s, &mut e, "10個");
        assert_eq!(s.preedit(), "10個");
        assert_eq!(s.cursor_utf16(), 3);
        s.handle_key(&mut e, Key::Enter, false);
        assert_eq!(s.take_commit(), "10個");
    }
}

#[test]
fn seven_before_a_measure_word_is_not_the_light_tone_mark() {
    let mut e = engine();
    for mixed in [true, false] {
        for (keys, want) in [("7ek4", "7個"), ("7su06", "7年"), ("7wu0 ", "7天"), ("a937ek4", "買7個"), ("7a8ji3", "嗎我"), ("7g4", "是")] {
            assert_eq!(typ(&mut session(|o| o.mixed_english = mixed), &mut e, keys), want, "{keys}");
        }
    }
}
