//! Light-tone syllables typed with the character's own tone, doubled characters, built-in words.
use std::io::Cursor;
use zhuin_core::bopomofo::parse_reading;
use zhuin_core::{Engine, Lexicon, Lm};

fn engine(strict: bool) -> Engine {
    let tsv = "試試看\tㄕˋ ㄕ˙ ㄎㄢˋ\t5\n試\tㄕˋ\t50\n釋\tㄕˋ\t80\n看\tㄎㄢˋ\t100\n\
               上面\tㄕㄤˋ ㄇㄧㄢ˙\t20\n上\tㄕㄤˋ\t100\n麵\tㄇㄧㄢˋ\t200\n面\tㄇㄧㄢˋ\t10\n\
               特上\tㄊㄜˋ ㄕㄤˋ\t5\n特\tㄊㄜˋ\t30\n巴\tㄅㄚ\t30\n哈\tㄏㄚ\t30\n姆\tㄇㄨˇ\t5\n";
    let mut lex = Lexicon::new();
    lex.load_tsv(Cursor::new(tsv)).unwrap();
    lex.finalize();
    let lm = Lm::from_lexicon(&lex);
    let mut e = Engine::new(lex, lm);
    e.opts.light_tone_lenient = !strict;
    e
}

fn top(e: &Engine, z: &str) -> String {
    e.convert(&parse_reading(z), 1)[0].text.clone()
}

#[test]
fn doubled_character_typed_with_the_same_tone() {
    for strict in [false, true] {
        assert_eq!(top(&engine(strict), "ㄕˋ ㄕˋ ㄎㄢˋ"), "試試看", "strict={strict}");
    }
}

#[test]
fn light_tone_typed_with_the_characters_own_tone() {
    for strict in [false, true] {
        assert_eq!(top(&engine(strict), "ㄕㄤˋ ㄇㄧㄢˋ"), "上面", "strict={strict}");
    }
    // another tone than the character's own still needs "light tones with any tone"
    let strict = engine(true);
    assert_ne!(top(&strict, "ㄕㄤˋ ㄇㄧㄢˇ"), "上面");
}

#[test]
fn builtin_word_keeps_its_characters_together() {
    let mut e = engine(false);
    assert_eq!(e.add_builtin_words("# comment\n巴哈姆特\tㄅㄚ ㄏㄚ ㄇㄨˇ ㄊㄜˋ\n上\tㄕㄤˋ\n"), 1); // 上 is known
    assert_eq!(top(&e, "ㄅㄚ ㄏㄚ ㄇㄨˇ ㄊㄜˋ ㄕㄤˋ ㄇㄧㄢˋ"), "巴哈姆特上面");
}

#[test]
fn builtin_word_list_parses() {
    for l in zhuin_core::BUILTIN_WORDS.lines().filter(|l| !l.is_empty() && !l.starts_with('#')) {
        let (w, r) = l.split_once('\t').expect(l);
        assert_eq!(parse_reading(r).len(), w.chars().count(), "{l}");
    }
}

#[test]
fn tai_instead_of_tai_shown_once_in_the_list() {
    use zhuin_core::{Key, Session};
    let tsv = "臺北\tㄊㄞˊ ㄅㄟˇ\t50\n台北\tㄊㄞˊ ㄅㄟˇ\t10\n臺\tㄊㄞˊ\t50\n台\tㄊㄞˊ\t20\n抬\tㄊㄞˊ\t5\n北\tㄅㄟˇ\t50\n";
    let mut lex = Lexicon::new();
    lex.load_tsv(Cursor::new(tsv)).unwrap();
    lex.finalize();
    let lm = Lm::from_lexicon(&lex);
    let mut e = Engine::new(lex, lm);
    let mut s = Session::new();
    for c in "w961o3".chars() {
        s.handle_key(&mut e, Key::Char(c), false); // ㄊㄞˊ ㄅㄟˇ
    }
    assert_eq!(s.preedit(), "台北");
    s.handle_key(&mut e, Key::Down, false);
    let list: Vec<String> = s.page_candidates().into_iter().map(|(_, t)| t).collect();
    assert_eq!(list.iter().filter(|t| *t == "台北").count(), 1, "{list:?}");
    assert!(!list.iter().any(|t| t.contains('臺')), "{list:?}");
    s.handle_key(&mut e, Key::Esc, false);
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "台北");
    // switched off: the dictionary form
    let mut o = s.options().clone();
    o.tai = false;
    s.set_options(o);
    for c in "w961o3".chars() {
        s.handle_key(&mut e, Key::Char(c), false);
    }
    assert_eq!(s.preedit(), "臺北");
    // the lexicon finds either form
    assert!(e.lexicon().word_id("台").is_some());
    assert!(e.lexicon().word_id("臺北").is_some());
}

#[test]
fn user_word_edits_apply_on_reload() {
    let mut e = engine(false);
    let z = parse_reading("ㄊㄜˋ ㄕㄤˋ");
    e.reload_user_words("特尚\tㄊㄜˋ ㄕㄤˋ\n").unwrap();
    assert_eq!(e.convert(&z, 1)[0].text, "特尚");
    // the reading changed: the old one no longer gives the word
    e.reload_user_words("特尚\tㄊㄜˋ ㄕㄤ\n").unwrap();
    assert_ne!(e.convert(&z, 1)[0].text, "特尚");
    assert_eq!(e.convert(&parse_reading("ㄊㄜˋ ㄕㄤ"), 1)[0].text, "特尚");
    // deleted
    e.reload_user_words("").unwrap();
    assert!(!e.is_user_word("特尚"));
}
