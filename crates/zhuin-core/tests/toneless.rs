use zhuin_core::bopomofo::parse_reading;
use zhuin_core::engine::Engine;
use zhuin_core::lexicon::Lexicon;
use zhuin_core::lm::LmBuilder;
use zhuin_core::session::{Key, Session};

fn build_engine() -> Engine {
    let mut lex = Lexicon::new();
    let entries: &[(&str, &str, f64)] = &[
        // Sentences & common words
        ("今天", "ㄐㄧㄣ ㄊㄧㄢ", 5000.0),
        ("今", "ㄐㄧㄣ", 500.0),
        ("天", "ㄊㄧㄢ", 3000.0),
        ("天氣", "ㄊㄧㄢ ㄑㄧˋ", 4000.0),
        ("氣", "ㄑㄧˋ", 800.0),
        ("很好", "ㄏㄣˇ ㄏㄠˇ", 5000.0),
        ("很", "ㄏㄣˇ", 4000.0),
        ("好", "ㄏㄠˇ", 4000.0),
        ("你好", "ㄋㄧˇ ㄏㄠˇ", 5000.0),
        ("你", "ㄋㄧˇ", 3000.0),
        ("好用", "ㄏㄠˇ ㄩㄥˋ", 3000.0),
        ("用", "ㄩㄥˋ", 1000.0),
        // Ambiguous boundaries
        ("是", "ㄕˋ", 10000.0),
        ("詩", "ㄕ", 400.0),
        ("師", "ㄕ", 400.0),
        ("說", "ㄕㄨㄛ", 6000.0),
        ("我", "ㄨㄛˇ", 10000.0),
        ("我們", "ㄨㄛˇ ˙ㄇㄣ", 9000.0),
        ("們", "˙ㄇㄣ", 500.0),
        ("未來", "ㄨㄟˋ ㄌㄞˊ", 5000.0),
        ("水", "ㄕㄨㄟˇ", 2000.0),
        ("來", "ㄌㄞˊ", 3000.0),
        ("意料", "ㄧˋ ㄌㄧㄠˋ", 3000.0),
        ("之外", "ㄓ ㄨㄞˋ", 4000.0),
        ("拽", "ㄓㄨㄞˋ", 20.0),
        ("十萬", "ㄕˊ ㄨㄢˋ", 4000.0),
        ("人", "ㄖㄣˊ", 8000.0),
        ("栓", "ㄕㄨㄢ", 30.0),
        ("不是", "ㄅㄨˊ ㄕˋ", 8000.0),
        ("不", "ㄅㄨˋ", 8000.0),
        ("要", "ㄧㄠˋ", 8000.0),
        ("電子", "ㄉㄧㄢˋ ㄗˇ", 5000.0),
        ("菸", "ㄧㄢ", 2000.0),
        ("煙", "ㄧㄢ", 1500.0),
        ("第二", "ㄉㄧˋ ㄦˋ", 5000.0),
        ("輛", "ㄌㄧㄤˋ", 2000.0),
        // English collision Chinese words
        ("黑貓", "ㄏㄟ ㄇㄠ", 3000.0),
        ("即使", "ㄐㄧˊ ㄕˇ", 4000.0),
        // Mixed uppercase / numbers / light tone
        ("我想", "ㄨㄛˇ ㄒㄧㄤˇ", 6000.0),
        ("買", "ㄇㄞˇ", 4000.0),
        ("年", "ㄋㄧㄢˊ", 5000.0),
        ("塊", "ㄎㄨㄞˋ", 4000.0),
        ("上班", "ㄕㄤˋ ㄅㄢ", 5000.0),
        ("上", "ㄕㄤˋ", 4000.0),
        ("班", "ㄅㄢ", 1000.0),
        ("嗎", "˙ㄇㄚ", 5000.0),
        ("媽", "ㄇㄚ", 2000.0),
        ("提", "ㄊㄧˊ", 1000.0),
        ("案", "ㄢˋ", 1000.0),
        ("提案", "ㄊㄧˊ ㄢˋ", 4000.0),
        ("再", "ㄗㄞˋ", 3000.0),
        ("再次", "ㄗㄞˋ ㄘˋ", 4000.0),
        ("測試", "ㄘㄜˋ ㄕˋ", 4000.0),
        ("一", "ㄧ", 8000.0),
        ("個", "˙ㄍㄜ", 9000.0),
        ("一個", "ㄧˊ ˙ㄍㄜ", 8000.0),
        ("書", "ㄕㄨ", 3000.0),
    ];
    for &(w, r, c) in entries {
        lex.add(w, parse_reading(r), c);
    }
    lex.finalize();

    let mut b = LmBuilder::new();
    let corpus: &[(&[&str], f64)] = &[
        (&["今天", "天氣", "很好"], 200.0),
        (&["是", "我們"], 300.0),
        (&["是", "未來"], 250.0),
        (&["意料", "之外"], 250.0),
        (&["十萬", "人"], 250.0),
        (&["不是", "要"], 250.0),
        (&["電子", "菸"], 250.0),
        (&["第二", "輛"], 250.0),
        (&["我想", "買"], 200.0),
        (&["再次", "提案"], 200.0),
        (&["是", "我"], 120.0),
        (&["說"], 200.0),
        (&["媽"], 100.0),
        (&["嗎"], 100.0),
        (&["你好"], 200.0),
        (&["好用"], 200.0),
        (&["黑貓"], 150.0),
        (&["即使"], 150.0),
        (&["上班"], 200.0),
        (&["測試"], 200.0),
        (&["年"], 150.0),
        (&["塊"], 150.0),
    ];
    for &(sent, n) in corpus {
        let ids: Vec<u32> = sent.iter().filter_map(|w| lex.word_id(w)).collect();
        for _ in 0..(n as usize) {
            b.add_clause(&ids);
        }
    }
    let lm = b.build(&lex, Default::default());
    Engine::new(lex, lm)
}

fn toneless_session() -> Session {
    let mut s = Session::new();
    let mut o = s.options().clone();
    o.toneless = true;
    s.set_options(o);
    s
}

fn type_str(s: &mut Session, eng: &mut Engine, keys: &str) {
    for c in keys.chars() {
        let shift = c.is_ascii_uppercase();
        s.handle_key(eng, Key::Char(c.to_ascii_lowercase()), shift);
    }
}

fn type_and_commit(s: &mut Session, eng: &mut Engine, keys: &str) -> String {
    type_str(s, eng, keys);
    s.handle_key(eng, Key::Enter, false);
    s.take_commit()
}

#[test]
fn toneless_basic_sentence_and_live_prefix() {
    let mut eng = build_engine();
    let mut s = toneless_session();

    // Incomplete initial `r` (ㄐ) shows raw Bopomofo until completed.
    type_str(&mut s, &mut eng, "r");
    assert_eq!(s.preedit(), "ㄐ");
    type_str(&mut s, &mut eng, "upwu0wu0fucpcl");
    assert_eq!(s.preedit(), "今天天氣很好");
    s.handle_key(&mut eng, Key::Enter, false);
    assert_eq!(s.take_commit(), "今天天氣很好");
}

#[test]
fn toneless_resolves_ambiguous_syllable_boundaries() {
    let mut eng = build_engine();

    let cases = [
        ("gjiap", "是我們"),       // ㄕ+ㄨㄛ+ㄇㄣ vs ㄕㄨㄛ+ㄇㄣ (說們)
        ("gjox9", "是未來"),       // ㄕ+ㄨㄟ+ㄌㄞ vs ㄕㄨㄟ+ㄌㄞ (水來)
        ("uxul5j9", "意料之外"),    // ㄓ+ㄨㄞ vs ㄓㄨㄞ (拽)
        ("gj0bp", "十萬人"),       // ㄕ+ㄨㄢ+ㄖㄣ vs ㄕㄨㄢ+ㄖㄣ (栓人)
        ("1jgul", "不是要"),       // ㄕ+ㄧㄠ (invalid ㄕㄧㄠ)
        ("2u0yu0", "電子菸"),      // ㄗ+ㄧㄢ (invalid ㄗㄧㄢ)
        ("2u-xu;", "第二輛"),      // ㄉㄧ+ㄦ (invalid ㄉㄧㄦ)
        ("y9hwu0", "再次提案"),     // ㄊㄧ+ㄢ vs ㄊㄧㄢ (天)
    ];
    for (keys, expected) in cases {
        let mut s = toneless_session();
        let got = type_and_commit(&mut s, &mut eng, keys);
        assert_eq!(got, expected, "keys={keys}");
    }
}

#[test]
fn toneless_mixed_optional_tones_and_prefix_light_tone() {
    let mut eng = build_engine();

    let mut s = toneless_session();
    assert_eq!(type_and_commit(&mut s, &mut eng, "g4jiap"), "是我們");

    let mut s = toneless_session();
    assert_eq!(type_and_commit(&mut s, &mut eng, "rupwu0 wu0fu4cpcl"), "今天天氣很好");

    // Prefix light tone `7a8` (˙ㄇㄚ) -> 嗎
    let mut s = toneless_session();
    assert_eq!(type_and_commit(&mut s, &mut eng, "7a8"), "嗎");

    // Explicit first tone `a8 ` (ㄇㄚ ) -> 媽
    let mut s = toneless_session();
    assert_eq!(type_and_commit(&mut s, &mut eng, "a8 "), "媽");
}

#[test]
fn toneless_space_locks_tone1_then_types_a_space() {
    let mut eng = build_engine();
    let mut s = toneless_session();

    type_str(&mut s, &mut eng, "a8");
    // 1st Space locks tone 1 (`ㄇㄚ ` -> 媽) without opening candidate list.
    s.handle_key(&mut eng, Key::Char(' '), false);
    assert!(!s.is_choosing());
    assert_eq!(s.preedit(), "媽");

    // 2nd Space types a space because the trailing syllable is already locked; Down opens the list.
    s.handle_key(&mut eng, Key::Char(' '), false);
    assert!(!s.is_choosing());
    assert_eq!(s.preedit(), "媽 ");
    s.handle_key(&mut eng, Key::Down, false);
    assert!(s.is_choosing());
    assert!(s.page_candidates().iter().any(|(_, t)| t == "媽"));

    // Explicit Space also forces a boundary split: `g ` (ㄕ tone 1 -> 詩/師) + `ji` (ㄨㄛ -> 我).
    let mut s2 = toneless_session();
    type_str(&mut s2, &mut eng, "g ji");
    let pre = s2.preedit().to_string();
    assert!(pre.ends_with('我') && pre.chars().count() == 2, "expected 2 chars ending in 我, got {pre:?}");
}

#[test]
fn toneless_cross_boundary_candidate_selection() {
    let mut eng = build_engine();
    let mut s = toneless_session();

    // `gji` alone defaults to `說` (1 syllable ㄕㄨㄛ), but Down also offers `是` (len=1 token)
    // so picking `是` splits `說` into `是我`!
    type_str(&mut s, &mut eng, "gji");
    assert_eq!(s.preedit(), "說");
    s.handle_key(&mut eng, Key::Down, false);
    assert!(s.is_choosing());
    let mut found_shi = None;
    let pages = s.page_count().max(1);
    for p in 0..pages {
        if let Some((row, _)) = s.page_candidates().iter().enumerate().find(|(_, (_, t))| t == "是") {
            found_shi = Some((p, row));
            break;
        }
        s.handle_key(&mut eng, Key::PageDown, false);
    }
    let (_, row) = found_shi.expect("candidate list for `gji` (說) should include cross-boundary `是`");
    s.select_row(&mut eng, row);
    assert_eq!(s.preedit(), "是我");
}

#[test]
fn toneless_uppercase_mixed_english_and_lowercase_stays_chinese() {
    let mut eng = build_engine();

    // Lowercase strings colliding with English words must stay Chinese in toneless mode.
    for (keys, expected) in [("sucl", "你好"), ("coal", "黑貓"), ("rug", "即使")] {
        let mut s = toneless_session();
        assert_eq!(type_and_commit(&mut s, &mut eng, keys), expected, "keys={keys}");
    }

    // Idle Shift+letter starts English directly (would_handle must be true).
    let mut s = toneless_session();
    assert!(s.would_handle(Key::Char('m'), true));
    assert_eq!(type_and_commit(&mut s, &mut eng, "MacBook clm/"), "MacBook 好用");

    // Mid-sentence Shift+letter switches to English, Space returns to toneless Chinese.
    let mut s = toneless_session();
    assert_eq!(type_and_commit(&mut s, &mut eng, "jivu;a9MacBook clm/"), "我想買MacBook 好用");
}

#[test]
fn toneless_numbers_and_digits_in_chinese() {
    let mut eng = build_engine();

    let mut s = toneless_session();
    assert_eq!(type_and_commit(&mut s, &mut eng, "2025su0"), "2025年");

    let mut s = toneless_session();
    assert_eq!(type_and_commit(&mut s, &mut eng, "100dj9"), "100塊");

    let mut s = toneless_session();
    assert_eq!(type_and_commit(&mut s, &mut eng, "5"), "5");

    let mut s = toneless_session();
    assert_eq!(type_and_commit(&mut s, &mut eng, "13"), "13");

    // Digits inside a Chinese sentence stay Bopomofo (`g;10` = ㄕㄤ ㄅㄢ = 上班).
    let mut s = toneless_session();
    assert_eq!(type_and_commit(&mut s, &mut eng, "g;10"), "上班");
}

#[test]
fn toneless_cursor_navigation_backspace_delete_and_bopomofo_commit() {
    let mut eng = build_engine();
    let mut s = toneless_session();

    type_str(&mut s, &mut eng, "gjiap"); // 是我們 (3 chars, 5 Sym items)
    assert_eq!(s.preedit(), "是我們");
    assert_eq!(s.cursor_utf16(), 3);

    // Left / Right move 1 Chinese character at a time.
    s.handle_key(&mut eng, Key::Left, false);
    assert_eq!(s.cursor_utf16(), 2);
    s.handle_key(&mut eng, Key::Left, false);
    assert_eq!(s.cursor_utf16(), 1);
    s.handle_key(&mut eng, Key::Left, false);
    assert_eq!(s.cursor_utf16(), 0);
    s.handle_key(&mut eng, Key::Right, false);
    assert_eq!(s.cursor_utf16(), 1);

    // Mid-sentence Backspace deletes the preceding whole syllable (`是`).
    s.handle_key(&mut eng, Key::Backspace, false);
    assert_eq!(s.preedit(), "我們");
    assert_eq!(s.cursor_utf16(), 0);

    // Delete removes the next whole syllable (`我`).
    s.handle_key(&mut eng, Key::Delete, false);
    assert_eq!(s.preedit(), "們");

    // Tail Backspace strips an attached tone first, then deletes 1 raw key.
    let mut s2 = toneless_session();
    type_str(&mut s2, &mut eng, "a8 ");
    assert_eq!(s2.preedit(), "媽");
    s2.handle_key(&mut eng, Key::Backspace, false); // strips Space (tone 1), leaving `a8` (ㄇㄚ)
    assert!(s2.is_composing());
    s2.handle_key(&mut eng, Key::Backspace, false); // pops `8`, leaving `a` (ㄇ)
    assert_eq!(s2.preedit(), "ㄇ");

    // Up commits raw Bopomofo.
    let mut s3 = toneless_session();
    type_str(&mut s3, &mut eng, "gjiap");
    s3.handle_key(&mut eng, Key::Up, false);
    assert_eq!(s3.take_commit(), "ㄕㄨㄛㄇㄣ");
}

#[test]
fn toneless_select_to_word_and_pin_resolve_real_tones() {
    let mut eng = build_engine();
    let mut s = toneless_session();
    let mut o = s.options().clone();
    o.select_to_word = true;
    s.set_options(o);

    type_str(&mut s, &mut eng, "sucl"); // 你好 (typed with zero tones)
    assert_eq!(s.preedit(), "你好");
    s.handle_key(&mut eng, Key::Left, true);
    s.handle_key(&mut eng, Key::Left, true);
    s.handle_key(&mut eng, Key::Enter, false);
    let line = s.take_new_user_word().expect("should emit user word line");
    assert_eq!(line, "你好\tㄋㄧˇ ㄏㄠˇ", "must resolve real dictionary tones, not tone 0/1");

    // Right-click candidate Pin also resolves real tones.
    let mut s2 = toneless_session();
    type_str(&mut s2, &mut eng, "sucl");
    s2.handle_key(&mut eng, Key::Down, false);
    let row = s2.page_candidates().iter().position(|(_, t)| t == "你好").expect("你好 in candidates");
    assert!(s2.open_candidate_menu(&mut eng, row));
    let pin_row = s2
        .page_candidates()
        .iter()
        .position(|(_, t)| t.contains("加入自訂詞彙"))
        .expect("Pin action");
    s2.select_row(&mut eng, pin_row);
    let pinned = s2.take_new_user_word().expect("pinned user word");
    assert_eq!(pinned, "你好\tㄋㄧˇ ㄏㄠˇ");
}

#[test]
fn toneless_off_keeps_default_behavior() {
    let mut eng = build_engine();
    let mut s = Session::new();
    assert!(!s.options().toneless);
    assert!(!s.would_handle(Key::Char('m'), true));
    // With default mixed_english=true and toneless=false, `sucl` without tone stays English.
    type_str(&mut s, &mut eng, "sucl");
    assert_eq!(s.preedit(), "sucl");
}

#[test]
fn toneless_extra_keys_recover_duplicate_and_adjacent_typos() {
    let mut lex = Lexicon::new();
    let entries: &[(&str, &str, f64)] = &[
        ("你", "ㄋㄧˇ", 3000.0),
        ("好", "ㄏㄠˇ", 3000.0),
        ("你好", "ㄋㄧˇ ㄏㄠˇ", 5000.0),
        ("我", "ㄨㄛˇ", 8000.0),
        ("抹", "ㄇㄛˇ", 50.0),
        ("倭", "ㄨㄛ", 10.0),
        ("的", "˙ㄉㄜ", 9000.0),
        ("我的", "ㄨㄛˇ ˙ㄉㄜ", 4000.0),
        ("朋", "ㄆㄥˊ", 500.0),
        ("友", "ㄧㄡˇ", 500.0),
        ("朋友", "ㄆㄥˊ ㄧㄡˇ", 5000.0),
        ("無", "ㄨˊ", 500.0),
        ("無我", "ㄨˊ ㄨㄛˇ", 20.0),
        ("一", "ㄧ", 4000.0),
        ("以", "ㄧˇ", 2000.0),
        ("樣", "ㄧㄤˋ", 2000.0),
        ("一樣", "ㄧˊ ㄧㄤˋ", 5000.0),
        ("意", "ㄧˋ", 2000.0),
        ("義", "ㄧˋ", 1500.0),
        ("意義", "ㄧˋ ㄧˋ", 4000.0),
        ("有", "ㄧㄡˇ", 5000.0),
        ("已有", "ㄧˇ ㄧㄡˇ", 800.0),
        ("資", "ㄗ", 1000.0),
        ("依", "ㄧ", 1000.0),
    ];
    for &(w, r, c) in entries {
        lex.add(w, parse_reading(r), c);
    }
    lex.finalize();
    let mut b = LmBuilder::new();
    let corpus: &[(&[&str], f64)] = &[
        (&["你好", "我的", "朋友"], 300.0),
        (&["你好", "我", "的", "朋友"], 200.0),
        (&["一樣"], 200.0),
        (&["意義"], 200.0),
    ];
    for &(sent, n) in corpus {
        let ids: Vec<u32> = sent.iter().filter_map(|w| lex.word_id(w)).collect();
        for _ in 0..(n as usize) {
            b.add_clause(&ids);
        }
    }
    let lm = b.build(&lex, Default::default());
    let mut eng = Engine::new(lex, lm);

    // 1. Duplicate keys in toneless mode (both untoned and with optional tones)
    let mut s = toneless_session();
    assert_eq!(type_and_commit(&mut s, &mut eng, "sucljji2kq/uu."), "你好我的朋友");

    let mut s = toneless_session();
    assert_eq!(type_and_commit(&mut s, &mut eng, "su3cl3jji372kq/6uu.3"), "你好我的朋友");

    // 2. Intra-syllable duplicate and adjacent-key extra keystrokes
    let mut s = toneless_session();
    assert_eq!(type_and_commit(&mut s, &mut eng, "suucll"), "你好");

    let mut s = toneless_session();
    assert_eq!(type_and_commit(&mut s, &mut eng, "sducl"), "你好");

    let mut s = toneless_session();
    assert_eq!(type_and_commit(&mut s, &mut eng, "qa/u."), "朋友");

    let mut s = toneless_session();
    assert_eq!(type_and_commit(&mut s, &mut eng, "sucluji2kq/yu."), "你好我的朋友");

    // 3. Legitimate doubled-symbol words and live trailing consonant prefix stay intact
    let mut s = toneless_session();
    assert_eq!(type_and_commit(&mut s, &mut eng, "uu;"), "一樣");

    let mut s = toneless_session();
    assert_eq!(type_and_commit(&mut s, &mut eng, "uu"), "意義");

    let mut s = toneless_session();
    type_str(&mut s, &mut eng, "suclq");
    assert_eq!(s.preedit(), "你好ㄆ");

    // 4. Cursor navigation, candidate list, mid-sentence Backspace, and raw Bopomofo ↑ work cleanly
    let mut s = toneless_session();
    type_str(&mut s, &mut eng, "sucljji2kq/uu.");
    assert_eq!(s.preedit(), "你好我的朋友");
    // Move cursor onto `我` (index 2 of 6 chars: 朋=4, 的=3, 我=2) and open candidates
    for _ in 0..4 {
        s.handle_key(&mut eng, Key::Left, false);
    }
    assert_eq!(s.cursor_utf16(), 2);
    s.handle_key(&mut eng, Key::Down, false);
    assert!(s.is_choosing());
    assert!(s.page_candidates().iter().any(|(_, t)| t == "我"));
    s.handle_key(&mut eng, Key::Esc, false);
    // Backspace after moving past `我` deletes all 3 tokens (`j`, `j`, `i`) of `我`
    s.handle_key(&mut eng, Key::Right, false);
    s.handle_key(&mut eng, Key::Backspace, false);
    assert_eq!(s.preedit(), "你好的朋友");

    let mut s_raw = toneless_session();
    type_str(&mut s_raw, &mut eng, "sucljji");
    s_raw.handle_key(&mut eng, Key::Up, false);
    assert_eq!(s_raw.take_commit(), "ㄋㄧㄏㄠㄨㄨㄛ");
}

#[test]
fn toneless_digit_preview_decimals_and_context_numbers_first() {
    let mut eng = build_engine();

    // Step 5: Standalone untoned pure digits preview as raw digits (matching Plan A1),
    // switching seamlessly to Chinese when a non-digit key joins or candidate list opens.
    let mut s = toneless_session();
    type_str(&mut s, &mut eng, "1");
    assert_eq!(s.preedit(), "1");
    type_str(&mut s, &mut eng, "0");
    assert_eq!(s.preedit(), "10");
    assert_eq!(s.cursor_utf16(), 2);
    s.handle_key(&mut eng, Key::Down, false);
    assert!(s.is_choosing());
    assert!(s.page_candidates().iter().any(|(_, t)| t == "班"));
    assert!(s.page_candidates().iter().any(|(_, t)| t == "10"));
    s.handle_key(&mut eng, Key::Esc, false);
    assert_eq!(s.preedit(), "10");
    s.handle_key(&mut eng, Key::Enter, false);
    assert_eq!(s.take_commit(), "10");

    // Non-digit key turns the live digit preview into normal Chinese immediately (1j -> 不).
    let mut s = toneless_session();
    type_str(&mut s, &mut eng, "1");
    assert_eq!(s.preedit(), "1");
    type_str(&mut s, &mut eng, "jg");
    assert_eq!(s.preedit(), "不是");

    // Mid-sentence digits stay Chinese immediately (g;10 -> 上班).
    let mut s = toneless_session();
    type_str(&mut s, &mut eng, "g;10");
    assert_eq!(s.preedit(), "上班");

    // Step 4: Decimals and grouped commas in toneless mode (even with mixed_english off).
    let mut s = toneless_session();
    let mut o = s.options().clone();
    o.mixed_english = false;
    s.set_options(o);
    assert_eq!(type_and_commit(&mut s, &mut eng, "1.5"), "1.5");
    assert_eq!(type_and_commit(&mut s, &mut eng, "1.5su0"), "1.5年");
    assert_eq!(type_and_commit(&mut s, &mut eng, "2.5"), "2.5");
    assert_eq!(type_and_commit(&mut s, &mut eng, "1,000"), "1,000");
    assert_eq!(type_and_commit(&mut s, &mut eng, "1,300"), "1,300");

    // Step 3: Context-aware numbers_first in toneless mode.
    let mut s = toneless_session();
    let mut o = s.options().clone();
    o.numbers_first = true;
    s.set_options(o);
    assert_eq!(type_and_commit(&mut s, &mut eng, "g;410 "), "上班");
    assert_eq!(type_and_commit(&mut s, &mut eng, "g;10 "), "上班");
    assert_eq!(type_and_commit(&mut s, &mut eng, "ji10 "), "我10");
}

/// The toneless prefix-beam cache must not change any result: the same random editing session
/// (typing, tones, Space, Backspace, cursor moves, fuzzy sounds, typo tolerance, commits) gives
/// the same composition after every key with the cache on and off.
#[test]
fn toneless_beam_cache_gives_identical_results() {
    let mut on = build_engine();
    let mut off = build_engine();
    off.stream_beam_cache = false;
    let keys: Vec<Key> = "jp4su3cl3rupwu0vu8ju.fm1ugg/z8d9bp67 "
        .chars()
        .map(Key::Char)
        .chain([Key::Backspace, Key::Left, Key::Right, Key::Home, Key::End, Key::Delete])
        .collect();
    let mut seed = 0x2545_F491_4F6C_DD1Du64;
    let mut next = move |n: usize| {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        (seed % n as u64) as usize
    };
    for round in 0..40 {
        for e in [&mut on, &mut off] {
            e.opts.fuzzy = (round % 16) as u8;
            e.opts.typo = round % 3 != 0;
        }
        let mut a = toneless_session();
        let mut b = toneless_session();
        for step in 0..60 {
            let k = if next(10) < 7 { Key::Char("jp4su3cl3rupwuvu8ju.fm1ugg/z8d9bp"[..].chars().nth(next(33)).unwrap()) } else { keys[next(keys.len())] };
            a.handle_key(&mut on, k, false);
            b.handle_key(&mut off, k, false);
            assert_eq!(a.preedit(), b.preedit(), "round {round} step {step} key {k:?}");
            assert_eq!(a.cursor_utf16(), b.cursor_utf16(), "round {round} step {step}");
            if next(40) == 0 {
                a.handle_key(&mut on, Key::Enter, false);
                b.handle_key(&mut off, Key::Enter, false);
                assert_eq!(a.take_commit(), b.take_commit());
            }
        }
    }
}

/// With adjacent-key typos on, a toneless syllable that cannot exist as typed is corrected by one
/// neighbouring key (ㄎㄧ ㄏㄠ: d is next to s, so 你好), like in toned typing; off, it is not.
#[test]
fn toneless_adjacent_key_typo_is_corrected() {
    let mut e = build_engine();
    let mut s = toneless_session();
    e.opts.typo = false;
    assert_ne!(type_and_commit(&mut s, &mut e, "ducl"), "你好");
    e.opts.typo = true;
    assert_eq!(type_and_commit(&mut s, &mut e, "ducl"), "你好");
    // Typed correctly, the same words still come out.
    assert_eq!(type_and_commit(&mut s, &mut e, "sucl"), "你好");
}

#[test]
fn toneless_lone_punctuation_keys_are_the_marks_themselves() {
    let mut eng = build_engine();
    for k in [".", ",", "/", ";", "-"] {
        let mut s = toneless_session();
        assert_eq!(type_and_commit(&mut s, &mut eng, k), k);
    }
}
