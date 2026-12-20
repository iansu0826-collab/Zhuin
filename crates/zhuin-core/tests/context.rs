//! Conversion in context: 他／她 from who is mentioned before, and readings that are never the
//! default (哪裡 for ㄋㄚˇ ㄌㄧˇ).
use std::io::Cursor;
use zhuin_core::bopomofo::parse_reading;
use zhuin_core::engine::bopomofo_to_stream_tokens;
use zhuin_core::{Engine, Key, Lexicon, Lm, Session};

fn engine() -> Engine {
    let tsv = "他\tㄊㄚ\t900\n她\tㄊㄚ\t100\n很\tㄏㄣˇ\t100\n好\tㄏㄠˇ\t100\n給\tㄍㄟˇ\t100\n\
               他說\tㄊㄚ ㄕㄨㄛ\t300\n說\tㄕㄨㄛ\t50\n其他\tㄑㄧˊ ㄊㄚ\t100\n他們\tㄊㄚ ㄇㄣ˙\t200\n她們\tㄊㄚ ㄇㄣ˙\t20\n\
               那裡\tㄋㄚˇ ㄌㄧˇ\t3000\n那裡\tㄋㄚˋ ㄌㄧˇ\t500\n哪裡\tㄋㄚˇ ㄌㄧˇ\t300\n哪裡\tㄋㄜˇ ㄌㄧˇ\t300\n那\tㄋㄚˋ\t100\n哪\tㄋㄚˇ\t50\n裡\tㄌㄧˇ\t50\n";
    let mut lex = Lexicon::new();
    lex.load_tsv(Cursor::new(tsv)).unwrap();
    lex.finalize();
    let lm = Lm::from_lexicon(&lex);
    Engine::new(lex, lm)
}

fn after(e: &Engine, before: &str, z: &str, pins: &[(usize, usize, String)]) -> String {
    let c = e.convert_best_in_context(&parse_reading(z), pins, false, &e.context_of(before)).unwrap();
    assert_eq!(c.text, c.segments.iter().map(|s| s.text.as_str()).collect::<String>());
    c.text
}

#[test]
fn pronoun_follows_who_was_mentioned() {
    let e = engine();
    assert_eq!(after(&e, "", "ㄊㄚ ㄏㄣˇ ㄏㄠˇ", &[]), "他很好");
    assert_eq!(after(&e, "我媽來了，", "ㄊㄚ ㄏㄣˇ ㄏㄠˇ", &[]), "她很好");
    assert_eq!(after(&e, "我爸來了，", "ㄊㄚ ㄏㄣˇ ㄏㄠˇ", &[]), "他很好");
    assert_eq!(after(&e, "我媽來了，", "ㄍㄟˇ ㄊㄚ", &[]), "給她");
    // inside a word the dictionary has only with 他
    assert_eq!(after(&e, "我媽來了，", "ㄊㄚ ㄕㄨㄛ ㄏㄣˇ ㄏㄠˇ", &[]), "她說很好");
    // not a person, or several
    assert_eq!(after(&e, "我媽來了，", "ㄑㄧˊ ㄊㄚ ㄏㄣˇ ㄏㄠˇ", &[]), "其他很好");
    assert_eq!(after(&e, "我媽來了，", "ㄊㄚ ㄇㄣ˙ ㄏㄣˇ ㄏㄠˇ", &[]), "他們很好");
}

#[test]
fn pronoun_chosen_by_the_user_stays() {
    let mut e = engine();
    assert_eq!(after(&e, "我媽來了，", "ㄊㄚ ㄏㄣˇ ㄏㄠˇ", &[(0, 1, "他".into())]), "他很好");
    e.add_user_word("他", parse_reading("ㄊㄚ"), 1.0);
    assert_eq!(after(&e, "我媽來了，", "ㄊㄚ ㄏㄣˇ ㄏㄠˇ", &[]), "他很好");
}

#[test]
fn toneless_pronoun_follows_who_was_mentioned() {
    let e = engine();
    let t = bopomofo_to_stream_tokens("ㄊㄚㄏㄣㄏㄠ");
    let top = |before: &str| e.convert_stream_best_in_context(&t, &[], false, &e.context_of(before)).unwrap().text;
    assert_eq!(top(""), "他很好");
    assert_eq!(top("我媽來了，"), "她很好");
}

#[test]
fn na_li_in_the_third_tone_is_where() {
    let mut e = engine();
    let top = |e: &Engine, z: &str| e.convert(&parse_reading(z), 5)[0].text.clone();
    assert_eq!(top(&e, "ㄋㄚˇ ㄌㄧˇ"), "那裡"); // what the dictionary counts say
    assert_eq!(e.demote_readings(zhuin_core::DEMOTED_READINGS), 1);
    assert_eq!(top(&e, "ㄋㄚˇ ㄌㄧˇ"), "哪裡");
    assert_eq!(top(&e, "ㄋㄚˋ ㄌㄧˇ"), "那裡"); // the other reading is unchanged
    // still in the list, and the default once the user picked it
    assert!(e.convert(&parse_reading("ㄋㄚˇ ㄌㄧˇ"), 5).iter().any(|c| c.text == "那裡"));
    e.record_last_word(&parse_reading("ㄋㄚˇ ㄌㄧˇ"), "那裡");
    assert_eq!(top(&e, "ㄋㄚˇ ㄌㄧˇ"), "那裡");
}

fn typ(s: &mut Session, e: &mut Engine, keys: &str) {
    for c in keys.chars() {
        s.handle_key(e, Key::Char(c), false);
    }
}

#[test]
fn typed_pronoun_follows_the_document() {
    let mut e = engine();
    for (before, want) in [("我媽來了，", "她很好"), ("我爸來了，", "他很好"), ("", "他很好")] {
        let mut s = Session::new();
        s.set_context(&e, before);
        typ(&mut s, &mut e, "w8 cp3cl3");
        assert_eq!(s.preedit(), want, "{before}");
    }
}
