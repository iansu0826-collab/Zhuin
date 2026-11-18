use std::fs::File;
use std::io::BufReader;
use std::path::PathBuf;
use zhuin_core::eval::{evaluate, load_cases};
use zhuin_core::{train, Engine, Lexicon};

fn sample(name: &str) -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../data/sample").join(name)
}

fn trained() -> Engine {
    let mut lex = Lexicon::new();
    lex.load_tsv(BufReader::new(File::open(sample("lexicon.tsv")).unwrap())).unwrap();
    let lm = train::train(&mut lex, BufReader::new(File::open(sample("corpus.txt")).unwrap())).unwrap();
    Engine::new(lex, lm)
}

#[test]
fn sample_eval_is_perfect_smoke_test() {
    let engine = trained();
    let cases = load_cases(BufReader::new(File::open(sample("test.tsv")).unwrap())).unwrap();
    let rep = evaluate(&engine, &cases, 5, false, false);
    assert_eq!(rep.skipped, 0);
    assert_eq!(rep.top1_sentences, rep.sentences);
}

#[test]
fn context_disambiguates_homophones() {
    let engine = trained();
    let r = zhuin_core::bopomofo::parse_reading("ㄓㄜˋ ㄕˋ ㄧˊ ㄍㄜˋ ㄘㄜˋ ㄕˋ");
    assert_eq!(engine.convert(&r, 1)[0].text, "這是一個測試");
}

#[test]
fn learning_changes_preference() {
    let mut engine = trained();
    let r = zhuin_core::bopomofo::parse_reading("ㄕˋ");
    let before = engine.convert(&r, 1)[0].text.clone();
    assert_ne!(before, "市");
    for _ in 0..20 {
        engine.learn(&["市"]);
    }
    assert_eq!(engine.convert(&r, 1)[0].text, "市");
}

#[test]
fn unknown_syllable_falls_back_to_bopomofo() {
    let engine = trained();
    let r = zhuin_core::bopomofo::parse_reading("ㄨㄛˇ ㄌㄩㄝˋ");
    let c = &engine.convert(&r, 1)[0];
    assert!(c.text.starts_with('我'));
    assert!(c.text.contains("ㄌㄩㄝˋ"));
}

#[test]
fn presegmented_corpus_matches_plain_on_sample() {
    // The same sentences, pre-segmented by spaces, must train and decode too.
    let mut lex = Lexicon::new();
    lex.load_tsv(BufReader::new(File::open(sample("lexicon.tsv")).unwrap())).unwrap();
    let seg = "我們 一起 去 吃飯\n這 是 一個 測試\n他 喜歡 看 電影 ， 明天 要 上班\n";
    let lm = train::train(&mut lex, seg.as_bytes()).unwrap();
    let engine = Engine::new(lex, lm);
    let r = zhuin_core::bopomofo::parse_reading("ㄓㄜˋ ㄕˋ ㄧˊ ㄍㄜˋ ㄘㄜˋ ㄕˋ");
    assert_eq!(engine.convert(&r, 1)[0].text, "這是一個測試");
}
