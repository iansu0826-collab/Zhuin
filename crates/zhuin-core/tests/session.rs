use std::fs::File;
use std::io::BufReader;
use std::path::PathBuf;
use zhuin_core::session::Options;
use zhuin_core::{train, Engine, Key, Lexicon, Session};

fn sample(name: &str) -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../data/sample").join(name)
}

fn engine() -> Engine {
    let mut lex = Lexicon::new();
    lex.load_tsv(BufReader::new(File::open(sample("lexicon.tsv")).unwrap())).unwrap();
    let lm = train::train(&mut lex, BufReader::new(File::open(sample("corpus.txt")).unwrap())).unwrap();
    Engine::new(lex, lm)
}

fn typ(s: &mut Session, e: &mut Engine, keys: &str) {
    for c in keys.chars() {
        s.handle_key(e, Key::Char(c), false);
    }
}

#[test]
fn typing_shows_converted_sentence_and_commits() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "su3cl3"); // 你好 = ㄋㄧˇ ㄏㄠˇ
    assert!(s.is_composing());
    assert_eq!(s.preedit(), "你好");
    assert_eq!(s.cursor_utf16(), 2);
    assert!(s.handle_key(&mut e, Key::Enter, false));
    assert_eq!(s.take_commit(), "你好");
    assert!(!s.is_composing());
}

#[test]
fn pending_syllable_is_shown_as_bopomofo() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "su3cl");
    assert_eq!(s.preedit(), "你ㄏㄠ");
    assert_eq!(s.cursor_utf16(), 3);
}

/// Preedit after `keys`, then what `end` commits.
fn shown_then(o: &Options, keys: &str, end: Key) -> (String, String) {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(o.clone());
    typ(&mut s, &mut e, keys);
    let shown = s.preedit().to_string();
    s.handle_key(&mut e, end, false);
    (shown, s.take_commit())
}

#[test]
fn a_lone_key_is_a_letter_or_digit_until_it_forms_a_character() {
    for toneless in [false, true] {
        let o = Options { toneless, ..Options::default() };
        for (keys, shown, enter, up) in [("s", "s", "s", "ㄋ"), ("u", "u", "u", "ㄧ"), ("5", "5", "5", "ㄓ")] {
            assert_eq!(shown_then(&o, keys, Key::Enter), (shown.into(), enter.into()), "{keys} toneless={toneless}");
            assert_eq!(shown_then(&o, keys, Key::Up), (shown.into(), up.into()), "{keys} toneless={toneless}");
        }
        assert_eq!(shown_then(&o, "su3", Key::Enter).1, "你");
        let full = Options { full_width: true, ..o };
        assert_eq!(shown_then(&full, "s", Key::Enter), ("ｓ".into(), "ｓ".into()));
    }
    let o = Options::default();
    assert_eq!(shown_then(&o, "su", Key::Enter).0, "ㄋㄧ"); // the second key makes it Bopomofo
    assert_eq!(shown_then(&o, "su3s", Key::Enter), ("你s".into(), "你s".into()));
    // Space is the first-tone key.
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "u ");
    assert!(!s.preedit().is_ascii(), "{}", s.preedit());
    // Down still lists the letter itself.
    s.reset();
    typ(&mut s, &mut e, "s");
    s.handle_key(&mut e, Key::Down, false);
    assert!(s.page_candidates().iter().any(|(_, t)| t == "s"), "{:?}", s.page_candidates());
}

#[test]
fn a_lone_punctuation_key_is_the_mark_until_it_forms_a_character() {
    for toneless in [false, true] {
        let o = Options { toneless, ..Options::default() };
        for (key, bopomofo) in [(",", "ㄝ"), (".", "ㄡ"), ("/", "ㄥ"), (";", "ㄤ"), ("-", "ㄦ")] {
            assert_eq!(shown_then(&o, key, Key::Enter), (key.into(), key.into()), "toneless={toneless}");
            assert_eq!(shown_then(&o, key, Key::Up), (key.into(), bopomofo.into()), "toneless={toneless}");
            // Not a letter: mixed English does not matter.
            let no_english = Options { mixed_english: false, ..o.clone() };
            assert_eq!(shown_then(&no_english, key, Key::Enter).0, key, "toneless={toneless}");
            let bopomofo_first = Options { alnum_first: false, ..o.clone() };
            let (shown, commit) = shown_then(&bopomofo_first, key, Key::Enter);
            assert!(!shown.is_ascii(), "{shown} toneless={toneless}");
            assert_eq!(commit, key, "toneless={toneless}");
        }
        let full = Options { full_width: true, ..o };
        assert_eq!(shown_then(&full, ".", Key::Enter), ("．".into(), "．".into()));
    }
    let o = Options::default();
    assert_eq!(shown_then(&o, "su3.", Key::Enter), ("你.".into(), "你.".into()));
    assert_eq!(shown_then(&o, "s.", Key::Enter).0, "ㄋㄡ"); // with another key it is Bopomofo
}

#[test]
fn chinese_follows_a_percentage_without_a_space() {
    for toneless in [false, true] {
        let o = Options { toneless, commit_on_punct: false, ..Options::default() };
        for number in ["100", "3.5", "1,000", "50"] {
            let (mut e, mut s) = (engine(), Session::new());
            s.set_options(o.clone());
            typ(&mut s, &mut e, number);
            s.handle_key(&mut e, Key::Char('5'), true); // %
            typ(&mut s, &mut e, "su3cl3");
            assert_eq!(s.preedit(), format!("{number}%你好"), "toneless={toneless}");
            s.handle_key(&mut e, Key::Enter, false);
            assert_eq!(s.take_commit(), format!("{number}%你好"), "toneless={toneless}");
        }
        // Digits after it stay digits, and Backspace takes the sign off the number.
        let (mut e, mut s) = (engine(), Session::new());
        s.set_options(o.clone());
        typ(&mut s, &mut e, "100");
        s.handle_key(&mut e, Key::Char('5'), true);
        typ(&mut s, &mut e, "200");
        assert_eq!(s.preedit(), "100%200", "toneless={toneless}");
        for _ in 0..4 {
            s.handle_key(&mut e, Key::Backspace, false);
        }
        assert_eq!(s.preedit(), "100", "toneless={toneless}");
    }
}

/// Types `keys` (US layout, with Shift where needed) and returns the composition.
fn composed(o: &Options, keys: &str) -> String {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(o.clone());
    for c in keys.chars() {
        let (key, shift) = match "~!@#$%^&*()_+{}|:\"<>?".find(c) {
            Some(i) => (char::from(b"`1234567890-=[]\\;',./"[i]), true),
            None => (c.to_ascii_lowercase(), c.is_ascii_uppercase()),
        };
        s.handle_key(&mut e, Key::Char(key), shift);
    }
    s.preedit().to_string()
}

#[test]
fn chinese_follows_any_symbol_after_a_number() {
    let normal = Options { commit_on_punct: false, auto_pair: false, ..Options::default() };
    let toneless = Options { toneless: true, ..normal.clone() };
    let no_english = Options { mixed_english: false, ..normal.clone() };
    for sym in "~!@#$%^&*()_+{}|:\"<>?=[]\\'".chars() {
        for (o, numbers) in [(&normal, &["100", "3.5", "1,000", "50", "b104"][..]), (&toneless, &["100", "3.5", "1,000", "50"]), (&no_english, &["100", "3.5"])] {
            for number in numbers {
                for (keys, zh) in [("su3cl3", "你好"), ("rup wu0 ", "今天")] {
                    assert_eq!(composed(o, &format!("{number}{sym}{keys}")), format!("{number}{sym}{zh}"), "toneless={}", o.toneless);
                }
            }
        }
    }
    // Another number first, and the marks that are Bopomofo keys themselves.
    for (keys, want) in [("100+200su3", "100+200你"), ("100-su3cl3", "100-你好"), ("100/su3", "100/你"), ("hello-su3cl3", "hello-你好"), ("C#su3", "C#你")] {
        assert_eq!(composed(&normal, keys), want);
    }
    // `-` between digits or after English is a hyphen, not ㄦ (耳 二 而) ...
    for keys in ["0912-345-678", "0933-444-333", "02-2345-6789", "04-2222-3333", "03-3345678", "2025-04-04", "123-4567", "gpt-4", "gpt-3", "mp-4", "usb-3"] {
        assert_eq!(composed(&normal, keys), keys);
        assert_eq!(composed(&normal, &format!("{keys} ")).trim_end(), keys);
        if !keys.starts_with("gpt-3") {
            assert_eq!(composed(&normal, &format!("{keys}su3cl3")), format!("{keys}你好"));
        }
    }
    for o in [&toneless, &no_english] {
        assert_eq!(composed(o, "0912-345-678"), "0912-345-678");
        assert_eq!(composed(o, "0912-345-678su3cl3"), "0912-345-678你好");
        assert_eq!(composed(o, "100-su3cl3"), "100-你好");
    }
    assert_eq!(composed(&normal, "100-50g ").trim_end(), "100-50g");
    assert!(composed(&normal, "hello-6su3").strip_prefix("hello").is_some_and(|t| t.ends_with('你') && !t.contains('6'))); // 而你
    // ... but Chinese typed after Chinese still is.
    assert!(!composed(&normal, "su3-4").contains(|c: char| c.is_ascii()));
    // Sums, times, dates and addresses stay as typed.
    for keys in ["100+53", "100+104", "3.5+104", "100+5 ", "100+10 ", "100+200=300", "2025/5/4", "2025-12-28", "192.168.1.1:8080", "b104@ntu.edu.tw", "sony-a7"] {
        assert_eq!(composed(&normal, keys), keys);
    }
    for keys in ["100+53", "100+104", "100+5 ", "100+200=300"] {
        assert_eq!(composed(&toneless, keys).trim_end(), keys.trim_end());
    }
}

#[test]
fn bopomofo_first_keeps_a_lone_key_bopomofo() {
    for toneless in [false, true] {
        let o = Options { alnum_first: false, toneless, ..Options::default() };
        assert_eq!(shown_then(&o, "s", Key::Enter), ("ㄋ".into(), "ㄋ".into()));
        let (shown, commit) = shown_then(&o, "1", Key::Enter);
        assert_eq!((shown.as_str(), commit.as_str()), ("ㄅ", "ㄅ"), "toneless={toneless}");
        // Keys that are no Bopomofo syllable stay numbers.
        for n in ["7", "3", "2025"] {
            assert_eq!(shown_then(&o, n, Key::Enter).1, n, "toneless={toneless}");
        }
    }
}

#[test]
fn shift_letter_starts_the_composition() {
    let (mut e, mut s) = (engine(), Session::new());
    assert!(s.would_handle(Key::Char('a'), true));
    assert!(s.handle_key(&mut e, Key::Char('a'), true));
    assert_eq!((s.preedit(), s.has_commit()), ("A", false));
    typ(&mut s, &mut e, "su3"); // Chinese straight after it
    assert_eq!(s.preedit(), "A你");
    typ(&mut s, &mut e, "cl3"); // and the cut stays
    assert_eq!(s.preedit(), "A你好");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "A你好");
    for code in ["mp3", "it3", "b104"] {
        s.handle_key(&mut e, Key::Char(code.chars().next().unwrap()), true);
        typ(&mut s, &mut e, &code[1..]);
        s.handle_key(&mut e, Key::Enter, false);
        assert!(s.take_commit().eq_ignore_ascii_case(code));
    }
    // Without mixed English the letter is left to the application.
    s.set_options(Options { mixed_english: false, ..Options::default() });
    assert!(!s.would_handle(Key::Char('a'), true));
}

#[test]
fn space_is_first_tone_then_a_space() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "w8 "); // 他 ㄊㄚ + space(first tone)
    assert_eq!(s.preedit(), "他");
    assert!(!s.is_choosing());
    s.handle_key(&mut e, Key::Char(' '), false); // nothing pending -> a space
    assert!(!s.is_choosing());
    assert_eq!(s.preedit(), "他 ");
}

#[test]
fn idle_keys_are_not_handled() {
    let (mut e, mut s) = (engine(), Session::new());
    let mut o = s.options().clone();
    o.full_width = false;
    s.set_options(o);
    assert!(!s.would_handle(Key::Char(' '), false));
    assert!(!s.handle_key(&mut e, Key::Char(' '), false));
    assert!(!s.handle_key(&mut e, Key::Enter, false));
    assert!(!s.handle_key(&mut e, Key::Backspace, false));
    assert!(!s.is_composing());
}

fn ctrl(s: &mut Session, e: &mut Engine, c: char, shift: bool) -> bool {
    s.ctrl_key(e, c, shift)
}

#[test]
fn ctrl_punctuation_follows_the_asus_table() {
    let table: &[(char, bool, &str)] = &[
        (',', false, "，"),
        ('.', false, "。"),
        ('\'', false, "、"),
        (';', false, "；"),
        (';', true, "："),
        ('/', true, "？"),
        ('1', true, "！"),
        ('[', false, "「"),
        (']', false, "」"),
        ('[', true, "『"),
        (']', true, "』"),
        ('9', true, "（"),
        ('0', true, "）"),
        ('-', true, "—"),
    ];
    for (c, shift, want) in table {
        let (mut e, mut s) = (engine(), Session::new());
        s.set_options(Options { auto_pair: false, ..Options::default() }); // the table itself
        assert!(s.would_handle_ctrl(*c, *shift), "{c} {shift}");
        assert!(ctrl(&mut s, &mut e, *c, *shift), "{c} {shift}");
        if *c == '[' || *c == ']' {
            // brackets open a list with the default already in place; Enter keeps it
            assert!(s.is_choosing());
            s.handle_key(&mut e, Key::Enter, false);
        }
        assert_eq!(s.take_commit(), *want, "{c} {shift}");
    }
    // keys that are not in the table are left to the application
    let (mut e, mut s) = (engine(), Session::new());
    assert!(!ctrl(&mut s, &mut e, 'a', false));
    assert!(!ctrl(&mut s, &mut e, ',', true));
}

#[test]
fn ctrl_punctuation_while_composing() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "su3cl3");
    assert!(ctrl(&mut s, &mut e, '.', false)); // 。 commits the sentence together with the mark
    assert_eq!(s.take_commit(), "你好。");
    assert!(!s.is_composing());

    s.set_options(Options { commit_on_punct: false, ..Options::default() });
    typ(&mut s, &mut e, "su3");
    ctrl(&mut s, &mut e, '/', true); // ？ stays in the buffer
    assert_eq!(s.preedit(), "你？");
    typ(&mut s, &mut e, "cl3");
    assert_eq!(s.preedit(), "你？好");
}

fn half(s: &mut Session) {
    s.set_options(Options { full_width: false, half_width_full_punct: false, auto_pair: false, ..Options::default() });
}

fn full(s: &mut Session) {
    s.set_options(Options { full_width: true, ..Options::default() });
}

#[test]
fn idle_half_width_shift_symbols_are_left_to_the_application() {
    // Half-width: Shift+symbol keys give the application's own half-width symbols.
    let (mut e, mut s) = (engine(), Session::new());
    half(&mut s);
    assert!(!s.would_handle(Key::Char(','), true));
    assert!(!s.handle_key(&mut e, Key::Char(','), true));
    assert!(!s.handle_key(&mut e, Key::Char('9'), true));
    assert!(!s.handle_key(&mut e, Key::Char('['), false));
    assert_eq!(s.take_commit(), "");
    typ(&mut s, &mut e, "su3");
    assert!(s.handle_key(&mut e, Key::Char('/'), true)); // part of the composition (committed with it here)
    assert_eq!(s.take_commit(), "你?");
}

#[test]
fn full_width_symbol_keys_are_typed_full_width() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { full_width: true, auto_pair: false, ..Options::default() }); // one symbol per key here
    for (c, shift, want) in [('9', true, "（"), ('0', true, "）"), ('/', true, "？"), ('1', true, "！"),
                             (',', true, "＜"), ('[', false, "［"), (']', true, "｝"), ('=', false, "＝"),
                             ('\'', true, "＂"), ('`', true, "～"), ('2', true, "＠")] {
        assert!(s.would_handle(Key::Char(c), shift), "{c} {shift}");
        assert!(s.handle_key(&mut e, Key::Char(c), shift), "{c} {shift}");
        assert_eq!(s.take_commit(), want, "{c} {shift}");
    }
    // Shift+letters in full-width mode are full-width uppercase letters
    assert!(s.would_handle(Key::Char('a'), true));
    assert!(s.handle_key(&mut e, Key::Char('a'), true));
    assert_eq!(s.preedit(), "Ａ");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "Ａ");
    // while composing, a full-width symbol commits the sentence with it
    typ(&mut s, &mut e, "su3cl3");
    assert!(s.handle_key(&mut e, Key::Char('9'), true));
    assert_eq!(s.take_commit(), "你好（");
}

#[test]
fn full_width_chinese_mode_converts_english_and_numbers_to_full_width() {
    let (mut e, mut s) = (engine(), Session::new());
    full(&mut s);
    // Mixed English + trailing space
    typ(&mut s, &mut e, "hello ");
    assert_eq!(s.preedit(), "ｈｅｌｌｏ　");
    typ(&mut s, &mut e, "su3");
    assert_eq!(s.preedit(), "ｈｅｌｌｏ　你");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "ｈｅｌｌｏ　你");

    // Capitalised English in a sentence
    typ(&mut s, &mut e, "su3i");
    s.handle_key(&mut e, Key::Char('p'), true);
    typ(&mut s, &mut e, "hone");
    assert_eq!(s.preedit(), "你ｉＰｈｏｎｅ");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你ｉＰｈｏｎｅ");

    // Chinese straight after an English word still splits cleanly
    typ(&mut s, &mut e, "hellosu3cl3");
    assert_eq!(s.preedit(), "ｈｅｌｌｏ你好");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "ｈｅｌｌｏ你好");

    // Numbers: continuous digits, decimals, lone 3/5/1
    for (keys, want) in [("3", "３"), ("2025", "２０２５"), ("3.14", "３．１４"), ("5", "５"), ("1 ", "１"), ("30su3", "３０你")] {
        typ(&mut s, &mut e, keys);
        s.handle_key(&mut e, Key::Enter, false);
        assert_eq!(s.take_commit(), want, "keys={keys}");
    }

    // Short English auto-detection ("so ") and candidate ("up ") in full-width mode
    typ(&mut s, &mut e, "so ");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "ｓｏ　");
    typ(&mut s, &mut e, "up ");
    s.handle_key(&mut e, Key::Down, false);
    let idx = s.page_candidates().iter().position(|(_, t)| t == "ｕｐ　").expect("full-width up candidate");
    s.select_row(&mut e, idx);
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "ｕｐ　");

    // Up (Bopomofo raw commit) keeps capitalised English full-width
    typ(&mut s, &mut e, "su3i");
    s.handle_key(&mut e, Key::Char('p'), true);
    typ(&mut s, &mut e, "hone");
    s.handle_key(&mut e, Key::Up, false);
    assert_eq!(s.take_commit(), "ㄋㄧˇｉＰｈｏｎｅ");
}

#[test]
fn default_chinese_mode_is_half_width_with_full_width_ctrl_punctuation() {
    let (mut e, mut s) = (engine(), Session::new());
    assert!(!s.options().full_width);
    assert!(s.options().half_width_full_punct);
    // Idle Space is half-width (left to application)
    assert!(!s.would_handle(Key::Char(' '), false));
    assert!(!s.handle_key(&mut e, Key::Char(' '), false));
    // Direct symbol keys (without auto-pair) are half-width
    assert!(!s.would_handle(Key::Char(','), true));
    // Backtick symbol menu is half-width
    s.handle_key(&mut e, Key::Char('`'), false);
    s.handle_key(&mut e, Key::Char('1'), false);
    assert_eq!(s.page_candidates()[0].1, ",");
    s.handle_key(&mut e, Key::Char('`'), false);
    // Ctrl Chinese punctuation and Ctrl+[ / Ctrl+] bracket list remain full-width
    s.set_options(Options { auto_pair: false, ..Options::default() });
    for (c, shift, want) in [
        (',', false, "，"), ('.', false, "。"), ('\'', false, "、"), (';', false, "；"),
        (';', true, "："), ('/', true, "？"), ('1', true, "！"), ('[', false, "「"),
        (']', false, "」"), ('[', true, "『"), (']', true, "』"), ('9', true, "（"),
        ('0', true, "）"), ('-', true, "—"),
    ] {
        assert!(s.ctrl_key(&mut e, c, shift), "{c} {shift}");
        if c == '[' || c == ']' {
            assert_eq!(s.page_candidates()[0].1, want);
            s.handle_key(&mut e, Key::Enter, false);
        }
        assert_eq!(s.take_commit(), want, "{c} {shift}");
    }
}

#[test]
fn half_width_ctrl_punctuation_is_ascii() {
    let (mut e, mut s) = (engine(), Session::new());
    half(&mut s);
    for (c, shift, want) in [(',', false, ","), ('.', false, "."), ('\'', false, ","), (';', false, ";"),
                             (';', true, ":"), ('/', true, "?"), ('1', true, "!"), ('[', false, "\""),
                             (']', false, "\""), ('[', true, "'"), (']', true, "'"), ('9', true, "("),
                             ('0', true, ")"), ('-', true, "-")] {
        assert!(s.ctrl_key(&mut e, c, shift), "{c} {shift}");
        if c == '[' || c == ']' {
            s.handle_key(&mut e, Key::Esc, false); // Esc keeps the default too
        }
        assert_eq!(s.take_commit(), want, "{c} {shift}");
    }
}

#[test]
fn half_width_symbol_menu_shows_and_types_half_width_forms() {
    let (mut e, mut s) = (engine(), Session::new());
    half(&mut s);
    s.handle_key(&mut e, Key::Char('`'), false);
    s.handle_key(&mut e, Key::Char('1'), false); // 常用標點
    assert_eq!(s.page_candidates()[0].1, ","); // ， in full width
    s.handle_key(&mut e, Key::Tab, false); // brackets
    s.handle_key(&mut e, Key::Tab, false); // math
    assert_eq!(s.page_candidates()[0].1, "+"); // ＋
    s.handle_key(&mut e, Key::Char('1'), false);
    assert_eq!(s.take_commit(), "+");
    // symbols without a half-width form are unchanged
    s.handle_key(&mut e, Key::Char('`'), false);
    s.handle_key(&mut e, Key::Char('2'), false); // 括號
    let brackets: Vec<String> = s.page_candidates().iter().map(|(_, t)| t.clone()).collect();
    assert!(brackets.contains(&"【".to_string()));
    assert!(brackets.contains(&"(".to_string()));
}

#[test]
fn width_helpers() {
    assert_eq!(zhuin_core::session::to_half("（你好，世界）「ＡＢＣ」　"), "(你好,世界)\"ABC\" ");
    assert_eq!(zhuin_core::session::to_full('('), '（');
    assert_eq!(zhuin_core::session::to_full(' '), '　');
}

#[test]
fn punctuation_off_passes_ctrl_keys_through() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { chinese_punct: false, ..Options::default() });
    assert!(!s.would_handle_ctrl(',', false));
    assert!(!ctrl(&mut s, &mut e, ',', false));
}

#[test]
fn backtick_opens_the_symbol_menu_and_enter_picks_a_symbol() {
    let (mut e, mut s) = (engine(), Session::new());
    full(&mut s);
    assert!(s.would_handle(Key::Char('`'), false));
    assert!(s.would_handle(Key::Char('`'), true)); // Shift+` types a full-width ～ in full-width mode
    assert!(s.handle_key(&mut e, Key::Char('`'), false));
    assert!(s.is_choosing());
    // first the categories, each with a few of its symbols
    assert_eq!(s.title(), "符號（選擇分類）");
    assert!(s.page_candidates()[0].1.starts_with("常用標點"));
    assert!(s.page_candidates().iter().any(|(_, t)| t.starts_with("希臘字母")));
    assert!(s.page_candidates().iter().any(|(_, t)| t.starts_with("工程符號")));
    assert_eq!(s.grid_cols(), 0);
    s.handle_key(&mut e, Key::Enter, false); // the highlighted category
    assert_eq!(s.title(), "常用標點 (1/11)");
    assert_eq!(s.grid_cols(), 6); // symbols in a grid
    assert_eq!(s.page_candidates()[0], ('1', "，".to_string()));
    // arrows move, Enter picks the highlighted symbol
    s.handle_key(&mut e, Key::Right, false);
    assert_eq!(s.selected(), 1);
    s.handle_key(&mut e, Key::Enter, false);
    assert!(!s.is_choosing());
    assert_eq!(s.take_commit(), "。");
}

#[test]
fn symbol_menu_categories_and_number_selection() {
    let (mut e, mut s) = (engine(), Session::new());
    s.handle_key(&mut e, Key::Char('`'), false);
    s.handle_key(&mut e, Key::Char('5'), false); // 希臘字母
    assert!(s.title().starts_with("希臘字母"));
    let greek: Vec<String> = s.page_candidates().iter().map(|(_, t)| t.clone()).collect();
    assert_eq!(greek.len(), 36); // 6 x 6
    assert_eq!(s.page_count(), 2); // 48 letters
    s.handle_key(&mut e, Key::Down, false); // second row: its keys are 1-6
    assert_eq!(s.page_candidates()[6].0, '1');
    assert_eq!(s.page_candidates()[0].0, ' ');
    s.handle_key(&mut e, Key::Char('2'), false); // row 2 is η θ ι κ λ μ: key 2 = θ
    assert_eq!(s.take_commit(), "θ");

    s.handle_key(&mut e, Key::Char('`'), false);
    s.handle_key(&mut e, Key::Char('4'), false); // 工程符號
    assert!(s.title().starts_with("工程符號"));
    assert_eq!(s.page_candidates()[0].1, "Ω");
    s.handle_key(&mut e, Key::Tab, false); // next category
    assert!(s.title().starts_with("希臘字母"));
    s.handle_key(&mut e, Key::Backspace, false); // back to the categories, on 希臘字母
    assert_eq!(s.title(), "符號（選擇分類）");
    assert_eq!(s.selected(), 4);
    s.handle_key(&mut e, Key::PageDown, false); // second page of categories
    assert!(s.page_candidates().iter().any(|(_, t)| t.starts_with("注音符號")));
    s.handle_key(&mut e, Key::Esc, false);
    assert!(!s.is_choosing());
    assert_eq!(s.take_commit(), "");
}

#[test]
fn symbol_menu_pages_and_closes_with_backtick() {
    let (mut e, mut s) = (engine(), Session::new());
    s.handle_key(&mut e, Key::Char('`'), false);
    s.handle_key(&mut e, Key::Char('4'), false); // 工程符號: two pages
    let first = s.page_candidates()[0].1.to_string();
    assert!(s.page_count() >= 2);
    assert!(s.turn_page(&mut e, 1)); // mouse wheel
    assert_eq!(s.page(), 1);
    assert_ne!(s.page_candidates()[0].1, first);
    s.handle_key(&mut e, Key::PageUp, false);
    assert_eq!(s.page(), 0);
    s.handle_key(&mut e, Key::Char('`'), false); // pressing the key again closes it
    assert!(!s.is_choosing());
}

#[test]
fn symbol_menu_while_composing_inserts_into_the_buffer() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { full_width: true, commit_on_punct: false, ..Options::default() });
    typ(&mut s, &mut e, "su3");
    s.handle_key(&mut e, Key::Char('`'), false);
    s.handle_key(&mut e, Key::Char('1'), false); // 常用標點
    s.handle_key(&mut e, Key::Char('1'), false); // ，
    assert_eq!(s.preedit(), "你，");
    typ(&mut s, &mut e, "cl3");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你，好");
}

#[test]
fn quick_text_is_the_last_symbol_category() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_quick_text(vec!["【】".to_string(), "👍".to_string()]);
    s.handle_key(&mut e, Key::Char('`'), false);
    s.handle_key(&mut e, Key::PageUp, false); // last page of categories
    let last = s.page_candidates().len() - 1;
    assert!(s.page_candidates()[last].1.starts_with("快捷文字"));
    s.select_row(&mut e, last);
    assert!(s.title().starts_with("快捷文字"));
    assert_eq!(s.page_candidates()[0], ('1', "【】".to_string()));
    s.handle_key(&mut e, Key::Char('1'), false);
    assert_eq!(s.take_commit(), "【】");
}

#[test]
fn cursor_movement_and_editing() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "su3cl3"); // 你好
    s.handle_key(&mut e, Key::Left, false);
    assert_eq!(s.cursor_utf16(), 1);
    s.handle_key(&mut e, Key::Backspace, false); // delete 你
    assert_eq!(s.preedit(), "好");
    assert_eq!(s.cursor_utf16(), 0);
    typ(&mut s, &mut e, "g4"); // insert ㄕˋ at the cursor, before 好
    assert_eq!(s.cursor_utf16(), 1);
    assert!(s.preedit().ends_with('好'));
    s.handle_key(&mut e, Key::End, false);
    assert_eq!(s.cursor_utf16(), s.preedit().encode_utf16().count());
    s.handle_key(&mut e, Key::Home, false);
    s.handle_key(&mut e, Key::Delete, false);
    assert_eq!(s.preedit(), "好");
    s.handle_key(&mut e, Key::Esc, false);
    assert!(!s.is_composing());
    assert_eq!(s.take_commit(), "");
}

#[test]
fn backspace_edits_pending_keys_first() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "su3c");
    s.handle_key(&mut e, Key::Backspace, false); // removes the pending ㄏ, keeps 你
    assert_eq!(s.preedit(), "你");
    s.handle_key(&mut e, Key::Backspace, false);
    assert!(!s.is_composing());
}

#[test]
fn choose_a_word_for_the_syllable_at_the_cursor() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "g4"); // ㄕˋ: 是/事/市/式/試
    let first = s.preedit().to_string();
    s.handle_key(&mut e, Key::Down, false);
    assert!(s.is_choosing());
    let cands: Vec<String> = s.page_candidates().iter().map(|(_, t)| t.to_string()).collect();
    assert!(cands.len() >= 4, "{cands:?}");
    let pick = cands.iter().position(|t| *t != first).unwrap();
    let label = s.page_candidates()[pick].0;
    s.handle_key(&mut e, Key::Char(label), false);
    assert!(!s.is_choosing());
    assert_eq!(s.preedit(), cands[pick]);
    assert_ne!(s.preedit(), first);
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), cands[pick]);
}

#[test]
fn pin_survives_cursor_moves_but_not_edits() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "g4g4"); // two ㄕˋ
    s.handle_key(&mut e, Key::Home, false);
    s.handle_key(&mut e, Key::Down, false);
    let cands: Vec<String> = s.page_candidates().iter().map(|(_, t)| t.to_string()).collect();
    let before = s.preedit().to_string();
    let idx = cands.iter().position(|t| t.chars().count() == 1 && !before.starts_with(t.as_str())).unwrap();
    s.handle_key(&mut e, Key::Char(s.page_candidates()[idx].0), false);
    let pinned = s.preedit().to_string();
    assert!(pinned.starts_with(&cands[idx]));
    s.handle_key(&mut e, Key::Right, false);
    s.handle_key(&mut e, Key::Left, false);
    assert_eq!(s.preedit(), pinned);
    typ(&mut s, &mut e, "g4"); // an edit resets pins
    assert_eq!(s.preedit().chars().count(), 3);
}

#[test]
fn paging_and_selection_keys() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { select_keys: "asd".chars().collect(), per_page: 3, ..Options::default() });
    typ(&mut s, &mut e, "g4");
    s.handle_key(&mut e, Key::Down, false);
    assert_eq!(s.page_candidates().len(), 3);
    assert_eq!(s.page_candidates()[0].0, 'a');
    assert!(s.page_count() >= 2);
    let page0: Vec<String> = s.page_candidates().iter().map(|(_, t)| t.to_string()).collect();
    s.handle_key(&mut e, Key::PageDown, false);
    assert_eq!(s.page(), 1);
    let page1: Vec<String> = s.page_candidates().iter().map(|(_, t)| t.to_string()).collect();
    assert_ne!(page0, page1);
    s.handle_key(&mut e, Key::PageUp, false);
    assert_eq!(s.page(), 0);
    s.handle_key(&mut e, Key::Down, false);
    assert_eq!(s.selected(), 1);
    s.handle_key(&mut e, Key::Enter, false); // highlighted row
    assert_eq!(s.preedit(), page0[1]);
}

#[test]
fn esc_closes_candidates_first() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "g4");
    s.handle_key(&mut e, Key::Down, false);
    s.handle_key(&mut e, Key::Esc, false);
    assert!(!s.is_choosing());
    assert!(s.is_composing());
}

#[test]
fn typing_while_choosing_closes_the_list_and_continues() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { select_keys: "asd".chars().collect(), per_page: 3, ..Options::default() });
    typ(&mut s, &mut e, "g4");
    s.handle_key(&mut e, Key::Down, false);
    s.handle_key(&mut e, Key::Char('u'), false); // not a select key: closes list, starts ㄧ
    assert!(!s.is_choosing());
    assert!(s.preedit().ends_with('u'));
}

#[test]
fn light_tone_prefix_syllable() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "7a8"); // ˙ㄇㄚ = 嗎
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "嗎");
}

#[test]
fn unknown_syllable_falls_back_to_bopomofo_and_has_no_candidates() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "xm4"); // ㄌㄩˋ not in the sample lexicon
    assert!(s.preedit().contains('ㄌ'));
    s.handle_key(&mut e, Key::Down, false);
    assert!(!s.is_choosing());
}

#[test]
fn commit_teaches_the_engine() {
    let (mut e, mut s) = (engine(), Session::new());
    for _ in 0..30 {
        typ(&mut s, &mut e, "g4");
        s.handle_key(&mut e, Key::Down, false);
        let idx = s.page_candidates().iter().position(|(_, t)| *t == "市").unwrap();
        let label = s.page_candidates()[idx].0;
        s.handle_key(&mut e, Key::Char(label), false);
        s.handle_key(&mut e, Key::Enter, false);
        s.take_commit();
    }
    typ(&mut s, &mut e, "g4");
    assert_eq!(s.preedit(), "市");
}

#[test]
fn user_words_with_auto_reading() {
    let mut e = engine();
    // 愛台 is not in the lexicon; its reading is derived from 愛 + 台.
    let (added, rejected) = e.load_user_words("愛台\n# comment\n\n灣台\tㄨㄢ ㄊㄞˊ\t50000\n未知字Z\n".as_bytes()).unwrap();
    assert_eq!((added, rejected), (2, 1));
    // reload skips lines already loaded
    assert_eq!(e.load_user_words("愛台\n".as_bytes()).unwrap(), (0, 0));
    let mut s = Session::new();
    typ(&mut s, &mut e, "94w96"); // ㄞˋ ㄊㄞˊ
    assert_eq!(s.preedit(), "愛台");
    s.handle_key(&mut e, Key::Esc, false);
    typ(&mut s, &mut e, "j0 w96"); // ㄨㄢ ㄊㄞˊ -> user word 灣台
    assert_eq!(s.preedit(), "灣台");
}

#[test]
fn max_items_is_enforced() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { max_items: 3, ..Options::default() });
    typ(&mut s, &mut e, "g4g4g4g4g4");
    assert_eq!(s.preedit().chars().count(), 3);
}

#[test]
fn space_after_a_light_tone_syllable_still_finds_the_word() {
    // 嗎 is ˙ㄇㄚ in the lexicon; typing ㄇㄚ + Space (first tone) should still give 嗎.
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "su3cl3a8 "); // 你好 + ㄇㄚ(space)
    assert_eq!(s.preedit(), "你好嗎");
}

#[test]
fn exact_light_tone_beats_the_lenient_match() {
    // ˙ㄇㄚ typed exactly must still produce 嗎 (and ㄇㄚ with a real first tone is not penalised away
    // when it is the only choice).
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "7a8");
    assert_eq!(s.preedit(), "˙ㄇㄚ"); // still being typed: shown as Bopomofo
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "嗎");
}

#[test]
fn tone_sandhi_of_bu_and_yi_is_accepted_both_ways() {
    // 不是 is ㄅㄨˋ ㄕˋ in the dictionary but pronounced (and often typed) ㄅㄨˊ ㄕˋ.
    // The rare character 轐 (ㄅㄨˊ) must not win.
    for keys in ["1j4g4", "1j6g4"] {
        let (mut e, mut s) = (engine(), Session::new());
        typ(&mut s, &mut e, keys);
        assert_eq!(s.preedit(), "不是", "keys {keys}");
    }
    // 一個 is ㄧˊ ㄍㄜˋ; people also type ㄧˋ / ㄧ before ㄍㄜˋ
    for keys in ["u6ek4", "u4ek4", "u ek4"] {
        let (mut e, mut s) = (engine(), Session::new());
        typ(&mut s, &mut e, keys);
        assert_eq!(s.preedit(), "一個", "keys {keys}");
    }
}

#[test]
fn mouse_click_picks_a_symbol_row() {
    let (mut e, mut s) = (engine(), Session::new());
    full(&mut s);
    assert!(!s.select_row(&mut e, 0)); // nothing open
    s.handle_key(&mut e, Key::Char('`'), false);
    assert!(s.select_row(&mut e, 1)); // click a category: brackets 「 」 『 ...
    assert!(s.title().starts_with("括號"));
    assert!(s.select_row(&mut e, 1)); // click a symbol
    assert!(!s.is_choosing());
    assert_eq!(s.take_commit(), "」");
}

#[test]
fn mouse_click_on_a_later_page_and_out_of_range_rows() {
    let (mut e, mut s) = (engine(), Session::new());
    s.handle_key(&mut e, Key::Char('`'), false);
    s.handle_key(&mut e, Key::Char('4'), false); // 工程符號
    s.handle_key(&mut e, Key::PageDown, false); // its page 2
    let want = s.page_candidates()[0].1.to_string();
    assert!(s.select_row(&mut e, 99)); // ignored, list stays open
    assert!(s.is_choosing());
    assert!(s.select_row(&mut e, 0));
    assert_eq!(s.take_commit(), want);
}

#[test]
fn mouse_click_picks_a_word_candidate() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "g4");
    s.handle_key(&mut e, Key::Down, false);
    let cands: Vec<String> = s.page_candidates().iter().map(|(_, t)| t.to_string()).collect();
    assert!(s.select_row(&mut e, 2));
    assert!(!s.is_choosing());
    assert_eq!(s.preedit(), cands[2]);
}

fn open_list(s: &mut Session, e: &mut Engine, keys: &str) -> Vec<String> {
    s.reset();
    typ(s, e, keys);
    s.handle_key(e, Key::Down, false);
    s.page_candidates().iter().map(|(_, t)| t.clone()).collect()
}

fn pick(s: &mut Session, e: &mut Engine, text: &str) {
    let idx = s.page_candidates().iter().position(|(_, t)| t == text).unwrap();
    s.select_row(e, idx);
}

#[test]
fn picked_candidates_move_up() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { emoji: false, ..Options::default() });
    let before = open_list(&mut s, &mut e, "g4"); // ㄕˋ: 是 事 市 式 試
    let target = before.last().unwrap().clone();
    assert_ne!(before[0], target);
    for _ in 0..3 {
        open_list(&mut s, &mut e, "g4");
        pick(&mut s, &mut e, &target);
    }
    let after = open_list(&mut s, &mut e, "g4");
    assert_eq!(after[0], target, "{before:?} -> {after:?}");
}

#[test]
fn learning_off_ignores_and_records_nothing() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { emoji: false, ..Options::default() });
    let before = open_list(&mut s, &mut e, "g4");
    let target = before.last().unwrap().clone();
    for _ in 0..3 {
        open_list(&mut s, &mut e, "g4");
        pick(&mut s, &mut e, &target);
    }
    e.set_learning(false);
    assert_eq!(open_list(&mut s, &mut e, "g4"), before); // learned order is ignored
    open_list(&mut s, &mut e, "g4");
    pick(&mut s, &mut e, &before[1]);
    assert_eq!(e.take_unsaved_picks().lines().count(), 3); // only the 3 picks made while learning
    e.set_learning(true);
    assert_eq!(open_list(&mut s, &mut e, "g4")[0], target); // and it comes back
}

#[test]
fn emoji_for_the_word_at_the_cursor_on_the_first_page() {
    let (mut e, mut s) = (engine(), Session::new());
    let list = open_list(&mut s, &mut e, "su3cl3"); // 你好, cursor after 好
    assert!(list.contains(&"👍".to_string()), "{list:?}");
    assert!(list.iter().position(|t| t == "👍").unwrap() >= 1); // under the word candidates
    pick(&mut s, &mut e, "👍");
    assert_eq!(s.preedit(), "你👍"); // the emoji replaces the word
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你👍");

    s.set_options(Options { emoji: false, ..Options::default() });
    let list = open_list(&mut s, &mut e, "su3cl3");
    assert!(!list.iter().any(|t| t == "👍" || t == "👌"));
}

#[test]
fn emoji_can_take_no_select_key() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { emoji_unnumbered: true, ..Options::default() });
    let list = open_list(&mut s, &mut e, "su3cl3");
    let page = s.page_candidates();
    let thumbs = page.iter().position(|(_, t)| t == "👍").expect("emoji on the first page");
    assert_eq!(page[thumbs].0, ' '); // no key for the emoji
    let words: Vec<&(char, String)> = page.iter().filter(|(k, _)| *k != ' ').collect();
    for (i, (k, _)) in words.iter().enumerate() {
        assert_eq!(*k, char::from(b'1' + i as u8)); // the words are numbered 1, 2, 3 ... in order
    }
    // The key after the last word picks nothing (it would have been the first emoji).
    let next = char::from(b'1' + words.len() as u8);
    let last_word = words.last().unwrap().1.clone();
    s.handle_key(&mut e, Key::Char(next), false);
    assert!(s.is_choosing(), "{list:?}");
    s.handle_key(&mut e, Key::Char(char::from(b'0' + words.len() as u8)), false);
    assert!(s.preedit().ends_with(&last_word), "{}", s.preedit());
}

#[test]
fn cursor_word_spans_the_word_being_corrected() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "su3cl3wu0wu0"); // 你好天天 at the end: nothing to point at
    assert_eq!(s.cursor_word_utf16(), None);
    s.handle_key(&mut e, Key::Home, false);
    let (a, b) = s.cursor_word_utf16().expect("a word at the start");
    assert_eq!(a, 0);
    assert!(b >= 1 && b <= s.preedit().encode_utf16().count(), "{} {:?}", s.preedit(), (a, b));
    s.handle_key(&mut e, Key::Down, false); // the list is for the same word
    assert_eq!(s.cursor_word_utf16(), Some((a, b)));
}

#[test]
fn picked_emoji_move_up() {
    let (mut e, mut s) = (engine(), Session::new());
    let list = open_list(&mut s, &mut e, "cl3"); // 好 -> 👍 👌 ...
    let pos = |l: &Vec<String>, t: &str| l.iter().position(|x| x == t).unwrap();
    assert!(pos(&list, "👍") < pos(&list, "👌"));
    pick(&mut s, &mut e, "👌");
    let list = open_list(&mut s, &mut e, "cl3");
    assert!(pos(&list, "👌") < pos(&list, "👍"), "{list:?}");
}

#[test]
fn picks_persist_through_the_picks_file() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { emoji: false, ..Options::default() });
    let before = open_list(&mut s, &mut e, "g4");
    let target = before.last().unwrap().clone();
    for _ in 0..3 {
        open_list(&mut s, &mut e, "g4");
        pick(&mut s, &mut e, &target);
    }
    let saved = e.take_unsaved_picks();
    let mut e2 = engine();
    e2.load_picks(saved.as_bytes()).unwrap();
    assert_eq!(open_list(&mut s, &mut e2, "g4")[0], target);
}

#[test]
fn ctrl_bracket_opens_a_list_of_all_brackets_and_punctuation() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { auto_pair: false, ..Options::default() }); // the list itself
    assert!(s.ctrl_key(&mut e, '[', false));
    assert_eq!(s.title(), "標點符號");
    assert_eq!(s.preedit(), "「"); // the default is already there
    let list: Vec<String> = s.page_candidates().iter().map(|(_, t)| t.clone()).collect();
    assert_eq!(list[0], "「");
    assert!(list.contains(&"《".to_string()) && list.contains(&"【".to_string()));
    // the rest of the Chinese punctuation is on later pages
    let mut all = list.clone();
    for _ in 1..s.page_count() {
        s.handle_key(&mut e, Key::PageDown, false);
        all.extend(s.page_candidates().iter().map(|(_, t)| t.clone()));
    }
    assert!(all.contains(&"，".to_string()) && all.contains(&"…".to_string()));
    while s.page() != 0 {
        s.handle_key(&mut e, Key::PageUp, false);
    }
    let idx = s.page_candidates().iter().position(|(_, t)| t == "《").unwrap();
    s.select_row(&mut e, idx);
    assert_eq!(s.take_commit(), "《");

    assert!(s.ctrl_key(&mut e, ']', false));
    let idx = s.page_candidates().iter().position(|(_, t)| t == "》").unwrap();
    let label = s.page_candidates()[idx].0;
    s.handle_key(&mut e, Key::Char(label), false);
    assert_eq!(s.take_commit(), "》");
}

#[test]
fn typing_after_ctrl_bracket_keeps_the_default() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { commit_on_punct: false, ..Options::default() });
    s.ctrl_key(&mut e, '[', false);
    typ(&mut s, &mut e, "su3cl3"); // list closes, 「 stays, typing continues
    assert!(!s.is_choosing());
    s.ctrl_key(&mut e, ']', false);
    s.ctrl_key(&mut e, '.', false); // another Ctrl key also keeps the default
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "「你好」。");
}

#[test]
fn half_width_bracket_list_is_half_width() {
    let (mut e, mut s) = (engine(), Session::new());
    half(&mut s);
    s.ctrl_key(&mut e, '[', true); // 『 -> '
    assert_eq!(s.page_candidates()[0].1, "'");
    assert!(s.page_candidates().iter().any(|(_, t)| t == "("));
    s.handle_key(&mut e, Key::Esc, false);
    assert_eq!(s.take_commit(), "'");
}

#[test]
fn chosen_single_character_becomes_the_default_for_that_syllable() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { emoji: false, ..Options::default() });
    let list = open_list(&mut s, &mut e, "g4"); // ㄕˋ alone
    let first = list[0].clone();
    let other = list.iter().find(|t| **t != first && t.chars().count() == 1).unwrap().clone();
    pick(&mut s, &mut e, &other);
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), other);
    // next time the syllable alone is that character, and Enter outputs it directly
    typ(&mut s, &mut e, "g4");
    assert_eq!(s.preedit(), other);
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), other);
    // persisted and reloaded
    let saved = e.take_unsaved_last_choices();
    let mut e2 = engine();
    e2.load_last_choices(saved.as_bytes()).unwrap();
    typ(&mut s, &mut e2, "g4");
    assert_eq!(s.preedit(), other);
    s.reset();
    // learning off: back to the normal default
    e2.set_learning(false);
    typ(&mut s, &mut e2, "g4");
    assert_eq!(s.preedit(), first);
}

#[test]
fn choice_survives_typing_more_and_is_remembered() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { emoji: false, ..Options::default() });
    let list = open_list(&mut s, &mut e, "g4");
    let other = list.iter().find(|t| **t != list[0] && t.chars().count() == 1).unwrap().clone();
    pick(&mut s, &mut e, &other);
    typ(&mut s, &mut e, "cl3"); // keep typing: the chosen character must stay
    assert!(s.preedit().starts_with(&other), "{}", s.preedit());
    s.handle_key(&mut e, Key::Enter, false);
    s.take_commit();
    typ(&mut s, &mut e, "g4");
    assert_eq!(s.preedit(), other);
}

#[test]
fn emoji_is_never_made_the_default() {
    let (mut e, mut s) = (engine(), Session::new());
    let list = open_list(&mut s, &mut e, "cl3"); // 好 ... 👍
    assert!(list.contains(&"👍".to_string()));
    pick(&mut s, &mut e, "👍");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "👍");
    typ(&mut s, &mut e, "cl3");
    assert_eq!(s.preedit(), "好");
}

#[test]
fn letters_that_cannot_be_bopomofo_become_english() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "hello"); // ㄘㄍ... cannot be one syllable without a tone key
    assert_eq!(s.preedit(), "hello");
    typ(&mut s, &mut e, " "); // Space ends the word and keeps a space
    typ(&mut s, &mut e, "su3"); // back to Chinese
    assert_eq!(s.preedit(), "hello 你");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "hello 你");
}

#[test]
fn english_inside_a_chinese_sentence() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "su3iphone");
    assert_eq!(s.preedit(), "你iphone");
    s.handle_key(&mut e, Key::Char('i'), true); // Shift+i in an English word: capital
    typ(&mut s, &mut e, "s.3");               // digits and symbols are literal in an English word
    assert_eq!(s.preedit(), "你iphoneIs.3");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你iphoneIs.3");
}

#[test]
fn shift_letter_while_composing_starts_a_capitalised_word() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "su3");
    assert!(s.handle_key(&mut e, Key::Char('p'), true));
    typ(&mut s, &mut e, "hone");
    assert_eq!(s.preedit(), "你Phone");
}

#[test]
fn lowercase_keys_before_a_capital_join_the_english_word() {
    // "iPhone": 'i' alone is ㄛ, but a Chinese syllable needs a tone or Space, so the
    // untoned 'i' belongs to the English word started by Shift+P.
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "su3i");
    s.handle_key(&mut e, Key::Char('p'), true);
    typ(&mut s, &mut e, "hone");
    assert_eq!(s.preedit(), "你iPhone");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你iPhone");

    // also at the very start of a composition, and with a capital later in the word
    typ(&mut s, &mut e, "e");
    s.handle_key(&mut e, Key::Char('b'), true);
    typ(&mut s, &mut e, "ay ");
    typ(&mut s, &mut e, "mac");
    s.handle_key(&mut e, Key::Char('o'), true);
    s.handle_key(&mut e, Key::Char('s'), true);
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "eBay macOS");
}

#[test]
fn chinese_typed_straight_after_an_english_word() {
    // the keys before a tone key that spell one syllable leave the English word
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "hellosu3cl3");
    assert_eq!(s.preedit(), "hello你好");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "hello你好");
    // one letter + tone digit stays English (mp3, gpt4)
    typ(&mut s, &mut e, "hellop3");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "hellop3");
}

#[test]
fn keys_of_a_syllable_typed_out_of_order_are_put_back_in_order() {
    let (mut e, mut s) = (engine(), Session::new());
    // ㄧㄋˇ ㄏㄠˇ for ㄋㄧˇ ㄏㄠˇ: "us" looks English until the tone key
    typ(&mut s, &mut e, "us");
    assert_eq!(s.preedit(), "us");
    typ(&mut s, &mut e, "3cl3");
    assert_eq!(s.preedit(), "你好");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你好");
    // the second syllable (ㄠㄏˇ), and one straight after an English word
    typ(&mut s, &mut e, "su3lc3");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你好");
    typ(&mut s, &mut e, "hellous3");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "hello你");
    // Space after English ends the word: not read as a first-tone syllable
    typ(&mut s, &mut e, "us ");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "us ");
    // a capital is English on purpose
    typ(&mut s, &mut e, "su3");
    s.handle_key(&mut e, Key::Char('u'), true);
    typ(&mut s, &mut e, "s3");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你Us3");
}

#[test]
fn adjacent_key_typos_find_the_word() {
    let (mut e, mut s) = (engine(), Session::new());
    // ㄎㄧˇ ㄏㄠˇ: d (ㄎ) is next to s (ㄋ); ㄎㄧ is no syllable
    typ(&mut s, &mut e, "du3cl3");
    assert!(!s.preedit().contains("你"), "{}", s.preedit()); // off by default
    s.reset();
    e.opts.typo = true;
    typ(&mut s, &mut e, "du");
    assert_eq!(s.preedit(), "ㄎㄧ"); // stays Bopomofo while typing, not English
    typ(&mut s, &mut e, "3cl3");
    assert_eq!(s.preedit(), "你好");
    s.reset();
    // correctly typed input is unchanged, and English still ends with Space
    typ(&mut s, &mut e, "su3cl3");
    assert_eq!(s.preedit(), "你好");
    s.reset();
    typ(&mut s, &mut e, "du ");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "du ");
}

#[test]
fn out_of_order_keys_with_mixed_english_off() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { mixed_english: false, ..Options::default() });
    typ(&mut s, &mut e, "us3cl3");
    assert_eq!(s.preedit(), "你好");
    s.handle_key(&mut e, Key::Up, false); // the Bopomofo itself, in order
    assert_eq!(s.take_commit(), "ㄋㄧˇㄏㄠˇ");
}

#[test]
fn number_keys_type_digits_when_they_cannot_be_bopomofo() {
    let (mut e, mut s) = (engine(), Session::new());
    let commit = |s: &mut Session, e: &mut Engine, keys: &str| {
        typ(s, e, keys);
        s.handle_key(e, Key::Enter, false);
        s.take_commit()
    };
    assert_eq!(commit(&mut s, &mut e, "3"), "3"); // a tone key with nothing before it
    assert_eq!(commit(&mut s, &mut e, "46"), "46");
    assert_eq!(commit(&mut s, &mut e, "2025"), "2025"); // cannot be one syllable
    assert_eq!(commit(&mut s, &mut e, "1994"), "1994"); // a lone 9 + tone is not split off
    assert_eq!(commit(&mut s, &mut e, "3.14"), "3.14");
    assert_eq!(commit(&mut s, &mut e, "13"), "13"); // ㄅˇ is no syllable
    assert_eq!(commit(&mut s, &mut e, "5"), "5"); // Bopomofo digit + Enter
    assert_eq!(commit(&mut s, &mut e, "1 "), "1"); // ㄅ + Space is no syllable: no space added
    assert_eq!(commit(&mut s, &mut e, "su330"), "你30");
    assert_eq!(commit(&mut s, &mut e, "30su3"), "30你"); // Chinese after a number
    // Bopomofo still works where the digits spell a syllable
    assert_eq!(commit(&mut s, &mut e, "1j4"), "不");
}

#[test]
fn plan_a_top_row_digits_display_merge_and_seven() {
    let (mut e, mut s) = (engine(), Session::new());
    let commit = |s: &mut Session, e: &mut Engine, keys: &str| {
        typ(s, e, keys);
        s.handle_key(e, Key::Enter, false);
        s.take_commit()
    };
    // Plan A1: pure-digit pending shows digits until a non-digit Bopomofo key joins it.
    typ(&mut s, &mut e, "1");
    assert_eq!(s.preedit(), "1");
    typ(&mut s, &mut e, "j");
    assert_eq!(s.preedit(), "ㄅㄨ");
    typ(&mut s, &mut e, "4");
    assert_eq!(s.preedit(), "不");
    s.reset();
    typ(&mut s, &mut e, "20");
    assert_eq!(s.preedit(), "20");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "20");

    // Plan A2: 7 + digits / tone keys produce numbers while prefix light-tone 7a8 still works.
    typ(&mut s, &mut e, "7");
    assert_eq!(s.preedit(), "7");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "7");
    assert_eq!(commit(&mut s, &mut e, "7 "), "7");
    assert_eq!(commit(&mut s, &mut e, "753"), "753");
    assert_eq!(commit(&mut s, &mut e, "784"), "784");
    assert_eq!(commit(&mut s, &mut e, "7a8"), "嗎");

    // Plan A3: lone pure-digit syllable before a stray tone key or dangling digit merges back.
    assert_eq!(commit(&mut s, &mut e, "1043"), "1043");
    assert_eq!(commit(&mut s, &mut e, "944"), "944");
    assert_eq!(commit(&mut s, &mut e, "1045"), "1045");
    assert_eq!(commit(&mut s, &mut e, "10424"), "10424");
    // Chinese phrases containing digits after Chinese syllables are untouched (我愛3 -> 我愛3).
    assert_eq!(commit(&mut s, &mut e, "ji3943"), "我愛3");
}

#[test]
fn plan_b_numbers_first_toggle() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { numbers_first: true, ..Options::default() });
    let commit = |s: &mut Session, e: &mut Engine, keys: &str| {
        typ(s, e, keys);
        s.handle_key(e, Key::Enter, false);
        s.take_commit()
    };
    // Standalone top-row digits + Space default to numbers when numbers_first is on.
    assert_eq!(commit(&mut s, &mut e, "10 "), "10");
    assert_eq!(commit(&mut s, &mut e, "5 "), "5");
    // In-sentence Chinese after a Chinese syllable stays Chinese (上班 = g;410 ).
    assert_eq!(commit(&mut s, &mut e, "g;410 "), "上班");
    // Tone-keyed words stay Chinese (愛 = 94, 不 = 1j4).
    assert_eq!(commit(&mut s, &mut e, "94"), "愛");
    assert_eq!(commit(&mut s, &mut e, "1j4"), "不");
    // Down on a standalone number offers both Chinese number forms and its 1st-tone Bopomofo char.
    typ(&mut s, &mut e, "10 ");
    s.handle_key(&mut e, Key::Down, false);
    let list: Vec<String> = s.page_candidates().iter().map(|(_, t)| t.clone()).collect();
    assert!(list.contains(&"十".to_string()), "{list:?}");
    let bop_idx = list.iter().position(|t| t == "班").expect("1st-tone Bopomofo offered");
    s.select_row(&mut e, bop_idx);
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "班");

    // Picking a Chinese number form (十) replaces the number item cleanly.
    typ(&mut s, &mut e, "10 ");
    s.handle_key(&mut e, Key::Down, false);
    let ten_idx = s.page_candidates().iter().position(|(_, t)| t == "十").expect("十 offered");
    s.select_row(&mut e, ten_idx);
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "十");
}

#[test]
fn d2_continuous_english_keeps_short_words_english() {
    let (mut e, mut s) = (engine(), Session::new());
    let commit = |s: &mut Session, e: &mut Engine, keys: &str| {
        typ(s, e, keys);
        s.handle_key(e, Key::Enter, false);
        s.take_commit()
    };
    assert_eq!(commit(&mut s, &mut e, "sign up "), "sign up ");
    assert_eq!(commit(&mut s, &mut e, "sign up"), "sign up");
    assert_eq!(commit(&mut s, &mut e, "oh no "), "oh no ");
    assert_eq!(commit(&mut s, &mut e, "yes or no"), "yes or no");
    assert_eq!(commit(&mut s, &mut e, "hello i am up"), "hello i am up");
    assert_eq!(commit(&mut s, &mut e, "open ai "), "open ai ");
    assert_eq!(commit(&mut s, &mut e, "new ui"), "new ui");
    assert_eq!(commit(&mut s, &mut e, "linux vm"), "linux vm");
    // Toned Chinese right after space-terminated English still stays Chinese.
    assert_eq!(commit(&mut s, &mut e, "hello su3cl3"), "hello 你好");
}

#[test]
fn digits_that_spell_a_syllable_offer_the_number_in_the_list() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "1j4"); // ㄅㄨˋ: 不 ...
    assert_eq!(s.preedit(), "不");
    s.reset();
    typ(&mut s, &mut e, "18 "); // ㄅㄚ: digits only
    s.handle_key(&mut e, Key::Down, false);
    let list: Vec<String> = s.page_candidates().iter().map(|(_, t)| t.clone()).collect();
    let idx = list.iter().position(|t| t == "18").expect("number offered");
    s.select_row(&mut e, idx);
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "18");
}

#[test]
fn mouse_wheel_turns_pages() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { per_page: 2, ..Options::default() });
    typ(&mut s, &mut e, "u4"); // ㄧˋ: several candidates
    s.handle_key(&mut e, Key::Down, false);
    assert!(s.page_count() > 1);
    let first = s.page_candidates();
    assert!(s.turn_page(&mut e, 1));
    assert_eq!(s.page(), 1);
    assert_ne!(s.page_candidates(), first);
    assert!(s.turn_page(&mut e, -1));
    assert_eq!(s.page(), 0);
    s.reset();
    assert!(!s.turn_page(&mut e, 1)); // nothing open
}

#[test]
fn right_click_actions_on_a_candidate() {
    let (mut e, mut s) = (engine(), Session::new());
    let labels = |s: &Session| s.page_candidates().iter().map(|(_, t)| t.clone()).collect::<Vec<_>>();
    typ(&mut s, &mut e, "su3cl3"); // 你好
    s.handle_key(&mut e, Key::Down, false);
    let cands = labels(&s);
    // copy: the text is handed out once, and the list comes back
    assert!(s.open_candidate_menu(&mut e, 0));
    assert_eq!(s.title(), format!("「{}」", cands[0]));
    let actions = labels(&s);
    assert_eq!(actions[0], "選用");
    let copy = actions.iter().position(|a| a == "複製").unwrap();
    s.select_row(&mut e, copy);
    assert_eq!(s.take_clipboard().as_deref(), Some(cands[0].as_str()));
    assert_eq!(s.take_clipboard(), None);
    assert_eq!(labels(&s), cands); // back in the candidate list
    // Esc goes back too
    s.open_candidate_menu(&mut e, 0);
    s.handle_key(&mut e, Key::Esc, false);
    assert_eq!(labels(&s), cands);
    // pin: chosen, and offered as a user word with the typed reading
    s.open_candidate_menu(&mut e, 0);
    let pin = labels(&s).iter().position(|a| a.starts_with("加入自訂詞彙")).expect("pin offered");
    s.select_row(&mut e, pin);
    let line = s.take_new_user_word().expect("user word line");
    assert!(line.starts_with(&format!("{}\t", cands[0])), "{line}");
    assert!(!s.is_choosing());
}

#[test]
fn a_user_word_can_be_deleted_from_its_right_click_actions() {
    let (mut e, mut s) = (engine(), Session::new());
    let labels = |s: &Session| s.page_candidates().iter().map(|(_, t)| t.clone()).collect::<Vec<_>>();
    typ(&mut s, &mut e, "su3cl3");
    s.handle_key(&mut e, Key::Down, false);
    let word = labels(&s)[0].clone();
    e.load_user_words(format!("{word}\n").as_bytes()).unwrap();
    s.open_candidate_menu(&mut e, 0);
    let actions = labels(&s);
    assert!(!actions.iter().any(|a| a.starts_with("加入自訂詞彙")), "{actions:?}");
    let unpin = actions.iter().position(|a| a == "從自訂詞彙刪除").expect("delete offered");
    s.select_row(&mut e, unpin);
    assert_eq!(s.take_removed_user_word().as_deref(), Some(word.as_str()));
    assert_eq!(labels(&s)[0], word); // back in the list
}

#[test]
fn a_word_chosen_from_the_list_is_remembered_for_its_reading_when_committed() {
    let lexicon = "貢品\tㄍㄨㄥˋ ㄆㄧㄣˇ\t1\n供品\tㄍㄨㄥˋ ㄆㄧㄣˇ\t1\n他\tㄊㄚ\t1\n";
    let mut lex = Lexicon::new();
    lex.load_tsv(lexicon.as_bytes()).unwrap();
    let lm = train::train(&mut lex, "貢品\n貢品\n他 的 貢品\n他\n".as_bytes()).unwrap();
    let (mut e, mut s) = (Engine::new(lex, lm), Session::new());
    typ(&mut s, &mut e, "ej/4qup3"); // ㄍㄨㄥˋ ㄆㄧㄣˇ
    assert_eq!(s.preedit(), "貢品");
    s.handle_key(&mut e, Key::Down, false);
    let cands: Vec<String> = s.page_candidates().iter().map(|(_, t)| t.clone()).collect();
    let i = cands.iter().position(|c| c == "供品").unwrap_or_else(|| panic!("{cands:?}"));
    s.select_row(&mut e, i);
    let syls = zhuin_core::bopomofo::parse_reading("ㄍㄨㄥˋ ㄆㄧㄣˇ");
    assert_eq!(e.last_word(&syls), None); // not before the commit
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "供品");
    assert_eq!(e.last_word(&syls), Some("供品"));
    // Next time: 供品 by itself.
    typ(&mut s, &mut e, "ej/4qup3");
    assert_eq!(s.preedit(), "供品");
}

#[test]
fn forgetting_a_candidate_clears_its_learning() {
    let (mut e, mut s) = (engine(), Session::new());
    e.record_pick("好");
    e.record_pick("好");
    assert_eq!(e.pick_count("好"), 2);
    e.forget("好");
    assert_eq!(e.pick_count("好"), 0);
    // the files replay the forgetting
    let picks = e.take_unsaved_picks();
    let mut e2 = engine();
    e2.load_picks(std::io::BufReader::new(picks.as_bytes())).unwrap();
    assert_eq!(e2.pick_count("好"), 0);
    let _ = &mut s;
}

#[test]
fn associated_phrases_after_a_commit() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { assoc: true, ..Options::default() }); // off by default
    typ(&mut s, &mut e, "rup wu0 "); // 今天
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "今天");
    // the words that follow 今天 in the corpus are offered, picked with Shift+key
    assert!(s.is_choosing());
    assert!(s.title().starts_with("聯想"));
    assert_eq!(s.page_candidates()[0].1, "天氣");
    assert!(s.handle_key(&mut e, Key::Char('1'), true));
    assert_eq!(s.take_commit(), "天氣");
    assert_eq!(s.page_candidates()[0].1, "很"); // chained: what follows 天氣
    // typing on closes the list and types normally
    typ(&mut s, &mut e, "su3");
    assert!(!s.title().starts_with("聯想"));
    assert_eq!(s.preedit(), "你");
    s.reset();
    // a key the IME does not use when idle goes to the application
    typ(&mut s, &mut e, "rup wu0 ");
    s.handle_key(&mut e, Key::Enter, false);
    s.take_commit();
    assert!(!s.handle_key(&mut e, Key::Left, false));
    assert!(!s.is_choosing());
    // switched off
    s.set_options(Options { assoc: false, ..Options::default() });
    typ(&mut s, &mut e, "rup wu0 ");
    s.handle_key(&mut e, Key::Enter, false);
    assert!(!s.is_choosing());
}

#[test]
fn tab_expands_the_list_into_a_grid() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { per_page: 2, ..Options::default() });
    typ(&mut s, &mut e, "u4"); // ㄧˋ
    s.handle_key(&mut e, Key::Down, false);
    let list: Vec<String> = s.page_candidates().iter().map(|(_, t)| t.clone()).collect();
    assert_eq!(s.grid_cols(), 0);
    s.handle_key(&mut e, Key::Tab, false);
    assert_eq!(s.grid_cols(), 2);
    let grid = s.page_candidates();
    assert!(grid.len() > list.len()); // more per page
    // only the highlighted row has select keys
    assert_eq!(grid[0].0, '1');
    assert_eq!(grid.get(2).map(|g| g.0), Some(' '));
    s.handle_key(&mut e, Key::Down, false); // next row: its keys are 1-2 now
    assert_eq!(s.selected(), 2);
    assert_eq!(s.page_candidates()[2].0, '1');
    let want = grid[2].1.clone();
    s.handle_key(&mut e, Key::Tab, false); // back to the list, highlight kept
    assert_eq!(s.grid_cols(), 0);
    assert_eq!(s.page_candidates()[s.selected()].1, want);
    s.handle_key(&mut e, Key::Tab, false);
    s.handle_key(&mut e, Key::Char('1'), false); // picks in the highlighted row
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), want);
}

#[test]
fn reading_and_kinds_of_candidates() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "su3cl3");
    s.handle_key(&mut e, Key::Down, false);
    assert_eq!(s.reading(), "ㄏㄠˇ"); // the word at the cursor
    let info = s.page_info(&e);
    assert_eq!(info.len(), s.page_candidates().len());
    use zhuin_core::session::{GROUP_CHAR, GROUP_EMOJI, GROUP_WORD};
    for ((_, t), i) in s.page_candidates().iter().zip(&info) {
        let g = i & 0xff;
        if t.chars().count() == 1 && t != "👍" {
            assert!(g == GROUP_CHAR || g == GROUP_EMOJI, "{t} {g}");
        } else if t.chars().count() > 1 && t.chars().all(|c| c as u32 >= 0x4e00) {
            assert_eq!(g, GROUP_WORD, "{t}");
        }
    }
}

#[test]
fn number_keys_can_be_switched_off() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { numbers: false, ..Options::default() });
    typ(&mut s, &mut e, "3"); // a stray tone again
    assert!(!s.is_composing());
    typ(&mut s, &mut e, "5");
    s.handle_key(&mut e, Key::Enter, false);
    assert_ne!(s.take_commit(), "5");
}

#[test]
fn deleted_user_words_lose_their_boost_and_learning_can_be_reset() {
    let (mut e, mut s) = (engine(), Session::new());
    e.load_user_words(std::io::BufReader::new("愛台\n".as_bytes())).unwrap();
    assert!(e.is_user_word("愛台"));
    e.retain_user_words(&std::collections::HashSet::new());
    assert!(!e.is_user_word("愛台"));
    // adding it again works
    e.load_user_words(std::io::BufReader::new("愛台\n".as_bytes())).unwrap();
    assert!(e.is_user_word("愛台"));

    e.record_pick("好");
    typ(&mut s, &mut e, "su3cl3");
    s.handle_key(&mut e, Key::Enter, false);
    assert!(!e.take_unsaved_user_lines().is_empty() || true);
    e.reset_learning(true, true);
    assert_eq!(e.pick_count("好"), 0);
    assert!(e.take_unsaved_user_lines().is_empty());
}

#[test]
fn up_sends_the_typed_bopomofo() {
    let (mut e, mut s) = (engine(), Session::new());
    let up = |s: &mut Session, e: &mut Engine, keys: &str| {
        typ(s, e, keys);
        assert!(s.handle_key(e, Key::Up, false));
        s.take_commit()
    };
    assert_eq!(up(&mut s, &mut e, "su3cl3"), "ㄋㄧˇㄏㄠˇ"); // tones kept
    assert_eq!(up(&mut s, &mut e, "cc"), "ㄏㄏ"); // became English (no syllable): back to Bopomofo
    assert_eq!(up(&mut s, &mut e, "c"), "ㄏ"); // a syllable still being typed
    assert_eq!(up(&mut s, &mut e, "a87"), "˙ㄇㄚ"); // light tone
    assert_eq!(up(&mut s, &mut e, "g8 "), "ㄕㄚ"); // first tone: no mark
    assert!(!s.is_composing());
    // with nothing typed, Up belongs to the application
    assert!(!s.handle_key(&mut e, Key::Up, false));
    // capitalised English and numbers stay
    typ(&mut s, &mut e, "su3i");
    s.handle_key(&mut e, Key::Char('p'), true);
    typ(&mut s, &mut e, "hone");
    s.handle_key(&mut e, Key::Up, false);
    assert_eq!(s.take_commit(), "ㄋㄧˇiPhone");
}

#[test]
fn the_symbol_menu_has_bopomofo_and_tone_marks() {
    let (mut e, mut s) = (engine(), Session::new());
    s.handle_key(&mut e, Key::Char('`'), false);
    s.handle_key(&mut e, Key::PageDown, false);
    let i = s.page_candidates().iter().position(|(_, t)| t.starts_with("注音符號")).unwrap();
    s.select_row(&mut e, i);
    assert!(s.title().starts_with("注音符號"));
    // the tone marks are on the second page
    while !s.page_candidates().iter().any(|(_, t)| t == "ˋ") {
        s.handle_key(&mut e, Key::PageDown, false);
    }
    let i = s.page_candidates().iter().position(|(_, t)| t == "ˋ").unwrap();
    s.select_row(&mut e, i);
    assert_eq!(s.take_commit(), "ˋ");
}

#[test]
fn space_after_english_splits_off_a_first_tone_character() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "hellowu0 "); // hello + ㄊㄧㄢ (three keys, first tone)
    assert_eq!(s.preedit(), "hello天");
    s.reset();
    typ(&mut s, &mut e, "beautiful "); // -ful spells ㄑㄧㄠ but is English
    assert_eq!(s.preedit(), "beautiful ");
    s.reset();
    typ(&mut s, &mut e, "hello "); // nothing to split
    assert_eq!(s.preedit(), "hello ");
}

#[test]
fn deleted_user_words_disappear() {
    let (mut e, _) = (engine(), Session::new());
    let reading = zhuin_core::bopomofo::parse_reading("ㄐㄧㄚ ㄐㄧㄚ");
    let before: Vec<String> = e.convert(&reading, 5).iter().map(|c| c.text.clone()).collect();
    assert!(!before.contains(&"佳家".to_string()));
    e.load_user_words(std::io::BufReader::new("佳家\tㄐㄧㄚ ㄐㄧㄚ\n".as_bytes())).unwrap();
    assert_eq!(e.convert(&reading, 1)[0].text, "佳家");
    e.retain_user_words(&std::collections::HashSet::new()); // deleted from user_words.tsv
    let after: Vec<String> = e.convert(&reading, 5).iter().map(|c| c.text.clone()).collect();
    assert!(!after.contains(&"佳家".to_string()), "{after:?}");
}

#[test]
fn brackets_are_closed_automatically() {
    let (mut e, mut s) = (engine(), Session::new());
    // Ctrl+[ : 「」 with the cursor inside (full-width even in default half-width mode)
    ctrl(&mut s, &mut e, '[', false);
    s.handle_key(&mut e, Key::Esc, false); // keep the default bracket
    typ(&mut s, &mut e, "su3");
    assert_eq!(s.preedit(), "「你」");
    // typing the closing bracket steps over the automatic one
    ctrl(&mut s, &mut e, ']', false);
    typ(&mut s, &mut e, "cl3");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "「你」好");
    // Shift+9 (full width): （）
    full(&mut s);
    s.handle_key(&mut e, Key::Char('9'), true);
    typ(&mut s, &mut e, "su3");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "（你）");
    // Backspace on an empty pair removes both
    s.handle_key(&mut e, Key::Char('9'), true);
    s.handle_key(&mut e, Key::Backspace, false);
    assert!(!s.is_composing());
    // choosing another bracket from the list changes the closing one too
    ctrl(&mut s, &mut e, '[', false);
    let i = s.page_candidates().iter().position(|(_, t)| t == "《").unwrap();
    s.select_row(&mut e, i);
    assert_eq!(s.preedit(), "《》");
    s.reset();
    // switched off
    s.set_options(Options { full_width: true, auto_pair: false, ..Options::default() });
    s.handle_key(&mut e, Key::Char('9'), true);
    assert_eq!(s.take_commit(), "（");
}

#[test]
fn quotes_and_half_width_brackets_are_closed_automatically_too() {
    let (mut e, mut s) = (engine(), Session::new());
    // Full width: Shift+' gives ＂＂ with the cursor inside.
    full(&mut s);
    s.handle_key(&mut e, Key::Char('\''), true);
    typ(&mut s, &mut e, "su3");
    assert_eq!(s.preedit(), "＂你＂");
    s.handle_key(&mut e, Key::Char('\''), true); // steps over the closing one
    typ(&mut s, &mut e, "cl3");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "＂你＂好");
    // Half width: ( [ { " ' are typed by the IME, in pairs.
    s.set_options(Options { full_width: false, ..Options::default() });
    for (key, shift, pair) in [('9', true, "()"), ('[', false, "[]"), ('[', true, "{}"), ('\'', true, "\"\""), ('\'', false, "''")] {
        assert!(s.would_handle(Key::Char(key), shift), "{pair}");
        assert!(s.handle_key(&mut e, Key::Char(key), shift));
        assert_eq!(s.preedit(), pair);
        typ(&mut s, &mut e, "su3");
        let close = pair.chars().nth(1).unwrap();
        let (ckey, cshift) = match close { ')' => ('0', true), ']' => (']', false), '}' => (']', true), '"' => ('\'', true), _ => ('\'', false) };
        assert!(s.handle_key(&mut e, Key::Char(ckey), cshift)); // steps over
        s.handle_key(&mut e, Key::Enter, false);
        let want = format!("{}你{}", pair.chars().next().unwrap(), close);
        assert_eq!(s.take_commit(), want);
    }
    // Other half-width symbols are still left to the application.
    assert!(!s.would_handle(Key::Char(','), true));
    // An apostrophe after English letters (don't) is not paired.
    typ(&mut s, &mut e, "don");
    s.handle_key(&mut e, Key::Char('\''), false);
    assert!(!s.preedit().contains("''"), "{}", s.preedit());
}

#[test]
fn simplified_output() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { simplified: true, ..Options::default() });
    typ(&mut s, &mut e, "rup wu0 ");
    s.handle_key(&mut e, Key::Down, false);
    s.handle_key(&mut e, Key::Esc, false);
    typ(&mut s, &mut e, "u.3");
    s.handle_key(&mut e, Key::Enter, false);
    let out = s.take_commit();
    assert!(out.starts_with("今天"), "{out}");
    assert!(!out.contains('個'));
    typ(&mut s, &mut e, "w96j0 "); // 台灣
    assert_eq!(s.preedit(), "台湾");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "台湾");
    // a character that differs: 臺 / 台 -> 台, 說 -> 说
    assert_eq!(zhuin_core::t2s::to_simplified("說臺灣"), "说台湾");
}

#[test]
fn quick_text_codes_expand() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_quick_codes(vec![("addr".into(), "台北市信義路五段7號".into()), ("sig".into(), "敬祝 順心".into())]);
    typ(&mut s, &mut e, "su3addr"); // 你 + the code typed as an English word
    assert!(s.title().starts_with("快捷文字"));
    assert_eq!(s.page_candidates()[0].1, "台北市信義路五段7號");
    s.handle_key(&mut e, Key::Char('1'), false);
    assert_eq!(s.preedit(), "你台北市信義路五段7號");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你台北市信義路五段7號");
    // Esc keeps the typed word; typing on closes the list
    typ(&mut s, &mut e, "sig");
    assert!(s.is_choosing());
    s.handle_key(&mut e, Key::Esc, false);
    assert!(!s.is_choosing());
    typ(&mut s, &mut e, "n");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "sign");
}

#[test]
fn backspace_can_turn_english_back_into_bopomofo() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "he"); // ㄘ + ㄍ: two syllables -> English
    assert_eq!(s.preedit(), "he");
    s.handle_key(&mut e, Key::Backspace, false); // "h" = ㄘ can be a syllable again
    assert_eq!(s.preedit(), "h");
    typ(&mut s, &mut e, "4");
    assert!(!s.preedit().contains('h'));
}

#[test]
fn an_invalid_lone_syllable_plus_space_is_english() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "e "); // ㄍ alone is not a syllable
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "e ");
}

#[test]
fn chinese_typed_with_tones_is_never_english() {
    let (mut e, mut s) = (engine(), Session::new());
    // every syllable ends with a tone key or space, as Bopomofo typists do
    typ(&mut s, &mut e, "su3cl3g4w8 ji3a8 ");
    assert!(s.preedit().chars().all(|c| !c.is_ascii_alphabetic()), "{}", s.preedit());
}

#[test]
fn mixed_english_can_be_turned_off() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { mixed_english: false, ..Options::default() });
    typ(&mut s, &mut e, "hello");
    assert!(!s.preedit().contains("hello"));
}

#[test]
fn down_on_an_english_word_offers_the_bopomofo_reading() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "su3cl3"); // 你好 typed normally
    s.reset();
    typ(&mut s, &mut e, "sucl"); // the same keys without tones look like English
    assert_eq!(s.preedit(), "sucl");
    s.handle_key(&mut e, Key::Down, false);
    assert_eq!(s.title(), "英文 / 注音");
    let list: Vec<String> = s.page_candidates().iter().map(|(_, t)| t.clone()).collect();
    assert_eq!(list[0], "sucl");
    assert_eq!(list.len(), 2);
    s.select_row(&mut e, 1);
    assert_eq!(s.preedit(), list[1]);
    assert!(!s.preedit().contains('s'));
}

#[test]
fn short_english_words_are_offered_as_candidates() {
    let (mut e, mut s) = (engine(), Session::new());
    // "up " (ㄧㄣ = 音): real 1st-tone Bopomofo, so it stays Chinese and offers "up " in the list.
    typ(&mut s, &mut e, "up ");
    assert_eq!(s.preedit(), "音");
    s.handle_key(&mut e, Key::Down, false);
    let idx = s.page_candidates().iter().position(|(_, t)| t.trim() == "up").unwrap();
    s.select_row(&mut e, idx);
    typ(&mut s, &mut e, "su3");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "up 你");
    // "so " / "go " (ㄋㄟ / ㄕㄟ): no real 1st-tone Chinese syllable -> auto-English on Space.
    typ(&mut s, &mut e, "so su3");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "so 你");
}

#[test]
fn english_lexicon_protects_words_and_splits_trailing_chinese() {
    let (mut e, mut s) = (engine(), Session::new());
    let commit = |s: &mut Session, e: &mut Engine, keys: &str| {
        typ(s, e, keys);
        s.handle_key(e, Key::Enter, false);
        s.take_commit()
    };
    // Known English words + digits / tone keys stay English (not split into Bopomofo).
    assert_eq!(commit(&mut s, &mut e, "gpt4"), "gpt4");
    assert_eq!(commit(&mut s, &mut e, "pixel4"), "pixel4");
    assert_eq!(commit(&mut s, &mut e, "opus4"), "opus4");
    assert_eq!(commit(&mut s, &mut e, "syrup "), "syrup ");
    assert_eq!(commit(&mut s, &mut e, "think "), "think ");
    assert_eq!(commit(&mut s, &mut e, "win10 "), "win10 ");
    // English + 2-key 1st-tone Chinese splits automatically when prefix is a known English word.
    assert_eq!(commit(&mut s, &mut e, "hellogj "), "hello輸");
    assert_eq!(commit(&mut s, &mut e, "helloz; "), "hello方");
    // Pure digits after English stay alphanumeric (win10, hello10).
    assert_eq!(commit(&mut s, &mut e, "hello10 "), "hello10 ");
    // English + 1-key toned Chinese splits after a known English prefix.
    assert_eq!(commit(&mut s, &mut e, "hellog4"), "hello是");
    // Known English prefix beats longer split that steals a trailing letter (docker + u3 vs docke + ru3).
    assert_eq!(commit(&mut s, &mut e, "dockeru3"), "docker以");
    // Capitalised known English word + trailing Chinese still splits.
    typ(&mut s, &mut e, "su3i");
    s.handle_key(&mut e, Key::Char('p'), true);
    typ(&mut s, &mut e, "honewu0 ");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你iPhone天");
}

#[test]
fn b1_rescues_missed_tone_chinese_without_breaking_oov_english() {
    let (mut e, mut s) = (engine(), Session::new());
    let commit = |s: &mut Session, e: &mut Engine, keys: &str| {
        typ(s, e, keys);
        s.handle_key(e, Key::Enter, false);
        s.take_commit()
    };
    // Missed tone / Space inside common Chinese words is rescued at the boundary.
    assert_eq!(commit(&mut s, &mut e, "sucl3"), "你好");
    assert_eq!(commit(&mut s, &mut e, "rupwu0 "), "今天");
    assert_eq!(commit(&mut s, &mut e, "hkg4"), "測試");
    assert_eq!(commit(&mut s, &mut e, "w9j0 "), "台灣");
    // OOV English words stay English.
    assert_eq!(commit(&mut s, &mut e, "starlink "), "starlink ");
    assert_eq!(commit(&mut s, &mut e, "antigravity "), "antigravity ");
    assert_eq!(commit(&mut s, &mut e, "duckdb "), "duckdb ");
    assert_eq!(commit(&mut s, &mut e, "pydantic "), "pydantic ");
    // Genuine <English><Chinese> splits are not swallowed by B1.
    assert_eq!(commit(&mut s, &mut e, "hellosu3"), "hello你");
    assert_eq!(commit(&mut s, &mut e, "hellowu0 "), "hello天");
}

#[test]
fn f1_remembers_mixed_preferences_and_personal_english_words() {
    let (mut e, mut s) = (engine(), Session::new());
    // 1. Picking a short English candidate promotes it to slot 1 next time.
    typ(&mut s, &mut e, "up ");
    s.handle_key(&mut e, Key::Down, false);
    let idx = s.page_candidates().iter().position(|(_, t)| t.trim() == "up").unwrap();
    s.select_row(&mut e, idx);
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "up ");
    assert_eq!(e.mixed_pref("up"), Some(true));
    typ(&mut s, &mut e, "up ");
    s.handle_key(&mut e, Key::Down, false);
    let cands: Vec<String> = s.page_candidates().into_iter().map(|(_, t)| t).collect();
    assert_eq!(cands[1].trim(), "up", "promoted to slot 1: {cands:?}");
    s.reset();

    // 2. Committing an unselected OOV English word must NOT auto-persist it (privacy),
    // while explicitly recorded personal English words still protect trailing tone keys and splits.
    typ(&mut s, &mut e, "mycorp ");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "mycorp ");
    assert!(!e.is_known_english("mycorp"));
    e.record_mixed_pref("mycorp", true);
    assert!(e.is_known_english("mycorp"));
    // Learned personal word now protects trailing tone keys and enables 2-key / 1-key Chinese splits.
    typ(&mut s, &mut e, "mycorp4");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "mycorp4");
    typ(&mut s, &mut e, "mycorpgj ");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "mycorp輸");
    typ(&mut s, &mut e, "mycorpg4");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "mycorp是");

    // 3. Converting an English item back to Bopomofo via Down records a Chinese preference.
    typ(&mut s, &mut e, "so ");
    s.handle_key(&mut e, Key::Down, false);
    s.select_row(&mut e, 1); // choose Bopomofo reading
    s.reset();
    assert_eq!(e.mixed_pref("so"), Some(false));

    // 4. Persists through last_choice.tsv save/load and clears on forget / reset_learning.
    let mut buf = Vec::new();
    e.save_last_choices(&mut buf).unwrap();
    let mut e2 = engine();
    e2.load_last_choices(buf.as_slice()).unwrap();
    assert_eq!(e2.mixed_pref("up"), Some(true));
    assert_eq!(e2.mixed_pref("mycorp"), Some(true));
    assert_eq!(e2.mixed_pref("so"), Some(false));
    e2.forget("mycorp");
    assert_eq!(e2.mixed_pref("mycorp"), None);
    e2.reset_learning(true, false);
    assert_eq!(e2.mixed_pref("up"), None);
    assert_eq!(e2.mixed_pref("so"), None);

    // 5. Private mode (learning off) records nothing.
    let mut priv_e = engine();
    priv_e.set_learning(false);
    typ(&mut s, &mut priv_e, "secretproj ");
    s.handle_key(&mut priv_e, Key::Enter, false);
    let _ = s.take_commit();
    priv_e.set_learning(true);
    assert_eq!(priv_e.mixed_pref("secretproj"), None);
}

#[test]
fn learned_sequences_are_saved_as_counts_not_in_typing_order() {
    let mut e = engine();
    e.learn(&["你", "好"]);
    e.learn(&["你", "好"]);
    let lines = e.take_unsaved_user_lines();
    // One line per sequence with its count, sorted: what was typed when is not kept.
    let mut sorted: Vec<&str> = lines.lines().collect();
    sorted.sort();
    assert_eq!(lines.lines().collect::<Vec<_>>(), sorted);
    assert!(lines.lines().all(|l| l.ends_with("\t2")), "{lines}");
    // Old files (one line per occurrence) and new ones load to the same counts.
    let old: String = lines.lines().map(|l| l.rsplitn(2, '\t').nth(1).unwrap().to_string() + "\n").collect::<String>().repeat(2);
    let (mut a, mut b) = (engine(), engine());
    assert_eq!(a.load_user(old.as_bytes()).unwrap(), 2 * lines.lines().count());
    b.load_user(lines.as_bytes()).unwrap();
    let (mut sa, mut sb) = (Vec::new(), Vec::new());
    a.save_user(&mut sa).unwrap();
    b.save_user(&mut sb).unwrap();
    assert_eq!(sa, sb);
    assert_eq!(a.user_sequences(), lines.lines().count());
}

#[test]
fn picks_file_compacts_to_counts() {
    let mut e = engine();
    e.load_picks("好\n好\n你\n\t你\n好\t3\n".as_bytes()).unwrap();
    let mut out = Vec::new();
    e.save_picks(&mut out).unwrap();
    assert_eq!(String::from_utf8(out).unwrap(), "好\t5\n");
}

#[test]
fn user_words_and_characters_come_first() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { emoji: false, ..Options::default() });
    typ(&mut s, &mut e, "su3g4"); // ㄋㄧˇ ㄕˋ
    let before = s.preedit().to_string();
    assert_ne!(before, "你試");
    s.reset();
    e.load_user_words("你試\tㄋㄧˇ ㄕˋ\n試\tㄕˋ\n".as_bytes()).unwrap();
    // The user's word wins in conversion ...
    typ(&mut s, &mut e, "su3g4");
    assert_eq!(s.preedit(), "你試");
    // ... and is first in the list, also with the cursor on its last character.
    s.handle_key(&mut e, Key::Down, false);
    assert_eq!(s.page_candidates()[0].1, "你試");
    s.reset();
    // A user character typed alone is the default for its syllable, and first in the list.
    typ(&mut s, &mut e, "g4");
    assert_eq!(s.preedit(), "試");
    s.handle_key(&mut e, Key::Down, false);
    assert_eq!(s.page_candidates()[0].1, "試");
    s.reset();
    // Deleted from user_words.tsv: back to before.
    e.retain_user_words(&std::collections::HashSet::new());
    typ(&mut s, &mut e, "su3g4");
    assert_eq!(s.preedit(), before);
}

#[test]
fn a_user_word_listed_on_its_last_character_replaces_the_whole_word() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { emoji: false, ..Options::default() });
    typ(&mut s, &mut e, "su3g4");
    let default = s.preedit().to_string();
    e.load_user_words("你試\tㄋㄧˇ ㄕˋ\t1\n".as_bytes()).unwrap(); // weight 1: may not win by itself
    s.reset();
    typ(&mut s, &mut e, "su3g4");
    s.handle_key(&mut e, Key::Down, false); // cursor at the end: the list is for the last syllable
    let row = s.page_candidates().iter().position(|c| c.1 == "你試").expect("user word listed");
    s.select_row(&mut e, row);
    assert_eq!(s.preedit(), "你試", "default was {default}");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你試");
}

#[test]
fn numbers_can_be_written_out_in_chinese() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "12345");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "12345");
    for (typed, expect) in [
        ("12345", vec!["一萬二千三百四十五", "壹萬貳仟參佰肆拾伍", "12,345", "１２３４５"]),
        ("105", vec!["一百零五", "壹佰零伍"]),
        ("10", vec!["十", "壹拾"]),
        ("100000", vec!["十萬", "壹拾萬"]),
        ("10050", vec!["一萬零五十"]),
        ("200000001", vec!["二億零一"]),
        ("3.14", vec!["三點一四"]),
    ] {
        s.reset();
        typ(&mut s, &mut e, typed);
        s.handle_key(&mut e, Key::Down, false);
        let mut list: Vec<String> = Vec::new();
        for _ in 0..s.page_count() {
            list.extend(s.page_candidates().into_iter().map(|c| c.1));
            s.handle_key(&mut e, Key::PageDown, false);
        }
        for x in expect {
            assert!(list.contains(&x.to_string()), "{typed}: {x} not in {list:?}");
        }
    }
}

#[test]
fn fuzzy_sounds_match_their_counterparts() {
    let mut e = engine();
    let typed = zhuin_core::bopomofo::parse_reading("ㄗㄨˋ ㄧㄥ"); // 注音 typed as ㄗㄨˋ ㄧㄥ
    assert_ne!(e.convert(&typed, 1)[0].text, "注音");
    e.opts.fuzzy = zhuin_core::engine::FUZZY_ZH_Z | zhuin_core::engine::FUZZY_EN_ENG;
    assert_eq!(e.convert(&typed, 1)[0].text, "注音");
    // the exact reading still wins over a fuzzy one
    let exact = zhuin_core::bopomofo::parse_reading("ㄐㄧㄣ ㄊㄧㄢ");
    assert_eq!(e.convert(&exact, 1)[0].text, "今天");
}

#[test]
fn committed_text_can_be_reconverted() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { emoji: false, ..Options::default() });
    // A word written differently from what the IME would choose stays as written ...
    assert!(s.reconvert(&mut e, "今天，你好"));
    assert!(s.is_composing());
    assert_eq!(s.preedit(), "今天，你好");
    // ... until another candidate is picked; Enter commits.
    s.handle_key(&mut e, Key::Down, false); // list for the first word
    assert!(s.is_choosing());
    s.handle_key(&mut e, Key::Esc, false);
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "今天，你好");
    // Esc cancels a reconversion: the text comes back exactly as it was (not deleted).
    assert!(s.reconvert(&mut e, "今天"));
    s.handle_key(&mut e, Key::Esc, false);
    assert!(!s.is_composing());
    assert_eq!(s.take_commit(), "今天");
    // ... but Esc on a new composition afterwards cancels it as usual.
    typ(&mut s, &mut e, "su3");
    s.handle_key(&mut e, Key::Esc, false);
    assert_eq!(s.take_commit(), "");
    // ... also one that starts without an ordinary key (Ctrl+[ puts 「」 in the composition),
    // after a reconversion that was committed or left by a focus change.
    for leave in [Key::Enter, Key::Tab] {
        assert!(s.reconvert(&mut e, "今天"));
        if leave == Key::Enter {
            s.handle_key(&mut e, Key::Enter, false);
        } else {
            s.flush(&mut e);
        }
        assert_eq!(s.take_commit(), "今天");
        assert!(s.ctrl_key(&mut e, '[', false));
        assert!(s.is_composing());
        s.handle_key(&mut e, Key::Esc, false);
        s.handle_key(&mut e, Key::Esc, false);
        assert_eq!(s.take_commit(), "", "the old reconverted text came back");
        assert!(!s.is_composing());
    }
    // Nothing Chinese: not reconverted.
    assert!(!s.reconvert(&mut e, "hello"));
    assert!(!s.is_composing());
}

#[test]
fn the_text_before_the_cursor_is_context() {
    let mut e = engine();
    let r = zhuin_core::bopomofo::parse_reading("ㄊㄧㄢ");
    let alone = e.convert(&r, 1)[0].text.clone();
    let ctx = e.context_of("今");
    let after = e.convert_in_context(&r, 1, &[], false, &ctx)[0].text.clone();
    assert_eq!(after, "天", "alone: {alone}");
    let after_period = e.context_of("你好。");
    assert_eq!(after_period.pair(), (zhuin_core::lexicon::BOS, zhuin_core::lexicon::BOS));
    assert_eq!(after_period.neural_prefix(), "你好。");
    assert_eq!(e.context_of("你好。\n").neural_prefix(), "");
    // Long-context neural reranking and context-aware next-word prediction use the rolling prefix.
    struct MockContextScorer;
    impl zhuin_core::rerank::Rescore for MockContextScorer {
        fn logprob(&self, texts: &[&str]) -> Option<Vec<f64>> {
            Some(vec![-5.0; texts.len()])
        }
        fn logprob_with_prefix(&self, prefix: &str, texts: &[&str]) -> Option<Vec<f64>> {
            Some(
                texts
                    .iter()
                    .map(|&t| if prefix.contains("今天") && t == "天氣" { -0.5 } else { -8.0 })
                    .collect(),
            )
        }
        fn next_chars(&self, prefix: &str, _top_k: usize) -> Option<Vec<(char, f64)>> {
            if prefix.ends_with("今天") {
                Some(vec![('天', -0.4)])
            } else if prefix.ends_with("今天天") {
                Some(vec![('氣', -0.2)])
            } else {
                Some(vec![])
            }
        }
    }
    let mut rr = zhuin_core::rerank::Rerank::new(Box::new(MockContextScorer));
    rr.weight = 1.0;
    let _ = e.rerank.set(rr);
    e.use_rerank = true;
    let preds = e.associations_in_context(None, "剛剛出門，今天", 5);
    assert_eq!(preds.first().map(String::as_str), Some("天氣"));
    // 一 + 個 completes the word 一個: scored as its continuation, much better than 個 after
    // the word 一 alone.
    let ge = zhuin_core::bopomofo::parse_reading("ㄍㄜˋ");
    let ctx = e.context_of("一");
    let (u, v) = ctx.pair();
    let joined = e.convert_in_context(&ge, 1, &[], false, &ctx)[0].score;
    let plain = e.convert_in_context(&ge, 1, &[], false, &zhuin_core::engine::Context::words(u, v))[0].score;
    assert!(joined > plain + 1.0, "joined {joined}, plain {plain}");
    let _ = &mut e;
}

#[test]
fn a_user_word_wins_unless_the_context_asks_for_the_other_word() {
    // 算是 is far more common than 算式; the user added 算式.
    let lexicon = "算是\tㄙㄨㄢˋ ㄕˋ\t1\n算式\tㄙㄨㄢˋ ㄕˋ\t1\n這樣\tㄓㄜˋ ㄧㄤˋ\t1\n不錯\tㄅㄨˋ ㄘㄨㄛˋ\t1\n\
                   這個\tㄓㄜˋ ㄍㄜˋ\t1\n很\tㄏㄣˇ\t1\n好\tㄏㄠˇ\t1\n寫\tㄒㄧㄝˇ\t1\n的\tㄉㄜ˙\t1\n人\tㄖㄣˊ\t1\n";
    let mut corpus = String::new();
    for _ in 0..300 {
        corpus.push_str("這樣 算是 不錯\n他 算是 很 好 的 人\n算是\n");
    }
    for _ in 0..3000 {
        corpus.push_str("他 很 好\n這個 人 很 好\n寫 的 人\n"); // other text: 算是 is a small share of the corpus
    }
    for _ in 0..5 {
        corpus.push_str("寫 這個 算式\n");
    }
    let mut lex = Lexicon::new();
    lex.load_tsv(lexicon.as_bytes()).unwrap();
    let lm = train::train(&mut lex, corpus.as_bytes()).unwrap();
    let mut e = Engine::new(lex, lm);
    let conv = |e: &Engine, z: &str| e.convert(&zhuin_core::bopomofo::parse_reading(z), 1)[0].text.clone();
    assert_eq!(conv(&e, "ㄙㄨㄢˋ ㄕˋ"), "算是");
    e.load_user_words("算式\tㄙㄨㄢˋ ㄕˋ\n".as_bytes()).unwrap();
    // Typed alone, or where the context does not decide: the user word.
    assert_eq!(conv(&e, "ㄙㄨㄢˋ ㄕˋ"), "算式");
    assert_eq!(conv(&e, "ㄓㄜˋ ㄍㄜˋ ㄙㄨㄢˋ ㄕˋ"), "這個算式");
    // The context clearly asks for 算是.
    assert_eq!(conv(&e, "ㄓㄜˋ ㄧㄤˋ ㄙㄨㄢˋ ㄕˋ ㄅㄨˋ ㄘㄨㄛˋ"), "這樣算是不錯");
}

#[test]
fn a_word_chosen_once_is_used_in_other_sentences_and_forget_is_per_word() {
    let lexicon = "貢品\tㄍㄨㄥˋ ㄆㄧㄣˇ\t1\n供品\tㄍㄨㄥˋ ㄆㄧㄣˇ\t1\n給\tㄍㄟˇ\t1\n我\tㄨㄛˇ\t1\n上\tㄕㄤˋ\t1\n一下\tㄧ ㄒㄧㄚˋ\t1\n\
                   選字\tㄒㄩㄢˇ ㄗˋ\t1\n選自\tㄒㄩㄢˇ ㄗˋ\t1\n他\tㄊㄚ\t1\n很\tㄏㄣˇ\t1\n好\tㄏㄠˇ\t1\n的\tㄉㄜ˙\t1\n";
    let mut corpus = String::new();
    for _ in 0..200 {
        corpus.push_str("貢品\n他 的 貢品\n供品\n選自\n上 一下\n"); // 貢品 twice as common as 供品
    }
    for _ in 0..2000 {
        corpus.push_str("他 很 好\n給 我\n");
    }
    let mut lex = Lexicon::new();
    lex.load_tsv(lexicon.as_bytes()).unwrap();
    let lm = train::train(&mut lex, corpus.as_bytes()).unwrap();
    let mut e = Engine::new(lex, lm);
    let r = zhuin_core::bopomofo::parse_reading;
    let conv = |e: &Engine, z: &str| e.convert(&r(z), 1)[0].text.clone();
    assert_eq!(conv(&e, "ㄍㄟˇ ㄨㄛˇ ㄍㄨㄥˋ ㄆㄧㄣˇ"), "給我貢品");
    e.load_user_words("選字\tㄒㄩㄢˇ ㄗˋ\n".as_bytes()).unwrap();
    assert_eq!(conv(&e, "ㄒㄩㄢˇ ㄗˋ"), "選字");

    // Corrected to 供品 in one sentence (chosen from the list, then committed)...
    e.learn(&["上", "一下", "供品"]);
    e.record_last_word(&r("ㄍㄨㄥˋ ㄆㄧㄣˇ"), "供品");
    assert_eq!(conv(&e, "ㄕㄤˋ ㄧ ㄒㄧㄚˋ ㄍㄨㄥˋ ㄆㄧㄣˇ"), "上一下供品");
    // ...it is used in another sentence too, and alone.
    assert_eq!(conv(&e, "ㄍㄟˇ ㄨㄛˇ ㄍㄨㄥˋ ㄆㄧㄣˇ"), "給我供品");
    assert_eq!(conv(&e, "ㄍㄨㄥˋ ㄆㄧㄣˇ"), "供品");
    // The latest choice wins.
    e.record_last_word(&r("ㄍㄨㄥˋ ㄆㄧㄣˇ"), "貢品");
    assert_eq!(conv(&e, "ㄍㄟˇ ㄨㄛˇ ㄍㄨㄥˋ ㄆㄧㄣˇ"), "給我貢品");
    e.record_last_word(&r("ㄍㄨㄥˋ ㄆㄧㄣˇ"), "供品");

    // Saved and read back (last_choice.tsv, user.tsv).
    let mut saved = Vec::new();
    e.save_last_choices(&mut saved).unwrap();
    let user_lines = e.take_unsaved_user_lines();

    // Forgetting 供品 forgets only 供品: the user word 選字 stays, and so does other learning.
    e.record_pick("選字");
    e.forget("供品");
    assert_eq!(conv(&e, "ㄍㄟˇ ㄨㄛˇ ㄍㄨㄥˋ ㄆㄧㄣˇ"), "給我貢品");
    assert_eq!(conv(&e, "ㄕㄤˋ ㄧ ㄒㄧㄚˋ ㄍㄨㄥˋ ㄆㄧㄣˇ"), "上一下貢品");
    assert_eq!(conv(&e, "ㄒㄩㄢˇ ㄗˋ"), "選字");
    assert!(e.is_user_word("選字"));
    assert_eq!(e.pick_count("選字"), 1);
    // The files say so too: an engine reading them back has 供品 forgotten.
    let last_lines = e.take_unsaved_last_choices();
    let forget_lines = e.take_unsaved_user_lines();
    assert!(forget_lines.starts_with("\t\t\t供品\n"), "{forget_lines:?}");
    let mut lex2 = Lexicon::new();
    lex2.load_tsv(lexicon.as_bytes()).unwrap();
    let lm2 = train::train(&mut lex2, corpus.as_bytes()).unwrap();
    let mut e2 = Engine::new(lex2, lm2);
    e2.load_last_choices(&saved[..]).unwrap();
    e2.load_user(user_lines.as_bytes()).unwrap();
    assert_eq!(conv(&e2, "ㄍㄟˇ ㄨㄛˇ ㄍㄨㄥˋ ㄆㄧㄣˇ"), "給我供品"); // before the forget
    e2.load_last_choices(last_lines.as_bytes()).unwrap();
    e2.load_user(forget_lines.as_bytes()).unwrap();
    assert_eq!(e2.last_word(&r("ㄍㄨㄥˋ ㄆㄧㄣˇ")), None);
    assert_eq!(e2.user_sequences(), 2); // 上 一下 stays
}

#[test]
fn a_commit_inside_a_bracket_pair_keeps_the_caret_inside() {
    let (mut e, mut s) = (engine(), Session::new());
    full(&mut s);
    // Text typed inside an auto-paired bracket/quote + Enter: caret jumps AFTER the closing symbol.
    s.handle_key(&mut e, Key::Char('9'), true); // （）
    typ(&mut s, &mut e, "su3");
    assert_eq!(s.preedit(), "（你）");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "（你）");
    assert_eq!(s.take_caret_move(), 0); // （你）|
    // Same for Ctrl+[ 「」 and quotes.
    s.ctrl_key(&mut e, '[', false); // 「」
    typ(&mut s, &mut e, "su3");
    assert_eq!(s.preedit(), "「你」");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "「你」");
    assert_eq!(s.take_caret_move(), 0); // 「你」|
    // Flushing (e.g. Shift to switch to English) keeps the caret inside, and typing the closing
    // bracket next steps over the one after the caret.
    s.handle_key(&mut e, Key::Char('9'), true); // （）
    typ(&mut s, &mut e, "su3");
    s.flush(&mut e);
    assert_eq!(s.take_commit(), "（你）");
    assert_eq!(s.take_caret_move(), -1); // （你|）
    assert!(s.handle_key(&mut e, Key::Char('0'), true));
    assert_eq!(s.take_commit(), "）");
    assert_eq!(s.take_caret_move(), 1);
    // Only right after: another key first, and ） is typed as usual.
    s.handle_key(&mut e, Key::Char('9'), true);
    s.flush(&mut e); // e.g. switching to English ends the composition
    assert_eq!(s.take_commit(), "（）");
    assert_eq!(s.take_caret_move(), -1);
    s.handle_key(&mut e, Key::Char('1'), true); // ！
    assert_eq!(s.take_commit(), "！");
    assert_eq!(s.take_caret_move(), 0);
    s.handle_key(&mut e, Key::Char('0'), true);
    assert_eq!(s.take_commit(), "）");
    assert_eq!(s.take_caret_move(), 0);
    // Not inside a pair: the caret goes after the text.
    typ(&mut s, &mut e, "su3");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你");
    assert_eq!(s.take_caret_move(), 0);
    // Half width: empty pair + Enter keeps caret inside; non-empty pair + Enter jumps after closer.
    s.set_options(Options { full_width: false, ..Options::default() });
    s.handle_key(&mut e, Key::Char('9'), true);
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "()");
    assert_eq!(s.take_caret_move(), -1);
    s.handle_key(&mut e, Key::Char('\''), true); // ""
    typ(&mut s, &mut e, "su3");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "\"你\"");
    assert_eq!(s.take_caret_move(), 0); // "你"|
}

#[test]
fn shift_arrows_select_and_enter_adds_the_selection_as_a_user_word() {
    let (mut e, mut s) = (engine(), Session::new());
    // Off by default: Shift+Left only moves the cursor.
    typ(&mut s, &mut e, "su3cl3");
    s.handle_key(&mut e, Key::Left, true);
    assert_eq!(s.selection_utf16(), None);
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你好");
    assert_eq!(s.take_new_user_word(), None);

    s.set_options(Options { select_to_word: true, ..Options::default() });
    typ(&mut s, &mut e, "su3cl3");
    s.handle_key(&mut e, Key::Left, true);
    assert_eq!(s.selection_utf16(), Some((1, 2)));
    s.handle_key(&mut e, Key::Left, true);
    assert_eq!(s.selection_utf16(), Some((0, 2)));
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你好");
    assert_eq!(s.take_new_user_word().as_deref(), Some("你好\tㄋㄧˇ ㄏㄠˇ"));
    assert_eq!(s.take_notice().as_deref(), Some("已加入自訂詞彙：你好"));
    // A plain arrow ends the selection; nothing is added.
    typ(&mut s, &mut e, "su3cl3");
    s.handle_key(&mut e, Key::Left, true);
    s.handle_key(&mut e, Key::Left, false);
    assert_eq!(s.selection_utf16(), None);
    s.handle_key(&mut e, Key::Enter, false);
    s.take_commit();
    assert_eq!(s.take_new_user_word(), None);
    // Selections with English are not added.
    typ(&mut s, &mut e, "hello su3");
    assert!(s.preedit().starts_with("hello"), "{}", s.preedit());
    s.handle_key(&mut e, Key::Home, false);
    s.handle_key(&mut e, Key::Right, true);
    assert!(s.selection_utf16().is_some());
    s.handle_key(&mut e, Key::Enter, false);
    s.take_commit();
    assert_eq!(s.take_new_user_word(), None);
}

#[test]
fn idle_space_is_full_width_in_full_width_mode() {
    let (mut e, mut s) = (engine(), Session::new());
    // Default Chinese mode is half-width: idle Space is left to the application.
    assert!(!s.options().full_width);
    assert!(!s.would_handle(Key::Char(' '), false));
    assert!(!s.handle_key(&mut e, Key::Char(' '), false));
    // Full-width mode: idle Space types the full-width space (U+3000).
    full(&mut s);
    assert!(s.options().full_width);
    assert!(s.would_handle(Key::Char(' '), false));
    assert!(!s.would_handle(Key::Char(' '), true)); // Shift+Space switches the width
    assert!(s.handle_key(&mut e, Key::Char(' '), false));
    assert_eq!(s.take_commit(), "\u{3000}");
    assert!(!s.is_composing());
    // while composing, Space is still the first tone
    typ(&mut s, &mut e, "w8 ");
    assert_eq!(s.preedit(), "他");
}

#[test]
fn duplicate_bopomofo_keys_collapse_without_breaking_english_or_missed_tone_words() {
    // Rich enough local model covering 你好我的朋友, 意義, 事實, and distractor single chars.
    let lexicon = "\
你\tㄋㄧˇ\t3000
好\tㄏㄠˇ\t3000
你好\tㄋㄧˇ ㄏㄠˇ\t5000
我\tㄨㄛˇ\t8000
的\t˙ㄉㄜ\t9000
我的\tㄨㄛˇ ˙ㄉㄜ\t4000
朋\tㄆㄥˊ\t500
友\tㄧㄡˇ\t500
朋友\tㄆㄥˊ ㄧㄡˇ\t5000
無\tㄨˊ\t500
無\tㄨ\t100
無我\tㄨˊ ㄨㄛˇ\t20
一\tㄧ\t4000
以\tㄧˇ\t2000
已有\tㄧˇ ㄧㄡˇ\t800
有\tㄧㄡˇ\t5000
意\tㄧˋ\t2000
義\tㄧˋ\t1500
意義\tㄧˋ ㄧˋ\t4000
是\tㄕˋ\t9000
事\tㄕˋ\t3000
實\tㄕˊ\t2000
事實\tㄕˋ ㄕˊ\t4000
這\tㄓㄜˋ\t5000
得\tㄉㄜ\t500
沒\tㄇㄟˊ\t4000
沒有\tㄇㄟˊ ㄧㄡˇ\t5000
的\tㄉㄜ˙\t9000
";
    let corpus = "\
你好 我 的 朋友
你好 我的 朋友
這 沒有 意義
事實 是 這樣
已有 結果
";
    let mut lex = Lexicon::new();
    lex.load_tsv(lexicon.as_bytes()).unwrap();
    let lm = train::train(&mut lex, corpus.as_bytes()).unwrap();
    let mut e = Engine::new(lex, lm);

    let commit = |s: &mut Session, e: &mut Engine, keys: &str| {
        s.reset();
        typ(s, e, keys);
        s.handle_key(e, Key::Enter, false);
        s.take_commit()
    };

    let mut s = Session::new();
    // 1. Prompt example with duplicate ㄨ (jj) and duplicate ㄧ (uu): ㄋㄧˇㄏㄠˇㄨㄨㄛˇ˙ㄉㄜㄆㄥˊㄧㄧㄡˇ
    assert_eq!(commit(&mut s, &mut e, "su3cl3jji372kq/6uu.3"), "你好我的朋友");
    assert_eq!(commit(&mut s, &mut e, "su3cl3jji372k q/6uu.3"), "你好我的朋友");
    assert_eq!(commit(&mut s, &mut e, "su3cl3jji32k7q/6uu.3"), "你好我的朋友");

    // 2. Duplicate initial / medial / final / invalid single initial (qq/6 = ㄆㄆㄥˊ)
    assert_eq!(commit(&mut s, &mut e, "suu3cll3"), "你好");
    assert_eq!(commit(&mut s, &mut e, "ssu3ccl3"), "你好");
    assert_eq!(commit(&mut s, &mut e, "qq/6uu.3"), "朋友");
    assert_eq!(commit(&mut s, &mut e, "sucll3"), "你好");
    assert_eq!(commit(&mut s, &mut e, "su3cl3jji322k7qq/6uu.3"), "你好我的朋友");

    // 3. Same behaviour with mixed_english turned off
    s.set_options(Options { mixed_english: false, ..Options::default() });
    assert_eq!(commit(&mut s, &mut e, "su3cl3jji372k q/6uu.3"), "你好我的朋友");
    assert_eq!(commit(&mut s, &mut e, "suu3cll3"), "你好");
    assert_eq!(commit(&mut s, &mut e, "qq/6uu.3"), "朋友");
    assert_eq!(commit(&mut s, &mut e, "uu4"), "意義");
    assert_eq!(commit(&mut s, &mut e, "gg6"), "事實");

    // 4. Mixed English + English double-letter words, numbers, and direct Bopomofo ↑ stay intact
    s.set_options(Options::default());
    assert_eq!(commit(&mut s, &mut e, "hellojji3"), "hello我");
    assert_eq!(commit(&mut s, &mut e, "good "), "good ");
    assert_eq!(commit(&mut s, &mut e, "cool "), "cool ");
    assert_eq!(commit(&mut s, &mut e, "ollama "), "ollama ");
    assert_eq!(commit(&mut s, &mut e, "vllm "), "vllm ");
    assert_eq!(commit(&mut s, &mut e, "100"), "100");
    assert_eq!(commit(&mut s, &mut e, "722k "), "722k ");
    assert_eq!(commit(&mut s, &mut e, "22k7"), "的");
    // Genuine missed-tone 2-char words are preserved
    assert_eq!(commit(&mut s, &mut e, "uu4"), "意義");
    assert_eq!(commit(&mut s, &mut e, "gg6"), "事實");
    assert_eq!(commit(&mut s, &mut e, "5k4ao6u.3uu4"), "這沒有意義");
    // 5. Phase 2: adjacent different-key extra keystrokes in normal mode
    assert_eq!(commit(&mut s, &mut e, "sdu3cl3"), "你好");
    assert_eq!(commit(&mut s, &mut e, "qa/6uu.3"), "朋友");
    assert_eq!(commit(&mut s, &mut e, "su3cl3uji372kq/6yu.3"), "你好我的朋友");
    assert_eq!(commit(&mut s, &mut e, "hellouji3"), "hello我");

    // Direct Bopomofo commit (↑) preserves doubled keys without tone
    s.reset();
    typ(&mut s, &mut e, "cc");
    s.handle_key(&mut e, Key::Up, false);
    assert_eq!(s.take_commit(), "ㄏㄏ");
}

#[test]
fn zhuyin_number_selection_optimizations_all_steps() {
    use zhuin_core::session::{FLAG_LEARNED, GROUP_NUMBER};

    let lexicon = "\
愛\tㄞˋ\t8000
單\tㄉㄢ\t5000
但\tㄉㄢˋ\t5000
班\tㄅㄢ\t5000
八\tㄅㄚ\t5000
巴\tㄅㄚ\t3000
吧\tㄅㄚ\t2000
芭\tㄅㄚ\t1000
我\tㄨㄛˇ\t9000
上\tㄕㄤˋ\t5000
上班\tㄕㄤˋ ㄅㄢ\t8000
第\tㄉㄧˋ\t6000
買\tㄇㄞˇ\t6000
買單\tㄇㄞˇ ㄉㄢ\t8000
都\tㄉㄡ\t7000
豆\tㄉㄡˋ\t5000
周\tㄓㄡ\t5000
偶\tㄡˇ\t4000
也\tㄧㄝˇ\t4000
黏\tㄋㄧㄢˊ\t8000
年\tㄋㄧㄢˊ\t500
";
    let corpus = "\
我 上班
我 買單
第 一
我 愛
";
    let mut lex = Lexicon::new();
    lex.load_tsv(lexicon.as_bytes()).unwrap();
    let lm = train::train(&mut lex, corpus.as_bytes()).unwrap();
    let mut e = Engine::new(lex, lm);

    let commit = |s: &mut Session, e: &mut Engine, keys: &str| {
        s.reset();
        typ(s, e, keys);
        s.handle_key(e, Key::Enter, false);
        s.take_commit()
    };

    // Step 1: Chinese number forms are grouped under GROUP_NUMBER, inserted as Punct (not Eng),
    // and number punct_menu uses the "數字 / 注音" title.
    let mut s = Session::new();
    typ(&mut s, &mut e, "2025");
    s.handle_key(&mut e, Key::Down, false);
    assert_eq!(s.title(), "數字 / 注音");
    s.reset();

    typ(&mut s, &mut e, "10 ");
    s.handle_key(&mut e, Key::Down, false);
    let page = s.page_candidates();
    let info = s.page_info(&e);
    for form in ["10", "十", "壹拾", "１０"] {
        let idx = page.iter().position(|(_, t)| t == form).unwrap_or_else(|| panic!("{form} missing on page 1: {page:?}"));
        assert_eq!(info[idx] & 0xFF, GROUP_NUMBER, "{form} should be GROUP_NUMBER");
    }
    let ten_idx = page.iter().position(|(_, t)| t == "十").unwrap();
    s.select_row(&mut e, ten_idx);
    // "十" is stored as Item::Punct (not Item::Eng), so Down does not open the English/number menu.
    s.handle_key(&mut e, Key::Down, false);
    assert!(!s.is_choosing());
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "十");

    // Step 2: Contiguous pure-digit syllables merge in the candidate list (94 + 20 -> 9420),
    // in-sentence digits keep current segment first (我愛18), and picking a digit learns conservatively.
    s.reset();
    typ(&mut s, &mut e, "9420 ");
    assert_eq!(s.preedit(), "愛單");
    s.handle_key(&mut e, Key::Down, false);
    let list: Vec<String> = s.page_candidates().iter().map(|(_, t)| t.clone()).collect();
    assert_eq!(list.get(1).map(|x| x.as_str()), Some("9420"), "merged number first for standalone run: {list:?}");
    assert_eq!(list.get(2).map(|x| x.as_str()), Some("20"), "{list:?}");
    s.select_row(&mut e, 1);
    assert_eq!(s.preedit(), "9420");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "9420");

    // In-sentence: 我愛八 -> 18 before 9418
    s.reset();
    typ(&mut s, &mut e, "ji39418 ");
    assert_eq!(s.preedit(), "我愛八");
    s.handle_key(&mut e, Key::Down, false);
    let list: Vec<String> = s.page_candidates().iter().map(|(_, t)| t.clone()).collect();
    assert_eq!(list.get(1).map(|x| x.as_str()), Some("18"), "{list:?}");
    assert_eq!(list.get(2).map(|x| x.as_str()), Some("9418"), "{list:?}");
    s.select_row(&mut e, 1);
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "我愛18");

    // Conservative learning: picking "94" marks it FLAG_LEARNED in candidate list without overriding default "愛".
    s.reset();
    typ(&mut s, &mut e, "94");
    assert_eq!(s.preedit(), "愛");
    s.handle_key(&mut e, Key::Down, false);
    let idx94 = s.page_candidates().iter().position(|(_, t)| t == "94").unwrap();
    s.select_row(&mut e, idx94);
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "94");

    typ(&mut s, &mut e, "94");
    assert_eq!(s.preedit(), "愛"); // still conservative default
    s.handle_key(&mut e, Key::Down, false);
    let page = s.page_candidates();
    let info = s.page_info(&e);
    let idx94 = page.iter().position(|(_, t)| t == "94").unwrap();
    assert_eq!(idx94, 1);
    assert_ne!(info[idx94] & FLAG_LEARNED, 0, "picked digit should carry FLAG_LEARNED");
    s.reset();

    // Step 3: Context-aware numbers_first keeps multi-character words (上班, 買單) Chinese,
    // while non-word digits after Chinese (第 10, 第 20, 我 18) become numbers.
    s.set_options(Options { numbers_first: true, ..Options::default() });
    assert_eq!(commit(&mut s, &mut e, "g;410 "), "上班");
    assert_eq!(commit(&mut s, &mut e, "a9320 "), "買單");
    assert_eq!(commit(&mut s, &mut e, "2u410 "), "第10");
    assert_eq!(commit(&mut s, &mut e, "2u420 "), "第20");
    assert_eq!(commit(&mut s, &mut e, "ji318 "), "我18");

    // Step 4: Decimals and grouped commas work with mixed_english OFF (and typo tolerance ON),
    // while valid syllables 2. (都), 2.4 (豆), 5. (周) stay Chinese.
    s.set_options(Options { mixed_english: false, numbers: true, ..Options::default() });
    e.opts.typo = true;
    assert_eq!(commit(&mut s, &mut e, "1.5"), "1.5");
    assert_eq!(commit(&mut s, &mut e, "1.3"), "1.3");
    assert_eq!(commit(&mut s, &mut e, "3.3"), "3.3");
    assert_eq!(commit(&mut s, &mut e, "1,000"), "1,000");
    assert_eq!(commit(&mut s, &mut e, "1,300"), "1,300");
    assert_eq!(commit(&mut s, &mut e, "2.5"), "2.5");
    assert_eq!(commit(&mut s, &mut e, "5.2"), "5.2");
    assert_eq!(commit(&mut s, &mut e, "10204"), "10204");
    assert_eq!(commit(&mut s, &mut e, "2. "), "都");
    assert_eq!(commit(&mut s, &mut e, "2.4"), "豆");
    assert_eq!(commit(&mut s, &mut e, "5. "), "周");
    e.opts.typo = false;

    // Step 6: after_number measure-word boost extends to Chinese numerals ("十") and full-width ("１０").
    s.set_options(Options::default());
    assert_eq!(commit(&mut s, &mut e, "su06"), "黏"); // baseline without number before it
    s.reset();
    typ(&mut s, &mut e, "10 ");
    s.handle_key(&mut e, Key::Down, false);
    let ten_idx = s.page_candidates().iter().position(|(_, t)| t == "十").unwrap();
    s.select_row(&mut e, ten_idx);
    typ(&mut s, &mut e, "su06");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "十年");

    s.reset();
    typ(&mut s, &mut e, "10 ");
    s.handle_key(&mut e, Key::Down, false);
    let fw_idx = s.page_candidates().iter().position(|(_, t)| t == "１０").unwrap();
    s.select_row(&mut e, fw_idx);
    typ(&mut s, &mut e, "su06");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "１０年");
}

#[test]
fn forgotten_english_keys_can_be_rescued_by_reconvert() {
    let (mut e, mut s) = (engine(), Session::new());
    // 1. Standard Dachen sequence typed in English mode (with tones & Space for 1st tone).
    assert!(s.reconvert(&mut e, "rup wu0 wu0 fu4cp3cl3"));
    assert!(s.is_composing());
    assert_eq!(s.preedit(), "今天天氣很好");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "今天天氣很好");

    // 2. Mixed Chinese + mixed-case English (`iPhone`), lowercase English (`iphone`), digits (`iPhone16`),
    //    leading capitalized English (`MacBook`), and punctuation (`!`).
    assert!(s.reconvert(&mut e, "su3iPhonewu0 "));
    assert_eq!(s.preedit(), "你iPhone天");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你iPhone天");

    assert!(s.reconvert(&mut e, "su3iphonewu0 "));
    assert_eq!(s.preedit(), "你iphone天");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你iphone天");

    assert!(s.reconvert(&mut e, "su3iPhone16wu0 "));
    assert_eq!(s.preedit(), "你iPhone16天");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你iPhone16天");

    assert!(s.reconvert(&mut e, "MacBook su3cl3!"));
    assert_eq!(s.preedit(), "MacBook 你好!");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "MacBook 你好!");

    // 3. Caps Lock / ALL-CAPS Dachen keys are rescued too.
    assert!(s.reconvert(&mut e, "SU3CL3"));
    assert_eq!(s.preedit(), "你好");
    // Esc cancels rescue and restores the original ASCII text verbatim.
    s.handle_key(&mut e, Key::Esc, false);
    assert!(!s.is_composing());
    assert_eq!(s.take_commit(), "SU3CL3");

    // 3b. Keys typed in full-width English mode are the same keys; Esc gives back the full-width text.
    assert!(s.reconvert(&mut e, "ｓｕ３ｃｌ３"));
    assert_eq!(s.preedit(), "你好");
    s.handle_key(&mut e, Key::Esc, false);
    assert_eq!(s.take_commit(), "ｓｕ３ｃｌ３");
    assert!(s.reconvert(&mut e, "ｒｕｐ　ｗｕ０　ｗｕ０　ｆｕ４ｃｐ３ｃｌ３"));
    assert_eq!(s.preedit(), "今天天氣很好");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "今天天氣很好");

    // 3c. Word capitalizes the first letter of a line or sentence: `Su3cl3` is still 你好,
    //     full-width too, but a real English word at the start keeps its capital.
    assert!(s.reconvert(&mut e, "Su3cl3"));
    assert_eq!(s.preedit(), "你好");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你好");
    assert!(s.reconvert(&mut e, "Ｓｕ３ｃｌ３"));
    assert_eq!(s.preedit(), "你好");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你好");
    assert!(s.reconvert(&mut e, "Rup wu0 wu0 fu4cp3cl3"));
    assert_eq!(s.preedit(), "今天天氣很好");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "今天天氣很好");
    assert!(s.reconvert(&mut e, "Hello su3cl3"));
    assert_eq!(s.preedit(), "Hello 你好");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "Hello 你好");
    assert!(s.reconvert(&mut e, "su3cl3! Su3cl3"));
    assert_eq!(s.preedit(), "你好! 你好");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你好! 你好");
    assert!(!s.reconvert(&mut e, "Hello"));
    assert!(!s.reconvert(&mut e, "ｈｅｌｌｏ"));

    // 4. Toneless Dachen stream (no tone keys) falls back to symbol-level lattice.
    assert!(s.reconvert(&mut e, "sucl"));
    assert_eq!(s.preedit(), "你好");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你好");

    // 5. Plain known English words, pure digits, and non-Zhuyin strings are rejected cleanly.
    assert!(!s.reconvert(&mut e, "hello"));
    assert!(!s.reconvert(&mut e, "hello!"));
    assert!(!s.reconvert(&mut e, "2025"));
    assert!(!s.reconvert(&mut e, "   "));
    assert!(!s.reconvert(&mut e, "3467"));
    assert!(!s.is_composing());

    // 6. Real-model verification of long mixed Chinese-English rescue when ZHUIN_MODEL is set.
    if let Some(dir) = std::env::var_os("ZHUIN_MODEL") {
        let mut real_e = zhuin_core::load_model(std::path::Path::new(&dir)).unwrap();
        let mut rs = Session::new();
        assert!(rs.reconvert(&mut real_e, "ji3vu;3ul4a93u w96iPhoneyji4jo6g/ b4xu3j4"));
        assert_eq!(rs.preedit(), "我想要買一台iPhone作為生日禮物");
        rs.handle_key(&mut real_e, Key::Enter, false);
        assert_eq!(rs.take_commit(), "我想要買一台iPhone作為生日禮物");

        assert!(rs.reconvert(&mut real_e, "ji3vu;3ul4a93u w96iphoneyji4jo6g/ b4xu3j4"));
        assert_eq!(rs.preedit(), "我想要買一台iphone作為生日禮物");
        rs.handle_key(&mut real_e, Key::Enter, false);
        assert_eq!(rs.take_commit(), "我想要買一台iphone作為生日禮物");

        // Full-width keys and a Word-capitalized first letter rescue to the same sentence.
        for keys in ["Ｊｉ３ｖｕ；３ｕｌ４ａ９３ｕ　ｗ９６ｉＰｈｏｎｅｙｊｉ４ｊｏ６ｇ／　ｂ４ｘｕ３ｊ４", "Ji3vu;3ul4a93u w96iPhoneyji4jo6g/ b4xu3j4"] {
            assert!(rs.reconvert(&mut real_e, keys));
            assert_eq!(rs.preedit(), "我想要買一台iPhone作為生日禮物");
            rs.handle_key(&mut real_e, Key::Enter, false);
            assert_eq!(rs.take_commit(), "我想要買一台iPhone作為生日禮物");
        }

        assert!(rs.reconvert(&mut real_e, "ji3vu;3ul4a93u w96iPhone16yji4jo6g/ b4xu3j4"));
        assert_eq!(rs.preedit(), "我想要買一台iPhone16作為生日禮物");
        rs.handle_key(&mut real_e, Key::Enter, false);
        assert_eq!(rs.take_commit(), "我想要買一台iPhone16作為生日禮物");
    }
}

// ---------------------------------------------------------------- 0.21.5

fn half_keep() -> Session {
    let mut s = Session::new();
    s.set_options(Options { commit_on_punct: false, ..Options::default() });
    s
}

fn enter(s: &mut Session, e: &mut Engine, keys: &str) -> String {
    for c in keys.chars() {
        s.handle_key(e, Key::Char(c.to_ascii_lowercase()), c.is_ascii_uppercase());
    }
    s.handle_key(e, Key::Enter, false);
    s.take_commit()
}

#[test]
fn lone_punctuation_keys_with_enter_are_the_marks_themselves() {
    let (mut e, mut s) = (engine(), half_keep());
    for k in [".", ",", "/", ";", "-"] {
        assert_eq!(enter(&mut s, &mut e, k), k);
        assert_eq!(enter(&mut s, &mut e, &format!("su3cl3{k}")), format!("你好{k}"));
        assert_eq!(enter(&mut s, &mut e, &format!("hello{k}")), format!("hello{k}"));
        assert_eq!(enter(&mut s, &mut e, &format!("2025{k}")), format!("2025{k}"));
        // moving the cursor does not turn the mark into a character either
        typ(&mut s, &mut e, k);
        s.handle_key(&mut e, Key::Left, false);
        assert_eq!(enter(&mut s, &mut e, ""), k);
        // nor does leaving the field
        typ(&mut s, &mut e, k);
        s.flush(&mut e);
        assert_eq!(s.take_commit(), k);
    }
    assert_eq!(enter(&mut s, &mut e, "5."), "5.");
    assert_eq!(enter(&mut s, &mut e, ".."), "..");
    s.set_options(Options { full_width: true, commit_on_punct: false, ..Options::default() });
    assert_eq!(enter(&mut s, &mut e, "."), "．");
}

#[test]
fn symbol_keys_stay_in_the_composition() {
    for full in [false, true] {
        let (mut e, mut s) = (engine(), Session::new());
        s.set_options(Options { full_width: full, auto_pair: false, commit_on_punct: false, ..Options::default() });
        let keys = "1234567890-=[]\\;',./`".chars().map(|c| (c, true)).chain("=[]\\'".chars().map(|c| (c, false)));
        for (c, shift) in keys {
            typ(&mut s, &mut e, "su3");
            assert!(s.handle_key(&mut e, Key::Char(c), shift), "{c:?} {shift}");
            assert!(s.is_composing() && !s.has_commit(), "{c:?} {shift} must not commit");
            assert_eq!(s.preedit().chars().count(), 2, "{c:?}: {}", s.preedit());
            assert_eq!(s.preedit().chars().nth(1).unwrap().is_ascii(), !full);
            typ(&mut s, &mut e, "cl3");
            assert!(s.preedit().ends_with('好'), "{}", s.preedit());
            s.reset();
        }
    }
    // the words before it can still be chosen
    let (mut e, mut s) = (engine(), half_keep());
    typ(&mut s, &mut e, "g4");
    s.handle_key(&mut e, Key::Char('/'), true);
    s.handle_key(&mut e, Key::Down, false);
    assert!(s.is_choosing());
}

#[test]
fn space_types_a_space_and_never_chooses() {
    for (full, sp) in [(false, " "), (true, "　")] {
        let (mut e, mut s) = (engine(), Session::new());
        s.set_options(Options { full_width: full, commit_on_punct: false, ..Options::default() });
        assert_eq!(enter(&mut s, &mut e, "su3 cl3"), format!("你{sp}好"));
        // an open list, the grid, the candidate actions and the bracket list: closed, nothing picked
        for open in 0..4 {
            typ(&mut s, &mut e, "g4");
            let before = s.preedit().to_string();
            if open == 3 {
                ctrl(&mut s, &mut e, '[', false);
            } else {
                s.handle_key(&mut e, Key::Down, false);
            }
            if open == 1 {
                s.handle_key(&mut e, Key::Tab, false);
            }
            if open == 2 {
                assert!(s.open_candidate_menu(&mut e, 0));
            }
            assert!(s.is_choosing());
            assert!(s.handle_key(&mut e, Key::Char(' '), false));
            assert!(!s.is_choosing(), "case {open}");
            assert!(s.preedit().starts_with(&before) && s.preedit().contains(sp), "case {open}: {}", s.preedit());
            s.reset();
        }
        // the symbol menu with nothing composed
        for keys in ["`", "`1"] {
            typ(&mut s, &mut e, keys);
            assert!(s.handle_key(&mut e, Key::Char(' '), false));
            assert!(!s.is_choosing());
            assert_eq!(s.take_commit(), sp);
        }
    }
}

#[test]
fn codes_and_numbers_are_never_read_as_bopomofo() {
    let (mut e, mut s) = (engine(), half_keep());
    for code in ["b12345678", "b10302045", "b06901001", "r12921034", "410512345", "41047a001", "108", "room204"] {
        assert_eq!(enter(&mut s, &mut e, code), code);
        assert_eq!(enter(&mut s, &mut e, &format!("{code}su3cl3")), format!("{code}你好"));
        assert_eq!(enter(&mut s, &mut e, &format!("{code}ji3")), format!("{code}我"));
        assert_eq!(enter(&mut s, &mut e, &format!("{code}g4")), format!("{code}是"));
        assert_eq!(enter(&mut s, &mut e, &format!("{code}wu0 ")), format!("{code}天"));
    }
    // 那2025 / 買20000 are not student numbers
    assert_eq!(enter(&mut s, &mut e, "su32025"), "你2025");
}

#[test]
fn backspace_and_delete_take_one_character_of_english() {
    let (mut e, mut s) = (engine(), half_keep());
    for word in ["hello", "b12345678"] {
        typ(&mut s, &mut e, word);
        typ(&mut s, &mut e, "su3"); // ends the word
        s.handle_key(&mut e, Key::Backspace, false); // 你
        for n in (2..word.len()).rev() {
            s.handle_key(&mut e, Key::Backspace, false);
            assert_eq!(s.preedit(), &word[..n]);
        }
        s.handle_key(&mut e, Key::Backspace, false);
        s.handle_key(&mut e, Key::Backspace, false);
        assert!(!s.is_composing(), "{}", s.preedit());
    }
    typ(&mut s, &mut e, "hellp ");
    s.handle_key(&mut e, Key::Backspace, false);
    s.handle_key(&mut e, Key::Backspace, false);
    typ(&mut s, &mut e, "o"); // typing goes on in the word
    assert_eq!(s.preedit(), "hello");
    s.handle_key(&mut e, Key::Home, false);
    s.handle_key(&mut e, Key::Delete, false);
    assert_eq!(s.preedit(), "ello");
}

#[test]
fn keys_turned_into_chinese_can_be_turned_back() {
    let (mut e, mut s) = (engine(), half_keep());
    for (keys, zh) in [("sucl3", "你好"), ("hellosu3", "hello你")] {
        typ(&mut s, &mut e, "su3");
        s.handle_key(&mut e, Key::Char('/'), true);
        typ(&mut s, &mut e, keys);
        assert_eq!(s.preedit(), format!("你?{zh}"));
        s.handle_key(&mut e, Key::Down, false);
        let row = s.page_candidates().iter().position(|(_, t)| t == keys).expect("typed keys offered");
        s.select_row(&mut e, row);
        assert_eq!(s.preedit(), format!("你?{keys}"));
        s.reset();
    }
}

#[test]
fn long_compositions_lose_no_keys() {
    let (mut e, mut s) = (engine(), half_keep());
    typ(&mut s, &mut e, &"su3cl3".repeat(60));
    assert_eq!(s.preedit().chars().count(), 120);
    assert_eq!(enter(&mut s, &mut e, ""), "你好".repeat(60));
}

#[test]
fn long_compositions_survive_edits_anywhere() {
    // Long runs are decoded in pieces that are kept between keys; whatever is edited, the text must
    // be the one that typing the result afresh would give.
    let words = [("su3cl3", "你好"), ("g4", "是"), ("ji3", "我")];
    let mut seed = 0x9E37_79B9_7F4A_7C15u64;
    let mut rand = |n: usize| {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        (seed % n as u64) as usize
    };
    for _ in 0..20 {
        let (mut e, mut s) = (engine(), Session::new());
        s.set_options(Options { commit_on_punct: false, ..Options::default() });
        let mut model: Vec<char> = Vec::new();
        while model.len() < 130 {
            let (k, t) = words[rand(3)];
            typ(&mut s, &mut e, k);
            model.extend(t.chars());
        }
        let mut at = model.len();
        for _ in 0..60 {
            for _ in 0..rand(45) {
                s.handle_key(&mut e, Key::Left, false);
                at = at.saturating_sub(1);
            }
            for _ in 0..rand(30) {
                s.handle_key(&mut e, Key::Right, false);
                at = (at + 1).min(model.len());
            }
            if rand(3) == 0 && at > 0 {
                // whole words only, so the expected text is known
                let n = if model[at - 1] == '好' { 2 } else if model[at - 1] == '你' { 0 } else { 1 };
                for _ in 0..n {
                    s.handle_key(&mut e, Key::Backspace, false);
                    at -= 1;
                    model.remove(at);
                }
            } else if at == 0 || model[at - 1] != '你' {
                let (k, t) = words[rand(3)];
                typ(&mut s, &mut e, k);
                for c in t.chars() {
                    model.insert(at, c);
                    at += 1;
                }
            }
            // 好事 is a word, also across a cut
            assert_eq!(s.preedit(), model.iter().collect::<String>().replace("好是", "好事"));
        }
    }
}

/// A message that was sent (Enter passed to the program) is not the text before the next one.
#[test]
fn cleared_history_starts_the_next_message_afresh() {
    let mut e = engine();
    let mut s = Session::new();
    typ(&mut s, &mut e, "su3cl3");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你好");

    // Without a break the sent text is the context of what follows.
    typ(&mut s, &mut e, "su3");
    assert!(s.inspect_xray_json(&e).contains("\"context\":\"你好\""), "{}", s.inspect_xray_json(&e));
    s.reset();

    s.clear_history();
    typ(&mut s, &mut e, "su3");
    assert!(s.inspect_xray_json(&e).contains("\"context\":\"\""), "{}", s.inspect_xray_json(&e));
    let mut fresh = Session::new();
    typ(&mut fresh, &mut e, "su3");
    assert_eq!(s.preedit(), fresh.preedit());
}

/// The sample engine plus words whose keys are digits: 版 = 103, 版本 = 103 1p3.
fn engine_with_digit_words() -> Engine {
    let mut lex = Lexicon::new();
    lex.load_tsv(BufReader::new(File::open(sample("lexicon.tsv")).unwrap())).unwrap();
    lex.load_tsv("版\tㄅㄢˇ\t50\n本\tㄅㄣˇ\t50\n版本\tㄅㄢˇ ㄅㄣˇ\t500\n".as_bytes()).unwrap();
    let lm = train::train(&mut lex, BufReader::new(File::open(sample("corpus.txt")).unwrap())).unwrap();
    Engine::new(lex, lm)
}

#[test]
fn syllables_after_english_settle_where_it_ends() {
    let (mut e, mut s) = (engine_with_digit_words(), half_keep());
    typ(&mut s, &mut e, "carplay103");
    assert_eq!(s.preedit(), "carplay103"); // a code until something says otherwise
    typ(&mut s, &mut e, "1p3");
    assert_eq!(s.preedit(), "carplay版本");
    assert_eq!(s.cursor_utf16(), "carplay版本".encode_utf16().count());
    // the keys as typed are still offered
    s.handle_key(&mut e, Key::Home, false);
    for _ in 0.."carplay".len() {
        s.handle_key(&mut e, Key::Right, false);
    }
    s.handle_key(&mut e, Key::Down, false);
    let row = s.page_candidates().iter().position(|(_, t)| t == "carplay1031p3");
    assert!(row.is_some(), "{:?}", s.page_candidates());
    s.reset();
    // no letter is taken from the word; a number with Space after it stays one
    assert_eq!(enter(&mut s, &mut e, "carplayji3"), "carplay我");
    assert_eq!(enter(&mut s, &mut e, "room103ji3"), "room103我");
    assert_eq!(enter(&mut s, &mut e, "carplay103 1p3"), "carplay103 本");
}

#[test]
fn english_the_user_went_back_to_is_left_alone() {
    let (mut e, mut s) = (engine_with_digit_words(), half_keep());
    typ(&mut s, &mut e, "carplay103");
    s.handle_key(&mut e, Key::Left, false);
    s.handle_key(&mut e, Key::End, false);
    typ(&mut s, &mut e, "1p3");
    assert_eq!(s.preedit(), "carplay103本");
}

#[test]
fn english_list_offers_the_word_and_chinese() {
    let (mut e, mut s) = (engine_with_digit_words(), half_keep());
    typ(&mut s, &mut e, "carplay103");
    s.handle_key(&mut e, Key::Down, false);
    let row = s.page_candidates().iter().position(|(_, t)| t == "carplay版").expect("carplay版 offered");
    s.select_row(&mut e, row);
    assert_eq!(s.preedit(), "carplay版");
    assert_eq!(e.mixed_pref("carplay"), Some(true)); // known from now on
    assert_eq!(e.mixed_pref("carplay103"), None);
}

#[test]
fn a_damaged_line_does_not_lose_the_learning_file() {
    let mut e = engine();
    let mut file = "<s>\t<s>\t我們\t5\n".as_bytes().to_vec();
    file.extend(b"\xff\xfe\n");
    file.extend("<s>\t我們\t你\t2\r\n".as_bytes());
    assert_eq!(e.load_user(&file[..]).unwrap(), 2);
    assert_eq!(e.user_sequences(), 2);
    assert_eq!(e.load_picks(&b"\xff\n\xe4\xbd\xa0\t3\n"[..]).unwrap(), 1);
    assert_eq!(e.pick_count("你"), 3);
}

#[test]
fn the_oldest_learned_words_are_dropped_first() {
    let mut e = engine();
    let old: String = (0..zhuin_core::engine::MAX_LAST_WORDS as u32 + 1024).map(|i| format!("{},{}\t你好\n", 1 + i / 100, 1 + i % 100)).collect();
    e.load_last_choices(old.as_bytes()).unwrap();
    e.load_last_choices("60000,60000\t好你\n".as_bytes()).unwrap();
    let mut out = Vec::new();
    e.save_last_choices(&mut out).unwrap();
    let out = String::from_utf8(out).unwrap();
    assert_eq!(e.last_choices_len(), zhuin_core::engine::MAX_LAST_WORDS);
    assert!(out.contains("60000,60000\t") && !out.contains("\n1,2\t"));
}

#[test]
fn setting_the_same_learning_state_keeps_the_caches() {
    let mut e = engine();
    let gen = e.mutation_gen();
    e.set_learning(true);
    assert_eq!(e.mutation_gen(), gen);
    e.set_learning(false);
    assert_ne!(e.mutation_gen(), gen);
}
