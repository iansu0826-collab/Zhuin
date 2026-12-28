//! Accuracy evaluation. Test file format: `reading<TAB>expected text`,
//! one syllable per expected character. An optional third column is the text before the cursor.

use crate::bopomofo::{parse_reading, Syllable};
use crate::engine::Engine;
use std::fmt;
use std::io::{self, BufRead};

pub struct Case {
    pub reading: Vec<Syllable>,
    pub text: String,
    /// What the document has before the cursor (empty: nothing).
    pub before: String,
}

/// Cases for conversion in context from plain ones: clauses of at least `min_len` characters, the
/// first half as the text before the cursor and the second half to convert.
pub fn split_cases(cases: Vec<Case>, min_len: usize) -> Vec<Case> {
    let mut out = Vec::new();
    for c in cases {
        let chars: Vec<char> = c.text.chars().collect();
        if chars.len() < min_len || chars.len() != c.reading.len() {
            continue;
        }
        let at = chars.len() / 2;
        out.push(Case {
            reading: c.reading[at..].to_vec(),
            text: chars[at..].iter().collect(),
            before: c.before + &chars[..at].iter().collect::<String>(),
        });
    }
    out
}

pub fn load_cases<R: BufRead>(r: R) -> io::Result<Vec<Case>> {
    let mut cases = Vec::new();
    for line in r.lines() {
        let line = line?;
        if line.trim().is_empty() || line.starts_with('#') {
            continue;
        }
        let mut it = line.split('\t');
        let (Some(rd), Some(text)) = (it.next(), it.next()) else { continue };
        let before = it.next().unwrap_or("").trim().to_string();
        cases.push(Case { reading: parse_reading(rd), text: text.trim().to_string(), before });
    }
    Ok(cases)
}

#[derive(Default, Debug)]
pub struct Report {
    pub sentences: usize,
    pub skipped: usize,
    pub chars: usize,
    pub top1_sentences: usize,
    pub topn_sentences: usize,
    pub n_best: usize,
    pub correct_chars: usize,
    /// Number of maximal wrong runs in the 1-best output; each needs at
    /// least one manual candidate selection.
    pub selections: usize,
    /// 他／她／它 in the expected text, and how many of them came out right.
    pub pronouns: usize,
    pub correct_pronouns: usize,
}

fn is_pronoun(c: char) -> bool {
    matches!(c, '他' | '她' | '它')
}

impl Report {
    pub fn sentence_acc(&self) -> f64 {
        ratio(self.top1_sentences, self.sentences)
    }
    pub fn char_acc(&self) -> f64 {
        ratio(self.correct_chars, self.chars)
    }
    pub fn selections_per_100_chars(&self) -> f64 {
        100.0 * ratio(self.selections, self.chars)
    }
}

fn ratio(a: usize, b: usize) -> f64 {
    if b == 0 { 0.0 } else { a as f64 / b as f64 }
}

impl fmt::Display for Report {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        writeln!(f, "sentences evaluated      : {} (skipped {})", self.sentences, self.skipped)?;
        writeln!(f, "characters               : {}", self.chars)?;
        writeln!(f, "sentence accuracy (top1) : {:.2}%", 100.0 * self.sentence_acc())?;
        writeln!(
            f,
            "sentence accuracy (top{}) : {:.2}%",
            self.n_best,
            100.0 * ratio(self.topn_sentences, self.sentences)
        )?;
        writeln!(f, "character accuracy       : {:.2}%", 100.0 * self.char_acc())?;
        if self.pronouns > 0 {
            let pct = 100.0 * ratio(self.correct_pronouns, self.pronouns);
            writeln!(f, "他/她/它 correct          : {} / {} ({pct:.2}%)", self.correct_pronouns, self.pronouns)?;
        }
        write!(f, "selections / 100 chars   : {:.2}", self.selections_per_100_chars())
    }
}

pub fn evaluate(engine: &Engine, cases: &[Case], n_best: usize, strip_tones: bool, verbose: bool) -> Report {
    evaluate_shown(engine, cases, n_best, strip_tones, verbose, false, &|t| t.to_string())
}

/// [`evaluate`] with the results and the expected text both passed through `shown` first, as a
/// session shows them (`--tai`: 臺 as 台). `by_key`: convert after every syllable, as when typing;
/// what the reranker may read per conversion ([`crate::rerank::Rerank::max_steps`]) adds up then.
pub fn evaluate_shown(engine: &Engine, cases: &[Case], n_best: usize, strip_tones: bool, verbose: bool, by_key: bool, shown: &dyn Fn(&str) -> String) -> Report {
    let mut rep = Report { n_best, ..Default::default() };
    for case in cases {
        let expected = shown(&case.text);
        let gold: Vec<char> = expected.chars().collect();
        if gold.len() != case.reading.len() {
            rep.skipped += 1;
            continue;
        }
        let input: Vec<Syllable> = if strip_tones {
            case.reading.iter().map(|s| s.with_tone(0)).collect()
        } else {
            case.reading.clone()
        };
        let rerank = engine.rerank.get().filter(|_| input.len() >= 2);
        let ctx = engine.context_of(&case.before);
        for k in (2..input.len()).filter(|_| by_key) {
            engine.convert_best_in_context(&input[..k], &[], false, &ctx);
        }
        let limit = n_best.max(1).max(rerank.map_or(0, |r| r.search_size(r.nbest)));
        let mut cands = engine.convert_in_context(&input, limit, &[], false, &ctx);
        if rerank.is_some() {
            engine.rerank_candidates_in_context(&mut cands, ctx.neural());
        }
        if let Some(top) = cands.first_mut().filter(|_| input.len() >= 2) {
            engine.fix_candidate_pronouns(top, ctx.neural(), &[]);
        }
        for c in cands.iter_mut() {
            c.text = shown(&c.text);
            for seg in c.segments.iter_mut() {
                seg.text = shown(&seg.text);
            }
        }
        let Some(top) = cands.first() else {
            rep.skipped += 1;
            continue;
        };

        // Per-syllable output of the 1-best result.
        let mut out: Vec<Option<char>> = vec![None; gold.len()];
        for seg in &top.segments {
            let cs: Vec<char> = seg.text.chars().collect();
            if cs.len() == seg.end - seg.start {
                for (i, c) in cs.into_iter().enumerate() {
                    out[seg.start + i] = Some(c);
                }
            }
        }
        let mut in_run = false;
        let mut ok_chars = 0;
        for (g, o) in gold.iter().zip(&out) {
            if is_pronoun(*g) {
                rep.pronouns += 1;
                rep.correct_pronouns += (*o == Some(*g)) as usize;
            }
            if *o == Some(*g) {
                ok_chars += 1;
                in_run = false;
            } else {
                if !in_run {
                    rep.selections += 1;
                }
                in_run = true;
            }
        }
        rep.sentences += 1;
        rep.chars += gold.len();
        rep.correct_chars += ok_chars;
        if top.text == expected {
            rep.top1_sentences += 1;
        }
        if cands.iter().take(n_best).any(|c| c.text == expected) {
            rep.topn_sentences += 1;
        }
        if verbose && top.text != expected {
            println!("MISS  expected: {}\n      got     : {}", expected, top.text);
        }
    }
    rep
}

/// Evaluate end-to-end unsegmented toneless Bopomofo streams through the symbol-level lattice
/// (`Engine::convert_stream_in_context` + optional neural reranking).
///
/// Each case's syllables have all tones stripped and are concatenated with NO spaces or syllable
/// boundaries, measuring real-world toneless continuous typing accuracy including boundary
/// disambiguation.
pub fn evaluate_toneless_stream(
    engine: &Engine,
    cases: &[Case],
    n_best: usize,
    verbose: bool,
    by_key: bool,
    shown: &dyn Fn(&str) -> String,
) -> Report {
    let mut rep = Report { n_best, ..Default::default() };
    for case in cases {
        let expected = shown(&case.text);
        let gold: Vec<char> = expected.chars().collect();
        if gold.len() != case.reading.len() {
            rep.skipped += 1;
            continue;
        }
        let raw_bopomofo: String = case.reading.iter().map(|s| s.with_tone(0).to_string()).collect();
        let tokens = crate::engine::bopomofo_to_stream_tokens(&raw_bopomofo);
        if tokens.is_empty() {
            rep.skipped += 1;
            continue;
        }
        let rerank = engine.rerank.get().filter(|_| gold.len() >= 2);
        let limit = rerank.map_or(0, |r| r.nbest_toneless);
        let search = rerank.map_or(0, |r| r.search_size(limit));
        let ctx = engine.context_of(&case.before);
        for k in (2..tokens.len()).filter(|_| by_key) {
            engine.convert_stream_best_in_context(&tokens[..k], &[], false, &ctx);
        }
        let mut cands = engine.convert_stream_in_context(&tokens, n_best.max(1).max(search), &[], false, &ctx);
        if rerank.is_some() {
            engine.rerank_stream_candidates_in_context(&mut cands, ctx.neural(), limit);
        }
        if let Some(top) = cands.first_mut().filter(|c| c.text.chars().count() >= 2) {
            engine.fix_candidate_pronouns(top, ctx.neural(), &[]);
        }
        for c in cands.iter_mut() {
            c.text = shown(&c.text);
            for seg in c.segments.iter_mut() {
                seg.text = shown(&seg.text);
            }
        }
        let Some(top) = cands.first() else {
            rep.skipped += 1;
            continue;
        };
        let pred: Vec<char> = top.text.chars().collect();
        let (ok_chars, sels) = if pred.len() == gold.len() {
            let mut in_run = false;
            let mut ok = 0;
            let mut sel = 0;
            for (g, p) in gold.iter().zip(&pred) {
                if is_pronoun(*g) {
                    rep.pronouns += 1;
                    rep.correct_pronouns += (g == p) as usize;
                }
                if g == p {
                    ok += 1;
                    in_run = false;
                } else {
                    if !in_run {
                        sel += 1;
                    }
                    in_run = true;
                }
            }
            (ok, sel)
        } else {
            // Length mismatch (boundary merge/split): align via LCS to count matched chars and wrong runs.
            let (gl, pl) = (gold.len(), pred.len());
            let mut dp = vec![vec![0usize; pl + 1]; gl + 1];
            for i in (0..gl).rev() {
                for j in (0..pl).rev() {
                    dp[i][j] = if gold[i] == pred[j] {
                        dp[i + 1][j + 1] + 1
                    } else {
                        dp[i + 1][j].max(dp[i][j + 1])
                    };
                }
            }
            let mut matched = vec![false; gl];
            let (mut i, mut j) = (0, 0);
            while i < gl && j < pl {
                if gold[i] == pred[j] {
                    matched[i] = true;
                    i += 1;
                    j += 1;
                } else if dp[i + 1][j] >= dp[i][j + 1] {
                    i += 1;
                } else {
                    j += 1;
                }
            }
            let mut in_run = false;
            let mut sel = 0;
            for &m in &matched {
                if !m && !in_run {
                    sel += 1;
                }
                in_run = !m;
            }
            (dp[0][0], sel.max(1))
        };
        rep.sentences += 1;
        rep.chars += gold.len();
        rep.correct_chars += ok_chars;
        rep.selections += sels;
        if top.text == expected {
            rep.top1_sentences += 1;
        }
        if cands.iter().take(n_best).any(|c| c.text == expected) {
            rep.topn_sentences += 1;
        }
        if verbose && top.text != expected {
            println!("MISS  expected: {}\n      got     : {}", expected, top.text);
        }
    }
    rep
}

/// Like [`evaluate`], but as a user typing the cases in order: each wrongly converted word is
/// corrected by choosing it from the list (a pick, and for 2+ characters the word chosen for its
/// reading), and every sentence is committed (learned). Shows how learning changes the number of
/// selections over time.
pub fn evaluate_learning(engine: &mut Engine, cases: &[Case], verbose: bool) -> Report {
    let mut rep = Report { n_best: 1, ..Default::default() };
    for case in cases {
        let gold: Vec<char> = case.text.chars().collect();
        if gold.len() != case.reading.len() {
            rep.skipped += 1;
            continue;
        }
        let Some(top) = engine.convert(&case.reading, 1).into_iter().next() else {
            rep.skipped += 1;
            continue;
        };
        let mut out: Vec<Option<char>> = vec![None; gold.len()];
        for seg in &top.segments {
            let cs: Vec<char> = seg.text.chars().collect();
            if cs.len() == seg.end - seg.start {
                for (i, c) in cs.into_iter().enumerate() {
                    out[seg.start + i] = Some(c);
                }
            }
        }
        let wrong: Vec<bool> = gold.iter().zip(&out).map(|(g, o)| *o != Some(*g)).collect();
        let mut in_run = false;
        for &w in &wrong {
            if w && !in_run {
                rep.selections += 1;
            }
            in_run = w;
        }
        rep.sentences += 1;
        rep.chars += gold.len();
        rep.correct_chars += wrong.iter().filter(|w| !**w).count();
        if top.text == case.text {
            rep.top1_sentences += 1;
        } else if verbose {
            println!("MISS  expected: {}\n      got     : {}", case.text, top.text);
        }
        // The user's corrections: the words of the sentence over wrong characters are chosen.
        let ids = engine.lex.segment(&case.text);
        let words: Vec<String> = ids.iter().map(|&id| engine.lex.word_str(id).to_string()).collect();
        let mut pos = 0;
        for w in &words {
            let n = w.chars().count();
            if pos + n <= gold.len() && wrong[pos..pos + n].iter().any(|&x| x) {
                engine.record_pick(w);
                engine.record_last_word(&case.reading[pos..pos + n], w);
            }
            pos += n;
        }
        let refs: Vec<&str> = words.iter().map(|s| s.as_str()).collect();
        engine.learn(&refs);
    }
    rep
}

// ------------------------------------------------ mixed Chinese-English eval

/// One mixed Chinese-English typing test case (G1).
///
/// Format in TSV: `category<TAB>keys<TAB>expected` (trailing spaces in `keys` and `expected`
/// are preserved). Categories starting with `en_cand` check that pressing Down on the preedit
/// offers `expected` in the candidate list; all other categories commit with Enter and compare
/// the committed text directly.
pub struct MixedCase {
    pub category: String,
    pub keys: String,
    pub expected: String,
}

pub fn load_mixed_cases<R: BufRead>(r: R) -> io::Result<Vec<MixedCase>> {
    let mut cases = Vec::new();
    for line in r.lines() {
        let line = line?;
        let trimmed = line.trim();
        if trimmed.is_empty() || trimmed.starts_with('#') {
            continue;
        }
        let mut it = line.split('\t');
        let (Some(cat), Some(keys), Some(expected)) = (it.next(), it.next(), it.next()) else {
            continue;
        };
        cases.push(MixedCase {
            category: cat.trim().to_string(),
            keys: keys.to_string(),
            expected: expected.to_string(),
        });
    }
    Ok(cases)
}

#[derive(Default, Debug)]
pub struct CategoryStats {
    pub category: String,
    pub total: usize,
    pub passed: usize,
}

#[derive(Default, Debug)]
pub struct MixedReport {
    pub total: usize,
    pub passed: usize,
    pub categories: Vec<CategoryStats>,
}

impl MixedReport {
    pub fn accuracy(&self) -> f64 {
        ratio(self.passed, self.total)
    }
}

impl fmt::Display for MixedReport {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        for c in &self.categories {
            writeln!(
                f,
                "  {:<18} : {:4} / {:4}  ({:6.2}%)",
                c.category,
                c.passed,
                c.total,
                100.0 * ratio(c.passed, c.total)
            )?;
        }
        write!(
            f,
            "mixed total          : {:4} / {:4}  ({:6.2}%)",
            self.passed,
            self.total,
            100.0 * self.accuracy()
        )
    }
}

fn type_keys(session: &mut crate::Session, engine: &mut Engine, keys: &str) {
    for c in keys.chars() {
        let shift = c.is_ascii_uppercase();
        session.handle_key(engine, crate::Key::Char(c.to_ascii_lowercase()), shift);
    }
}

/// Evaluate mixed Chinese-English typing cases through [`crate::Session`].
pub fn evaluate_mixed(engine: &mut Engine, cases: &[MixedCase], verbose: bool) -> MixedReport {
    let mut rep = MixedReport::default();
    let mut cat_idx: std::collections::HashMap<String, usize> = std::collections::HashMap::new();
    for case in cases {
        let mut s = crate::Session::new();
        type_keys(&mut s, engine, &case.keys);
        let (ok, got) = if case.category == "en_cand" {
            // Check that the preedit stayed non-ASCII Chinese and Down offers the English word.
            let stayed_zh = !s.preedit().is_ascii();
            s.handle_key(engine, crate::Key::Down, false);
            let mut found = false;
            let pages = s.page_count().max(1);
            let mut all_cands = Vec::new();
            for _ in 0..pages {
                for (_, t) in s.page_candidates() {
                    if t.trim() == case.expected.trim() {
                        found = true;
                    }
                    if all_cands.len() < 12 {
                        all_cands.push(t);
                    }
                }
                s.handle_key(engine, crate::Key::PageDown, false);
            }
            (stayed_zh && found, format!("preedit={:?} cands={:?}", s.preedit(), all_cands))
        } else {
            s.handle_key(engine, crate::Key::Enter, false);
            let committed = s.take_commit();
            (committed == case.expected, committed)
        };

        let idx = *cat_idx.entry(case.category.clone()).or_insert_with(|| {
            let i = rep.categories.len();
            rep.categories.push(CategoryStats { category: case.category.clone(), total: 0, passed: 0 });
            i
        });
        rep.categories[idx].total += 1;
        rep.total += 1;
        if ok {
            rep.categories[idx].passed += 1;
            rep.passed += 1;
        } else if verbose {
            println!(
                "MISS  [{}] keys={:?}\n      expected: {:?}\n      got     : {:?}",
                case.category, case.keys, case.expected, got
            );
        }
    }
    rep
}

/// Measure false English detections on pure Chinese sentences (from `reading<TAB>text` TSV).
/// Returns `(sentences, false_en_sentences, syllables, false_en_chars)`.
pub fn evaluate_zh_false_english(engine: &mut Engine, cases: &[Case], verbose: bool) -> (usize, usize, usize, usize) {
    let (mut sents, mut bad_sents, mut syls, mut bad_chars) = (0, 0, 0, 0);
    for case in cases {
        if case.reading.is_empty() {
            continue;
        }
        let keys: String = case.reading.iter().map(|&s| crate::keyboard::syllable_keys(s)).collect();
        let mut sess = crate::Session::new();
        type_keys(&mut sess, engine, &keys);
        sess.handle_key(engine, crate::Key::Enter, false);
        let out = sess.take_commit();
        let ascii_alpha = out.chars().filter(|c| c.is_ascii_alphabetic()).count();
        sents += 1;
        syls += case.reading.len();
        if ascii_alpha > 0 {
            bad_sents += 1;
            bad_chars += ascii_alpha;
            if verbose {
                println!("ZH->EN  expected: {}  keys: {:?}  got: {:?}", case.text, keys, out);
            }
        }
    }
    (sents, bad_sents, syls, bad_chars)
}

/// English words, versions and codes typed right before Chinese, by kind. `我` (ji3) comes before the
/// capitalised ones: with nothing composed, Shift+letter goes to the application.
const HEADS_BEFORE_CHINESE: &[(&str, &[&str])] = &[
    ("known", &["app", "word", "youtube", "google", "excel", "line", "server", "email"]),
    ("known_num", &["win11", "iphone15", "gpt5", "ps5", "ios18", "covid19", "word2"]),
    ("oov", &["carplay", "notion", "threads", "chatgpt", "airpods", "vscode", "shopee", "ubereats"]),
    ("oov_num", &["airpods4", "macbook14", "rtx4090", "s24", "a18"]),
    ("short", &["ai", "ui", "pc", "usb", "ptt", "nba", "ntu", "api"]),
    ("caps", &["ji3CarPlay", "ji3AirPods", "ji3GPT5", "ji3USB", "ji3iPhone15", "ji3Win11"]),
    ("code", &["room204", "room103", "b103", "b12345678", "cs103", "class204", "h264"]),
    ("space", &["app ", "carplay ", "iphone15 ", "room204 ", "threads "]),
];

/// Type each of [`HEADS_BEFORE_CHINESE`] directly followed by the first one to six syllables (in
/// turn) of up to `limit` clauses: a case passes when the head is kept and every syllable became one character.
/// (The head and the clause must be right; which homophone is chosen is not checked.)
pub fn evaluate_after_english(engine: &mut Engine, cases: &[Case], limit: usize, verbose: bool) -> MixedReport {
    let mut run = |keys: &str| {
        let mut s = crate::Session::new();
        type_keys(&mut s, engine, keys);
        s.handle_key(engine, crate::Key::Enter, false);
        s.take_commit()
    };
    let chinese = |t: &str, n: usize| t.chars().count() == n && !t.contains(|c: char| c.is_ascii());
    let step = cases.len().div_ceil(limit.max(1)).max(1);
    let clauses: Vec<(usize, String)> = cases
        .iter()
        .step_by(step)
        .filter(|c| !c.reading.is_empty())
        .enumerate()
        .map(|(i, c)| {
            let r = &c.reading[..c.reading.len().min(i % 6 + 1)];
            (r.len(), r.iter().map(|&s| crate::keyboard::syllable_keys(s)).collect::<String>())
        })
        .filter(|(n, k)| chinese(&run(k), *n))
        .collect();
    let mut rep = MixedReport::default();
    for (kind, heads) in HEADS_BEFORE_CHINESE {
        for head in *heads {
            let kept = head.strip_prefix("ji3").map_or(head.to_string(), |h| format!("我{h}"));
            let mut passed = 0;
            for (n, keys) in &clauses {
                let got = run(&format!("{head}{keys}"));
                if got.strip_prefix(kept.as_str()).is_some_and(|rest| chinese(rest, *n)) {
                    passed += 1;
                } else if verbose {
                    println!("MISS  [{kind}] keys={:?} got: {got:?}", format!("{head}{keys}"));
                }
            }
            rep.total += clauses.len();
            rep.passed += passed;
            rep.categories.push(CategoryStats { category: format!("{kind} {head}"), total: clauses.len(), passed });
        }
    }
    rep
}

/// Measure English word preservation on a list of lowercase English words typed with Space.
/// Returns `(total, exact_match, stayed_english_or_cand)`.
pub fn evaluate_en_wordlist(engine: &mut Engine, words: &[String], verbose: bool) -> (usize, usize, usize) {
    let (mut total, mut exact, mut exact_or_cand) = (0, 0, 0);
    let mut shown_miss = 0;
    for w in words {
        let keys = format!("{w} ");
        let mut sess = crate::Session::new();
        type_keys(&mut sess, engine, &keys);
        let pre = sess.preedit().to_string();
        if pre == keys {
            exact += 1;
            exact_or_cand += 1;
        } else {
            // Check if offered in candidate list when pressing Down
            sess.handle_key(engine, crate::Key::Down, false);
            let mut in_cand = false;
            let pages = sess.page_count().max(1);
            for _ in 0..pages {
                if sess.page_candidates().iter().any(|(_, t)| t.trim() == w.as_str()) {
                    in_cand = true;
                    break;
                }
                sess.handle_key(engine, crate::Key::PageDown, false);
            }
            if in_cand {
                exact_or_cand += 1;
            }
            if verbose && shown_miss < 40 {
                println!("EN->ZH  word={:?}  got={:?}  in_cand={}", w, pre, in_cand);
                shown_miss += 1;
            }
        }
        total += 1;
    }
    (total, exact, exact_or_cand)
}
