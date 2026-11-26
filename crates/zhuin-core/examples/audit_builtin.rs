// Automated safety auditor for built-in Taiwan proper nouns & net terms:
//   audit_builtin <model dir> <candidates.tsv> [--write-safe <out.tsv>]
//
// For each `word<TAB>reading` candidate:
// 1. Validates Bopomofo length and checks every character's syllable exists in the lexicon.
// 2. Skips words already present in `model.bin` (or `net_words.tsv`).
// 3. Checks exact-reading homophone collision in `model.bin`: flags candidates whose exact reading
//    already resolves to a single high-frequency existing word (`lm.count >= 50`).
// 4. Evaluates the safe candidate set on all 3 regression sets + all 3 forum benchmarks with ZLM1
//    to verify zero regression (and optionally reports per-word diffs).
use std::collections::HashSet;
use std::fs::File;
use std::io::{BufRead, BufReader, Write};
use std::path::Path;

use zhuin_core::bopomofo::parse_reading;
use zhuin_core::eval::load_cases;
use zhuin_core::lexicon::UNK;
use zhuin_core::rerank::Rerank;
use zhuin_core::zlm::{ZlmScorer, ZLM_DEFAULT_WEIGHT};

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.len() < 2 {
        eprintln!("usage: audit_builtin <model dir> <candidates.tsv> [--write-safe <out.tsv>]");
        std::process::exit(2);
    }
    let model_dir = Path::new(&args[0]);
    let cand_path = Path::new(&args[1]);
    let write_safe = args.iter().position(|a| a == "--write-safe").and_then(|i| args.get(i + 1)).map(String::as_str);

    let mut base = zhuin_core::load_model(model_dir).unwrap();
    let scorer_dir = model_dir.join("rerank");
    let attach = |e: &mut zhuin_core::Engine| {
        if ZlmScorer::has_model(&scorer_dir) {
            let scorer = ZlmScorer::load_dir(&scorer_dir).unwrap();
            let mut rr = Rerank::new(Box::new(scorer));
            rr.weight = ZLM_DEFAULT_WEIGHT;
            let _ = e.rerank.set(rr);
            e.use_rerank = true;
        }
    };
    attach(&mut base);
    let tai = |s: &str| s.replace('臺', "台");

    let mut seen = HashSet::new();
    let mut safe_lines: Vec<String> = Vec::new();
    let (mut n_total, mut n_exists, mut n_already_ok, mut n_bad_read, mut n_collide, mut n_safe) = (0, 0, 0, 0, 0, 0);

    let reader = BufReader::new(File::open(cand_path).unwrap());
    for raw in reader.lines().map_while(Result::ok) {
        let line = raw.trim().trim_start_matches('\u{feff}');
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let Some((word, reading_str)) = line.split_once('\t') else {
            eprintln!("[BAD_FMT] {line}");
            continue;
        };
        let word = word.trim();
        let reading_str = reading_str.trim();
        if !seen.insert(word.to_string()) {
            continue;
        }
        n_total += 1;

        let syls = parse_reading(reading_str);
        let chars: Vec<char> = word.chars().collect();
        if syls.len() != chars.len() || chars.len() < 2 {
            println!("[BAD_LEN]  {word}\t{reading_str} (chars={}, syls={})", chars.len(), syls.len());
            n_bad_read += 1;
            continue;
        }
        // Check each syllable is a real Mandarin syllable
        let bad_syl = syls.iter().any(|&s| !base.is_valid_syllable(s));
        if bad_syl {
            println!("[BAD_SYL]  {word}\t{reading_str}");
            n_bad_read += 1;
            continue;
        }
        // Check if already in model.bin (including net_words.tsv) or Taiwan/Tai variant
        let alt = word.replace('台', "臺");
        let exists = base.lex.exact_word_id(word).is_some_and(|id| id > UNK && base.lex.has_entries(id))
            || (alt != word && base.lex.exact_word_id(&alt).is_some_and(|id| id > UNK && base.lex.has_entries(id)));
        if exists {
            n_exists += 1;
            continue;
        }

        // Check if pure n-gram ALREADY converts this reading to `word` cleanly.
        // Skipping words that n-gram already gets right avoids replacing rich char-level
        // transitions (e.g. `資安不是`) with 0-count built-in words, while still catching proper
        // nouns that n-gram misses inside longer sentences (e.g. `林郁婷`, `愛買`, `新青安`).
        let cur = base.convert(&syls, 1);
        let cur_ng = cur.first().map(|c| c.text.as_str()).unwrap_or("");
        if tai(cur_ng) == tai(word) {
            n_already_ok += 1;
            continue;
        }
        let cur_text = cur_ng;
        let is_single_existing_word = cur
            .first()
            .is_some_and(|c| c.segments.len() == 1 && !c.segments[0].unk && c.segments[0].text == cur_ng);
        let existing_freq = if is_single_existing_word {
            base.lex.word_id(cur_ng).map(|id| base.lm.count(id)).unwrap_or(0.0)
        } else {
            0.0
        };
        // Also check if ANY lexicon entry has the exact same reading (including tones) with high freq
        let mut exact_homophone: Option<(String, f64)> = None;
        let key: Vec<u16> = syls.iter().map(|s| s.toneless().raw()).collect();
        for eid in base.lex.lookup(&key) {
            let e = base.lex.entry(eid);
            if e.reading == syls {
                let w = base.lex.word_str(e.word);
                let freq = base.lm.count(e.word);
                if freq >= 30.0 {
                    if exact_homophone.as_ref().is_none_or(|(_, f)| freq > *f) {
                        exact_homophone = Some((w.to_string(), freq));
                    }
                }
            }
        }

        if let Some((hw, freq)) = exact_homophone {
            println!("[COLLIDE]  {word}\t{reading_str}  <-> existing '{hw}' (freq={freq:.0}, cur='{cur_text}')");
            n_collide += 1;
            continue;
        }
        if existing_freq >= 30.0 {
            println!("[COLLIDE2] {word}\t{reading_str}  <-> cur '{cur_ng}' (freq={existing_freq:.0})");
            n_collide += 1;
            continue;
        }

        n_safe += 1;
        safe_lines.push(format!("{word}\t{reading_str}"));
    }

    println!(
        "\nSummary: total={n_total}, already_in_lex={n_exists}, already_ok={n_already_ok}, bad_reading={n_bad_read}, collided={n_collide}, NEEDED_SAFE={n_safe}"
    );

    // Verify zero regression on all 3 regression sets + 3 forum benchmarks!
    let safe_tsv = safe_lines.join("\n");
    let mut with_new = zhuin_core::load_model(model_dir).unwrap();
    let added = with_new.add_builtin_words(&safe_tsv);
    println!("Added {added} safe built-in words to test engine.");
    attach(&mut with_new);
    let count_sel = |gold: &str, got: &str| -> usize {
        let mut sel = 0usize;
        let mut in_err = false;
        for (a, b) in gold.chars().zip(got.chars()) {
            if a == b { in_err = false; } else { if !in_err { sel += 1; } in_err = true; }
        }
        sel
    };

    let ctx = zhuin_core::engine::Context::bos();
    for path in [
        "data/regress/colloquial.tsv",
        "data/regress/own_tone.tsv",
        "data/regress/net_terms.tsv",
        "data/forum/ptt.tsv",
        "data/forum/gossip.tsv",
        "data/forum/dcard.tsv",
    ] {
        let cases = load_cases(BufReader::new(File::open(path).unwrap())).unwrap();
        let (mut chars, mut sel0, mut sel1, mut ok0, mut ok1) = (0usize, 0usize, 0usize, 0usize, 0usize);
        let mut fixed = Vec::new();
        let mut broken = Vec::new();
        for c in &cases {
            if c.reading.len() != c.text.chars().count() {
                continue;
            }
            let gold = tai(&c.text);
            let g0 = tai(&base.convert_best_in_context(&c.reading, &[], false, &ctx).unwrap().text);
            let g1 = tai(&with_new.convert_best_in_context(&c.reading, &[], false, &ctx).unwrap().text);
            let s0 = count_sel(&gold, &g0);
            let s1 = count_sel(&gold, &g1);
            chars += c.reading.len();
            sel0 += s0;
            sel1 += s1;
            if s0 == 0 { ok0 += 1; }
            if s1 == 0 { ok1 += 1; }
            if s1 < s0 {
                fixed.push(format!("  [FIX]   gold={gold} | {g0} -> {g1}"));
            } else if s1 > s0 {
                broken.push(format!("  [BREAK] gold={gold} | {g0} -> {g1}"));
            }
        }
        println!(
            "{path:30} base={:.2}/100 ({ok0}/{}) -> new={:.2}/100 ({ok1}/{}) | fixed={} broken={}",
            100.0 * sel0 as f64 / chars as f64,
            cases.len(),
            100.0 * sel1 as f64 / chars as f64,
            cases.len(),
            fixed.len(),
            broken.len()
        );
        for l in &fixed { println!("{l}"); }
        for l in &broken { println!("{l}"); }
    }

    if let Some(out_path) = write_safe {
        let mut f = File::create(out_path).unwrap();
        writeln!(f, "# Curated Taiwan proper nouns, tech/AI, brands, places & modern terms (auto-audited for zero homophone collision).").unwrap();
        for line in &safe_lines {
            writeln!(f, "{line}").unwrap();
        }
        println!("Wrote {} safe words to {out_path}", safe_lines.len());
    }
}
