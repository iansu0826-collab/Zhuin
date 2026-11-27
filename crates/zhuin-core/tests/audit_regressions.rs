use std::fs::File;
use std::io::{BufReader, Write};
use std::path::PathBuf;
use std::sync::Arc;
use zhuin_core::bopomofo::parse_reading;
use zhuin_core::lm::{Backing, Lm};
use zhuin_core::session::Options;
use zhuin_core::zlm::ZlmScorer;
use zhuin_core::{emoji, model, train, Engine, Key, Lexicon, Session};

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
fn malformed_model_and_lm_bytes_fail_cleanly_without_panic() {
    // 1. Huge lexicon length / overflow in model.bin header (ZHN3 + u64 lex_len)
    let mut bad_hdr = Vec::new();
    bad_hdr.extend_from_slice(b"ZHN3");
    bad_hdr.extend_from_slice(&u64::MAX.to_le_bytes());
    assert!(model::open_bytes(bad_hdr).is_err());

    // 2. Huge string/entry count inside lexicon section (OOM guard)
    let mut bad_lex = Vec::new();
    let mut lex_body = Vec::new();
    lex_body.extend_from_slice(&0x7FFF_FFFFu32.to_le_bytes()); // huge n_strings
    bad_lex.extend_from_slice(b"ZHN3");
    bad_lex.extend_from_slice(&(lex_body.len() as u64).to_le_bytes());
    bad_lex.extend_from_slice(&lex_body);
    assert!(model::open_bytes(bad_lex).is_err());

    // 3. Invalid syllable raw bits + NaN weight in lexicon section
    let mut bad_syl = Vec::new();
    let mut lex_body2 = Vec::new();
    lex_body2.extend_from_slice(&3u32.to_le_bytes()); // n_strings = 3 (<s>, <unk>, 你)
    for w in ["<s>", "<unk>", "你"] {
        lex_body2.extend_from_slice(&(w.len() as u32).to_le_bytes());
        lex_body2.extend_from_slice(w.as_bytes());
    }
    lex_body2.extend_from_slice(&1u32.to_le_bytes()); // 1 entry
    lex_body2.extend_from_slice(&2u32.to_le_bytes()); // word_id = 2
    lex_body2.extend_from_slice(&f64::NAN.to_le_bytes()); // NaN count
    lex_body2.push(1u8); // reading len = 1
    lex_body2.extend_from_slice(&0xFFFFu16.to_le_bytes()); // invalid raw syllable
    bad_syl.extend_from_slice(b"ZHN3");
    bad_syl.extend_from_slice(&(lex_body2.len() as u64).to_le_bytes());
    bad_syl.extend_from_slice(&lex_body2);
    assert!(model::open_bytes(bad_syl).is_err());

    // 4. Lm::open with out-of-bounds offset table
    let mut bad_lm = vec![0u8; 64];
    bad_lm[0..4].copy_from_slice(b"ZLM2");
    bad_lm[4..8].copy_from_slice(&10u32.to_le_bytes());
    bad_lm[8..12].copy_from_slice(&10u32.to_le_bytes());
    bad_lm[12..16].copy_from_slice(&10u32.to_le_bytes());
    let len = bad_lm.len();
    assert!(Lm::open(Arc::new(Backing::Owned(bad_lm)), 0, len).is_err());
}

#[test]
fn malformed_zlm_header_fails_cleanly() {
    let dir = std::env::temp_dir().join(format!("zhuin_bad_zlm_{}", std::process::id()));
    let _ = std::fs::create_dir_all(&dir);
    let zlm_path = dir.join("rerank.zlm");
    let vocab_path = dir.join("vocab.tsv");
    std::fs::write(&vocab_path, "0\t<pad>\n1\t<bos>\n2\t<unk>\n3\t你\n").unwrap();

    // Oversized d_model / n_layer / vocab_size should return Err, never panic or OOM.
    let mut hdr = vec![0u8; 64];
    hdr[0..4].copy_from_slice(b"ZLM1");
    hdr[4..8].copy_from_slice(&1u32.to_le_bytes()); // version
    hdr[8..12].copy_from_slice(&100_000u32.to_le_bytes()); // vocab_size > limit
    hdr[12..16].copy_from_slice(&1000u32.to_le_bytes()); // n_layer > limit
    hdr[16..20].copy_from_slice(&100_000u32.to_le_bytes()); // d_model > limit
    hdr[20..24].copy_from_slice(&100_000u32.to_le_bytes()); // n_head
    hdr[24..28].copy_from_slice(&100_000u32.to_le_bytes()); // d_ff
    hdr[28..32].copy_from_slice(&100_000u32.to_le_bytes()); // max_seq_len
    let mut f = File::create(&zlm_path).unwrap();
    f.write_all(&hdr).unwrap();
    drop(f);

    assert!(ZlmScorer::load_files(&zlm_path, &vocab_path).is_err());
    let _ = std::fs::remove_dir_all(&dir);
}

#[test]
fn emoji_lookup_normalizes_tai_variant() {
    let a = emoji::lookup("台灣");
    let b = emoji::lookup("臺灣");
    assert!(!a.is_empty());
    assert_eq!(a, b);
}

#[test]
fn user_words_reload_and_remove_cleanly() {
    let mut e = engine();
    assert!(e.add_user_word("班詞", parse_reading("ㄅㄢ ㄘˊ"), 20000.0));
    assert!(e.has_user_words());
    assert!(e.is_user_word("班詞"));

    let mut s = Session::new();
    typ(&mut s, &mut e, "10 h6"); // ㄅㄢ ㄘˊ
    assert_eq!(s.preedit(), "班詞");
    s.reset();

    // Retain empty set -> custom word removed cleanly.
    e.retain_user_words(&std::collections::HashSet::new());
    assert!(!e.is_user_word("班詞"));
    assert!(!e.has_user_words());
}

#[test]
fn short_or_empty_select_keys_and_empty_quick_text_never_panic() {
    let (mut e, mut s) = (engine(), Session::new());

    // Empty select_keys falls back safely to defaults.
    s.set_options(Options { select_keys: Vec::new(), per_page: 5, ..Options::default() });
    assert!(!s.options().select_keys.is_empty());

    // Short select_keys (2 chars) works across normal candidates, grid, and symbol menu.
    s.set_options(Options { select_keys: vec!['1', '2'], per_page: 2, ..Options::default() });
    typ(&mut s, &mut e, "su3");
    s.handle_key(&mut e, Key::Down, false);
    assert!(s.is_choosing());
    s.toggle_grid(&mut e); // grid with < 6 select keys
    assert!(s.grid_cols() > 0);
    s.handle_key(&mut e, Key::Char('9'), false); // out-of-range key must not panic
    s.handle_key(&mut e, Key::Esc, false);
    s.reset();

    // Symbol menu + set_quick_text(vec![]) while viewing quick-text category must not panic.
    s.set_quick_text(vec!["sig\t測試簽名".to_string()]);
    s.handle_key(&mut e, Key::Char('`'), false);
    assert!(s.is_choosing());
    for _ in 0..12 {
        s.handle_key(&mut e, Key::Down, false);
    }
    s.handle_key(&mut e, Key::Enter, false);
    // Clearing quick text mid-menu must clamp cleanly without panic.
    s.set_quick_text(Vec::new());
    s.handle_key(&mut e, Key::Down, false);
    s.handle_key(&mut e, Key::Enter, false);
    s.reset();
}

#[test]
fn cand_menu_set_options_per_page_does_not_underflow() {
    let (mut e, mut s) = (engine(), Session::new());
    typ(&mut s, &mut e, "su3");
    s.handle_key(&mut e, Key::Down, false);
    assert!(s.open_candidate_menu(&mut e, 0));
    // Shrinking per_page while candidate context menu is open must not underflow/panic.
    s.set_options(Options { per_page: 3, ..s.options().clone() });
    assert!(s.is_choosing());
    let _ = s.page_candidates().len();
    s.handle_key(&mut e, Key::Down, false);
    s.handle_key(&mut e, Key::Esc, false);
}

#[test]
fn half_width_auto_pair_steps_over_closing_bracket() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { full_width: false, auto_pair: true, ..Options::default() });
    // US keyboard: Shift+9 -> '(' inserts "()" in buffer; Enter commits with caret inside (-1) and sets outside_close.
    assert!(s.handle_key(&mut e, Key::Char('9'), true));
    assert_eq!(s.preedit(), "()");
    assert!(s.handle_key(&mut e, Key::Enter, false));
    assert_eq!(s.take_commit(), "()");
    assert_eq!(s.take_caret_move(), -1);
    // Idle in half-width mode: closing ')' (Shift+0) must be handled and emit step-over (+1).
    assert!(s.would_handle(Key::Char('0'), true));
    assert!(s.handle_key(&mut e, Key::Char('0'), true));
    assert_eq!(s.take_commit(), ")");
    assert_eq!(s.take_caret_move(), 1);
}

#[test]
fn ctrl_key_closes_open_menus_and_steps_over_closer() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { auto_pair: true, ..Options::default() });
    // Open Chinese bracket pair via Ctrl+[ and commit default 「」
    assert!(s.ctrl_key(&mut e, '[', false));
    assert!(s.is_choosing());
    // Pressing Ctrl+, while bracket menu is open must close the menu cleanly without leaving stale state.
    assert!(s.ctrl_key(&mut e, ',', false));
    assert!(!s.is_choosing());
    let _ = s.take_commit();
}

#[test]
fn off_page_select_key_does_not_select_invalid_item() {
    let (mut e, mut s) = (engine(), Session::new());
    // Add homophones so `su3` has >= 5 candidates (2 pages at per_page = 3).
    for w in ["擬", "旎", "禰", "鯢", "薿"] {
        e.add_user_word(w, parse_reading("ㄋㄧˇ"), 100.0);
    }
    s.set_options(Options { per_page: 3, ..Options::default() });
    typ(&mut s, &mut e, "su3");
    s.handle_key(&mut e, Key::Down, false);
    assert!(s.is_choosing());
    assert!(s.page_count() >= 2, "need at least 2 pages to test off-page select key");
    let first_page_items: Vec<String> = s.page_candidates().into_iter().map(|(_, t)| t.to_string()).collect();
    s.handle_key(&mut e, Key::PageDown, false);
    let page2_cand = s.page_candidates().get(1).map(|(_, t)| t.to_string());
    s.handle_key(&mut e, Key::PageUp, false);
    // Pressing '5' on page 1 must NOT pick page2_cand.
    s.handle_key(&mut e, Key::Char('5'), false);
    if let Some(p2) = page2_cand {
        if !first_page_items.contains(&p2) {
            assert_ne!(s.preedit(), p2, "off-page select key '5' must not pick a candidate from page 2");
        }
    }
}

#[test]
fn toneless_numbers_starting_with_7_and_prefix_light_tone() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { toneless: true, numbers: true, ..Options::default() });

    // '7' followed by digits should form number "73", "77", and '7 ' -> "7" cleanly.
    typ(&mut s, &mut e, "73");
    assert_eq!(s.preedit(), "73");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "73");

    typ(&mut s, &mut e, "77");
    assert_eq!(s.preedit(), "77");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "77");

    typ(&mut s, &mut e, "7 ");
    assert_eq!(s.preedit(), "7");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "7");

    // Prefix light tone in toneless mode: ˙ㄉㄜ + Space -> 的 (light tone)
    typ(&mut s, &mut e, "72k ");
    assert!(!s.preedit().is_empty());
    s.handle_key(&mut e, Key::Enter, false);
    let out = s.take_commit();
    assert!(!out.is_empty());
}

#[test]
fn numbers_work_when_mixed_english_is_disabled() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { mixed_english: false, numbers: true, ..Options::default() });
    typ(&mut s, &mut e, "2025");
    assert_eq!(s.preedit(), "2025");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "2025");
}

#[test]
fn reset_clears_selection_anchor_and_clear_history_is_safe() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { select_to_word: true, ..Options::default() });
    typ(&mut s, &mut e, "su3cl3");
    s.handle_key(&mut e, Key::Left, true); // select last char
    assert!(s.selection_utf16().is_some());
    s.reset();
    assert!(s.selection_utf16().is_none());
    typ(&mut s, &mut e, "su3cl3");
    assert!(s.selection_utf16().is_none());
    s.clear_history();
}

#[test]
fn oov_english_not_auto_persisted_on_plain_commit() {
    let (mut e, mut s) = (engine(), Session::new());
    s.set_options(Options { mixed_english: true, ..Options::default() });
    typ(&mut s, &mut e, "xyzzyplugh");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "xyzzyplugh");
    // Unselected OOV English word must NOT be persisted to picks.
    assert!(e.take_unsaved_picks().is_empty());
}
