use std::fs::File;
use std::io::{BufReader, Write};
use std::path::PathBuf;
use std::sync::Arc;
use zhuin_core::bopomofo::parse_reading;
use zhuin_core::lm::{Backing, Lm, LmBuilder, Prune};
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

// ---------------------------------------------------------------- 0.21.1 regression additions

/// Characters of the tiny test vocabulary (the sample lexicon plus a few extra).
const MINI_CHARS: &str = "我你他好嗎愛礙台抬灣彎今天添氣器汽很們一以意義起去趣吃飯這是事市式試個測注音輸入法髮方便喜歡金的了在有人大中";

/// Build a tiny but structurally valid `ZLM1` model (deterministic pseudo-random int8 weights)
/// plus its `vocab.tsv`, following the layout read by `ZlmScorer::from_data`.
fn mini_zlm(max_seq_len: u32) -> (Vec<u8>, String) {
    let chars: Vec<char> = MINI_CHARS.chars().collect();
    let vocab_size = 3 + chars.len();
    let (n_layer, d_model, n_head, d_ff) = (2usize, 32usize, 4usize, 48usize);
    let mut vocab = String::from("0\t<pad>\n1\t<bos>\n2\t<unk>\n");
    for (i, c) in chars.iter().enumerate() {
        vocab.push_str(&format!("{}\t{}\n", i + 3, c));
    }
    let mut buf = vec![0u8; 64];
    buf[0..4].copy_from_slice(b"ZLM1");
    let put = |b: &mut Vec<u8>, off: usize, v: u32| b[off..off + 4].copy_from_slice(&v.to_le_bytes());
    put(&mut buf, 4, 1);
    put(&mut buf, 8, vocab_size as u32);
    put(&mut buf, 12, n_layer as u32);
    put(&mut buf, 16, d_model as u32);
    put(&mut buf, 20, n_head as u32);
    put(&mut buf, 24, d_ff as u32);
    put(&mut buf, 28, max_seq_len);
    put(&mut buf, 32, 0); // pad
    buf[36..40].copy_from_slice(&10000.0f32.to_le_bytes());
    buf[40..44].copy_from_slice(&1e-5f32.to_le_bytes());
    put(&mut buf, 44, 1 | (2 << 16)); // bos=1, unk=2
    let mut seed = 0x9E37_79B9_7F4A_7C15u64;
    let mut next = move || {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        seed
    };
    let align = |b: &mut Vec<u8>| {
        while b.len() % 64 != 0 {
            b.push(0);
        }
    };
    let f32s = |b: &mut Vec<u8>, n: usize, v: f32| {
        align(b);
        for _ in 0..n {
            b.extend_from_slice(&v.to_le_bytes());
        }
    };
    let mut qmat = |b: &mut Vec<u8>, rows: usize, cols: usize| {
        align(b);
        for _ in 0..rows * cols {
            let v = (next() % 255) as i32 - 127; // symmetric [-127, 127]
            b.push(v as i8 as u8);
        }
        align(b);
        for _ in 0..rows {
            b.extend_from_slice(&0.004f32.to_le_bytes());
        }
    };
    qmat(&mut buf, vocab_size, d_model);
    for _ in 0..n_layer {
        f32s(&mut buf, d_model, 1.0);
        for _ in 0..4 {
            qmat(&mut buf, d_model, d_model);
        }
        f32s(&mut buf, d_model, 1.0);
        qmat(&mut buf, d_ff, d_model);
        qmat(&mut buf, d_ff, d_model);
        qmat(&mut buf, d_model, d_ff);
    }
    f32s(&mut buf, d_model, 1.0);
    (buf, vocab)
}

#[test]
fn mini_zlm_model_loads() {
    let (bytes, vocab) = mini_zlm(32);
    let s = ZlmScorer::from_bytes(bytes, &vocab).expect("mini ZLM1 must load");
    let lp = s.score_texts(&["今天", "金天"]);
    assert_eq!(lp.len(), 2);
    assert!(lp.iter().all(|v| v.is_finite() && *v < 0.0), "{lp:?}");
}

/// The cross-call incremental prefix KV cache must give exactly the scores of a cold pass:
/// growing input, backspace, edits in the middle, a context longer than the model window, and
/// switching context back and forth.
#[test]
fn zlm_incremental_kv_cache_matches_cold_pass() {
    let (bytes, vocab) = mini_zlm(32);
    let warm = ZlmScorer::from_bytes(bytes.clone(), &vocab).unwrap();
    let cold = ZlmScorer::from_bytes(bytes, &vocab).unwrap();
    let long_ctx: String = "我們今天一起去吃飯這個測試很方便".repeat(4); // 64 chars > window (32)
    let steps: Vec<(&str, Vec<&str>)> = vec![
        ("", vec!["今", "金"]),
        ("", vec!["今天", "金天"]),
        ("", vec!["今天天", "今天添"]),
        ("", vec!["今天天氣", "今天添器", "金天天氣"]),
        ("", vec!["今天天"]), // backspace
        ("", vec!["今添天氣很好", "今天天氣很好"]), // edit in the middle
        ("我們", vec!["一起去", "以起去"]),
        ("我們一起", vec!["去吃飯", "趣吃飯"]),
        (long_ctx.as_str(), vec!["今天", "金天"]),
        (long_ctx.as_str(), vec!["今天天氣", "今天添器"]),
        ("", vec!["今天天氣"]), // back to no context
        ("我們", vec!["一起去"]),
    ];
    for (i, (ctx, texts)) in steps.iter().enumerate() {
        let a = warm.score_texts_with_prefix(ctx, texts);
        cold.clear_kv_cache();
        let b = cold.score_texts_with_prefix(ctx, texts);
        assert_eq!(a.len(), b.len());
        for (x, y) in a.iter().zip(&b) {
            assert!((x - y).abs() < 1e-4, "step {i} ({ctx:?}, {texts:?}): warm {x} vs cold {y}");
        }
    }
}

/// Turning neural reranking off must also turn it off in the X-Ray report (the loaded model
/// stays in its `OnceLock`, so the report must check `use_rerank` too).
#[test]
fn xray_respects_use_rerank_toggle() {
    let mut e = engine();
    let (bytes, vocab) = mini_zlm(32);
    let scorer = ZlmScorer::from_bytes(bytes, &vocab).unwrap();
    assert!(e.rerank.set(zhuin_core::rerank::Rerank::new(Box::new(scorer))).is_ok());
    e.use_rerank = true;
    let mut s = Session::new();
    typ(&mut s, &mut e, "w96j0 "); // ㄊㄞˊ ㄨㄢ: 台灣 / 抬灣 / 台彎 ...
    let on = s.inspect_xray_json(&e);
    assert!(on.contains("\"neural_enabled\":true") && on.contains("\"neural_loaded\":true"), "{on}");
    assert!(!on.contains("\"neural_top\":[]"), "rerank on: neural_top expected: {on}");

    e.use_rerank = false;
    let off = s.inspect_xray_json(&e);
    assert!(off.contains("\"neural_enabled\":false"), "{off}");
    assert!(off.contains("\"neural_top\":[]"), "rerank off: neural_top must be empty: {off}");
    assert!(off.contains("\"flipped\":false"), "rerank off: no flip may be reported: {off}");
    assert!(!off.contains("ZLM1 翻盤"), "{off}");
}

fn assert_utf16_boundary(text: &str, pos: usize, what: &str) {
    let units: Vec<u16> = text.encode_utf16().collect();
    assert!(pos <= units.len(), "{what}: {pos} beyond {text:?}");
    if pos > 0 && pos < units.len() {
        assert!(!(0xDC00..=0xDFFF).contains(&units[pos]), "{what}: {pos} splits a surrogate pair in {text:?}");
    }
}

/// Characters outside the BMP (CJK Extension B) take two UTF-16 units: the caret, the
/// selection and the cursor word handed to TSF must never fall inside a surrogate pair.
#[test]
fn utf16_cursor_selection_and_word_with_surrogate_pairs() {
    let mut e = engine();
    assert!(e.add_user_word("𠀀試", parse_reading("ㄘㄜˋ ㄕˋ"), 50000.0));
    let mut s = Session::new();
    s.set_options(Options { select_to_word: true, ..Options::default() });
    typ(&mut s, &mut e, "su3hk4g4cl3"); // 你 𠀀試 好
    let pre = s.preedit().to_string();
    assert!(pre.contains('𠀀'), "user word with an Ext-B character expected: {pre:?}");
    assert_eq!(s.cursor_utf16(), pre.encode_utf16().count());
    for step in 0..6 {
        s.handle_key(&mut e, Key::Left, step % 2 == 1); // plain and Shift+Left
        let pre = s.preedit().to_string();
        assert_utf16_boundary(&pre, s.cursor_utf16(), "cursor");
        if let Some((a, b)) = s.selection_utf16() {
            assert!(a <= b);
            assert_utf16_boundary(&pre, a, "selection start");
            assert_utf16_boundary(&pre, b, "selection end");
        }
        if let Some((a, b)) = s.cursor_word_utf16() {
            assert!(a <= b);
            assert_utf16_boundary(&pre, a, "cursor word start");
            assert_utf16_boundary(&pre, b, "cursor word end");
        }
    }
    s.handle_key(&mut e, Key::Enter, false);
    assert!(s.take_commit().contains('𠀀'));
}

/// Toneless mode with every fuzzy sound and typo tolerance on, 40 ambiguous keys in a row:
/// no panic, the buffer stays consistent, and each key stays well within interactive time.
#[test]
fn toneless_worst_case_ambiguity_stays_bounded() {
    let mut e = engine();
    e.opts.fuzzy = zhuin_core::engine::FUZZY_EN_ENG
        | zhuin_core::engine::FUZZY_ZH_Z
        | zhuin_core::engine::FUZZY_CH_C
        | zhuin_core::engine::FUZZY_SH_S;
    e.opts.typo = true;
    let mut s = Session::new();
    s.set_options(Options { toneless: true, ..Options::default() });
    let keys = "jiujiujiugjigjiwuwuwuruprupyhyhgngnjijiji";
    let mut worst = std::time::Duration::ZERO;
    for c in keys.chars() {
        let t = std::time::Instant::now();
        s.handle_key(&mut e, Key::Char(c), false);
        worst = worst.max(t.elapsed());
        assert_utf16_boundary(s.preedit(), s.cursor_utf16(), "cursor");
    }
    assert!(!s.preedit().is_empty());
    let _ = s.inspect_xray_json(&e);
    assert!(worst < std::time::Duration::from_millis(1500), "worst key took {worst:?}");
    s.handle_key(&mut e, Key::Enter, false);
    assert!(!s.take_commit().is_empty());
}

/// An extra reading of a known character (妮 ㄋㄧ, missing from the dictionary) makes its keys a
/// real first-tone syllable: after Chinese, `su` + Space types the character instead of keeping
/// "su" as English, and the English word is still offered in the candidate list.
#[test]
fn extra_reading_makes_short_keys_chinese() {
    let mut e = engine();
    let mut s = Session::new();
    s.set_options(Options { mixed_english: true, ..Options::default() });
    typ(&mut s, &mut e, "su3su ");
    assert!(s.preedit().contains("su"), "without the reading `su ` stays English: {:?}", s.preedit());
    s.reset();

    assert_eq!(e.add_extra_readings("# comment\n你\tㄋㄧ\n你\tㄋㄧ\n不在詞典裡\tㄅㄨˋ ㄗㄞˋ ㄘˊ ㄉㄧㄢˇ ㄌㄧˇ\n你\tㄋㄧ ㄋㄧ\n"), 1);
    assert_eq!(e.add_extra_readings("你\tㄋㄧ\n"), 0, "an existing reading is not added twice");
    typ(&mut s, &mut e, "su3su ");
    assert_eq!(s.preedit(), "你你");
    s.handle_key(&mut e, Key::Enter, false);
    assert_eq!(s.take_commit(), "你你");
    // The original reading keeps working.
    typ(&mut s, &mut e, "su3");
    assert_eq!(s.preedit(), "你");
}

/// 欸 counted nearly always as ㄞ, and 按 (ㄢˋ, typed with the key next to the one for ㄟ) far
/// more common, as in the trained model.
fn exact_or_typo_engine() -> Engine {
    let mut lex = Lexicon::new();
    for (word, reading, count) in [
        ("欸", "ㄞ", 5500.0),
        ("欸", "ㄟˋ", 1.0),
        ("按", "ㄢˋ", 50_000.0),
        ("愛", "ㄞˋ", 90_000.0),
        ("讚", "ㄗㄢˋ", 20_000.0),
        ("在", "ㄗㄞˋ", 9_000_000.0),
        ("對", "ㄉㄨㄟˋ", 400_000.0),
        ("對岸", "ㄉㄨㄟˋ ㄢˋ", 40_000.0),
        ("你", "ㄋㄧˇ", 500_000.0),
        ("好", "ㄏㄠˇ", 500_000.0),
    ] {
        lex.add(word, parse_reading(reading), count);
    }
    lex.finalize();
    // The word-frequency prior is what short inputs weigh more (its mass comes from the corpus).
    let mut prior = lex.word_totals().to_vec();
    prior.resize(lex.num_words(), 0.0);
    let mut lm = LmBuilder::new();
    let id = |w: &str| lex.exact_word_id(w).unwrap();
    lm.add_clause(&[id("你"), id("好")]);
    lm.set_prior(prior, 1e6);
    let lm = lm.build(&lex, Prune::default());
    let mut e = Engine::new(lex, lm);
    e.opts.typo = true;
    e
}

/// With adjacent-key typos on, a correctly typed syllable keeps its own character even when a
/// far more common one is one key away (ㄗㄢˋ 讚 became 在); a syllable that does not exist as
/// typed is still corrected.
#[test]
fn typed_syllable_wins_over_a_common_neighbour() {
    let mut e = exact_or_typo_engine();
    let mut s = Session::new();
    for (keys, want) in [("y04", "讚"), ("y94", "在"), ("04", "按"), ("94", "愛"), ("du3cl3", "你好")] {
        s.reset();
        typ(&mut s, &mut e, keys);
        assert_eq!(s.preedit(), want, "{keys}");
    }
}

/// A reading that is there but hardly ever counted (欸 ㄟˋ) is raised to a fixed share, once, and
/// its syllable is no longer taken for a typo of a neighbour, whose words stay on offer.
#[test]
fn extra_reading_raises_a_rare_one() {
    let mut e = exact_or_typo_engine();
    let share = |e: &Engine| {
        let id = e.lex.exact_word_id("欸").unwrap();
        e.lex.entry(e.lex.find_entry(id, &parse_reading("ㄟˋ")).unwrap()).lp_reading.exp()
    };
    assert!(share(&e) < 0.001);
    assert_eq!(e.add_extra_readings("欸\tㄟˋ\n"), 1);
    assert!((share(&e) - zhuin_core::engine::RARE_READING_SHARE).abs() < 1e-6, "{}", share(&e));
    assert_eq!(e.add_extra_readings("欸\tㄟˋ\n"), 0, "raised only once");
    let mut s = Session::new();
    for (keys, want) in [("o4", "欸"), ("2jo4o4", "對欸"), ("o4o4", "欸欸"), ("04", "按"), ("2jo404", "對岸")] {
        s.reset();
        typ(&mut s, &mut e, keys);
        assert_eq!(s.preedit(), want, "{keys}");
    }
    let typed = parse_reading("ㄟˋ");
    assert!(e.word_candidates(&typed, 0, &e.context_of("")).iter().any(|c| c.1 == "按"));
}
