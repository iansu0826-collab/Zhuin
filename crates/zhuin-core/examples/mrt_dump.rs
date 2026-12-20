// Fast multi-threaded generator of Stage-2 Minimum Risk Training (MRT) candidate sets.
//
// Reads clean Traditional Chinese clauses (one per line, e.g. from `tools/distill/export_shards_text.py`
// on leak-free shards), assigns exact Taiwan readings via `model.bin`'s lexicon segmentation, runs
// Zhuin's n-gram beam search (`convert`), filters out sentences whose gold text is not in top-N
// (automatically discarding polyphonic reading mismatches), and writes:
//   group_id<TAB>candidate<TAB>ngram_score<TAB>wrong_runs<TAB>wrong_chars<TAB>text before
// An input line may also be `text before<TAB>clause` (`prepare_data.py --windows`): the candidates are
// then those the engine gives after that text.
//
// Usage:
//   cargo run --release -p zhuin-core --example mrt_dump -- \
//     <model-dir> <clauses.txt> <out.tsv> [--nbest 8] [--max-groups 200000] [--easy-keep 0.25] [--threads 4] [--min-len 4] [--toneless]

use std::fs::File;
use std::io::{BufRead, BufReader, BufWriter, Write};
use std::path::Path;
use std::sync::atomic::{AtomicUsize, Ordering};

use zhuin_core::bopomofo::Syllable;
use zhuin_core::engine::{bopomofo_to_stream_tokens, Context};
use zhuin_core::lexicon::UNK;
use zhuin_core::{load_model, Engine};

fn is_han(c: char) -> bool {
    matches!(c as u32, 0x3400..=0x4DBF | 0x4E00..=0x9FFF)
}

/// Exact selections count (maximal runs of wrong/edited characters) and edit distance.
/// Handles both equal-length (toned) and variable-length (toneless segmentation) candidates.
fn diff_metrics(gold: &[char], cand: &[char]) -> (usize, usize) {
    if gold.len() == cand.len() {
        let (mut runs, mut wrong, mut in_run) = (0usize, 0usize, false);
        for (&g, &c) in gold.iter().zip(cand) {
            if g != c {
                wrong += 1;
                if !in_run {
                    runs += 1;
                }
                in_run = true;
            } else {
                in_run = false;
            }
        }
        return (runs, wrong);
    }
    // Variable-length Levenshtein DP + backtrace to count contiguous error spans (runs).
    let (m, n) = (gold.len(), cand.len());
    let mut dp = vec![vec![0usize; n + 1]; m + 1];
    for i in 0..=m {
        dp[i][0] = i;
    }
    for j in 0..=n {
        dp[0][j] = j;
    }
    for i in 1..=m {
        for j in 1..=n {
            let cost = usize::from(gold[i - 1] != cand[j - 1]);
            dp[i][j] = (dp[i - 1][j] + 1).min(dp[i][j - 1] + 1).min(dp[i - 1][j - 1] + cost);
        }
    }
    let edits = dp[m][n];
    let (mut i, mut j) = (m, n);
    let mut runs = 0usize;
    let mut in_err = false;
    while i > 0 || j > 0 {
        if i > 0 && j > 0 && gold[i - 1] == cand[j - 1] && dp[i][j] == dp[i - 1][j - 1] {
            in_err = false;
            i -= 1;
            j -= 1;
        } else {
            if !in_err {
                runs += 1;
                in_err = true;
            }
            if i > 0 && j > 0 && dp[i][j] == dp[i - 1][j - 1] + 1 {
                i -= 1;
                j -= 1;
            } else if i > 0 && dp[i][j] == dp[i - 1][j] + 1 {
                i -= 1;
            } else {
                j -= 1;
            }
        }
    }
    (runs.max(1), edits)
}

/// Segment `clause` with the model's Taiwan lexicon and return its primary reading.
/// Prefers non-alias entries so standard Taiwan readings win; returns `None` if any character lacks a reading.
fn clause_reading(engine: &Engine, clause: &str) -> Option<Vec<Syllable>> {
    let lex = engine.lexicon();
    let best_word = |wid: u32| -> Option<Vec<Syllable>> {
        let mut best_non_alias: Option<(f64, Vec<Syllable>)> = None;
        let mut best_any: Option<(f64, Vec<Syllable>)> = None;
        for eid in lex.word_entry_ids(wid) {
            let e = lex.entry(eid);
            let item = (e.count, e.reading.to_vec());
            if !e.is_alias() {
                if best_non_alias.as_ref().is_none_or(|b| item.0 > b.0) {
                    best_non_alias = Some(item.clone());
                }
            }
            if best_any.as_ref().is_none_or(|b| item.0 > b.0) {
                best_any = Some(item);
            }
        }
        best_non_alias.or(best_any).map(|(_, r)| r)
    };

    let words = lex.segment(clause);
    let mut out = Vec::with_capacity(clause.chars().count());
    for wid in words {
        if wid <= UNK {
            return None;
        }
        out.extend(best_word(wid)?);
    }
    if out.len() == clause.chars().count() && !out.is_empty() {
        Some(out)
    } else {
        None
    }
}

/// Deterministic hash in [0, 1) for reproducible subsampling of already-correct easy sentences.
fn unit_hash(s: &str) -> f64 {
    let mut h: u64 = 0xcbf29ce484222325;
    for b in s.as_bytes() {
        h ^= *b as u64;
        h = h.wrapping_mul(0x100000001b3);
    }
    (h >> 11) as f64 / ((1u64 << 53) as f64)
}

fn flag(args: &[String], name: &str) -> Option<String> {
    args.iter().position(|a| a == name).and_then(|i| args.get(i + 1).cloned())
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.len() < 3 {
        eprintln!(
            "usage: mrt_dump <model-dir> <clauses.txt> <out.tsv> [--nbest 8] [--max-groups 200000] [--easy-keep 0.25] [--threads 4] [--min-len 4] [--toneless]"
        );
        std::process::exit(2);
    }
    let model_dir = Path::new(&args[0]);
    let in_path = Path::new(&args[1]);
    let out_path = Path::new(&args[2]);
    let nbest: usize = flag(&args, "--nbest").and_then(|s| s.parse().ok()).unwrap_or(8);
    let max_groups: usize = flag(&args, "--max-groups").and_then(|s| s.parse().ok()).unwrap_or(200_000);
    let easy_keep: f64 = flag(&args, "--easy-keep").and_then(|s| s.parse().ok()).unwrap_or(0.25);
    // 2 for the short utterances of make_mrt_extra.py
    let min_len: usize = flag(&args, "--min-len").and_then(|s| s.parse().ok()).unwrap_or(4);
    let toneless = args.iter().any(|a| a == "--toneless");
    let threads: usize = flag(&args, "--threads")
        .and_then(|s| s.parse().ok())
        .unwrap_or_else(|| std::thread::available_parallelism().map_or(4, |n| n.get().min(8)));

    let t0 = std::time::Instant::now();
    let engine = load_model(model_dir).unwrap_or_else(|e| {
        eprintln!("failed to load model {}: {e}", model_dir.display());
        std::process::exit(1);
    });
    eprintln!("[mrt_dump] model loaded in {:.2}s; reading clauses...", t0.elapsed().as_secs_f64());

    // Read candidate pure-Han clauses (length min_len..=24, matching typical IME preedit clauses)
    let reader = BufReader::new(File::open(in_path).unwrap());
    let mut clauses: Vec<(String, String)> = Vec::new();
    for line in reader.lines().map_while(Result::ok) {
        let line = line.trim_start_matches('\u{feff}').replace('臺', "台");
        let (before, s) = line.rsplit_once('\t').unwrap_or(("", &line));
        let s = s.trim().to_string();
        let len = s.chars().count();
        if (min_len..=24).contains(&len) && s.chars().all(is_han) {
            clauses.push((before.to_string(), s));
        }
    }
    eprintln!(
        "[mrt_dump] loaded {} clean Han clauses; generating top-{} candidates ({}) on {} threads (easy_keep={})...",
        clauses.len(),
        nbest,
        if toneless { "toneless-stream" } else { "toned" },
        threads,
        easy_keep
    );

    let next_idx = AtomicUsize::new(0);
    let kept_groups = AtomicUsize::new(0);
    let hard_groups = AtomicUsize::new(0);
    let easy_groups = AtomicUsize::new(0);
    let skipped_no_gold = AtomicUsize::new(0);
    let skipped_reading = AtomicUsize::new(0);

    let chunk_results: Vec<Vec<(String, Vec<(String, f64, usize, usize)>)>> = std::thread::scope(|scope| {
        let mut handles = Vec::with_capacity(threads);
        for _ in 0..threads {
            let eng = &engine;
            let cls = &clauses;
            let ni = &next_idx;
            let kg = &kept_groups;
            let hg = &hard_groups;
            let eg = &easy_groups;
            let sng = &skipped_no_gold;
            let sr = &skipped_reading;
            handles.push(scope.spawn(move || {
                let mut local: Vec<(String, Vec<(String, f64, usize, usize)>)> = Vec::new();
                loop {
                    if max_groups > 0 && kg.load(Ordering::Relaxed) >= max_groups {
                        break;
                    }
                    let start = ni.fetch_add(256, Ordering::Relaxed);
                    if start >= cls.len() {
                        break;
                    }
                    let end = (start + 256).min(cls.len());
                    for (before, clause) in &cls[start..end] {
                        if max_groups > 0 && kg.load(Ordering::Relaxed) >= max_groups {
                            break;
                        }
                        let Some(reading) = clause_reading(eng, clause) else {
                            sr.fetch_add(1, Ordering::Relaxed);
                            continue;
                        };
                        let ctx = if before.is_empty() { Context::bos() } else { eng.context_of(before) };
                        let raw_cands: Vec<(String, f64)> = if toneless {
                            let sym_str: String = reading.iter().map(|s| s.with_tone(0).to_string()).collect();
                            let tokens = bopomofo_to_stream_tokens(&sym_str);
                            eng.convert_stream_in_context(&tokens, nbest, &[], false, &ctx)
                                .into_iter()
                                .map(|c| (c.text, c.score))
                                .collect()
                        } else {
                            eng.convert_in_context(&reading, nbest, &[], false, &ctx)
                                .into_iter()
                                .map(|c| (c.text, c.score))
                                .collect()
                        };
                        if raw_cands.len() < 2 {
                            continue;
                        }
                        let gold_chars: Vec<char> = clause.chars().collect();
                        let mut rows: Vec<(String, f64, usize, usize)> = Vec::with_capacity(raw_cands.len());
                        let mut gold_rank: Option<usize> = None;
                        for (i, (raw_text, score)) in raw_cands.into_iter().enumerate() {
                            let text = raw_text.replace('臺', "台");
                            // Deduplicate after 臺->台 normalization
                            if rows.iter().any(|(t, _, _, _)| t == &text) {
                                continue;
                            }
                            let c_chars: Vec<char> = text.chars().collect();
                            let (runs, wchars) = diff_metrics(&gold_chars, &c_chars);
                            if runs == 0 && gold_rank.is_none() {
                                gold_rank = Some(i);
                            }
                            rows.push((text, score, runs, wchars));
                        }
                        let Some(gr) = gold_rank else {
                            sng.fetch_add(1, Ordering::Relaxed);
                            continue;
                        };
                        if rows.len() < 2 {
                            continue;
                        }
                        // Keep ALL hard examples (n-gram top-1 != gold), and subsample easy ones
                        // so MRT focuses on real confusions without forgetting easy calibration.
                        let is_hard = gr > 0;
                        if !is_hard && unit_hash(clause) >= easy_keep {
                            continue;
                        }
                        let prev = kg.fetch_add(1, Ordering::Relaxed);
                        if max_groups > 0 && prev >= max_groups {
                            break;
                        }
                        if is_hard {
                            hg.fetch_add(1, Ordering::Relaxed);
                        } else {
                            eg.fetch_add(1, Ordering::Relaxed);
                        }
                        local.push((ctx.neural().to_string(), rows));
                    }
                }
                local
            }));
        }
        handles.into_iter().map(|h| h.join().unwrap()).collect()
    });

    if let Some(parent) = out_path.parent() {
        if !parent.as_os_str().is_empty() {
            let _ = std::fs::create_dir_all(parent);
        }
    }
    let mut w = BufWriter::new(File::create(out_path).unwrap());
    let mut gid = 0usize;
    let mut total_rows = 0usize;
    for chunk in chunk_results {
        for (before, rows) in chunk {
            for (cand, score, runs, wchars) in rows {
                writeln!(w, "{gid}\t{cand}\t{score:.4}\t{runs}\t{wchars}\t{before}").unwrap();
                total_rows += 1;
            }
            gid += 1;
        }
    }
    w.flush().unwrap();
    eprintln!(
        "[mrt_dump] done in {:.1}s -> {} ({gid} groups: {} hard + {} easy, {total_rows} candidates; skipped_no_gold={}, skipped_reading={})",
        t0.elapsed().as_secs_f64(),
        out_path.display(),
        hard_groups.load(Ordering::Relaxed),
        easy_groups.load(Ordering::Relaxed),
        skipped_no_gold.load(Ordering::Relaxed),
        skipped_reading.load(Ordering::Relaxed)
    );
}
