use std::fs::{self, File};
use std::io::{BufReader, BufWriter, Read};
use std::path::{Path, PathBuf};
use std::process::exit;

use zhuin_core::bopomofo::parse_reading;
use zhuin_core::eval::load_cases;
use zhuin_core::keyboard::keys_to_syllables;
use zhuin_core::lexicon::Lexicon;
use zhuin_core::{load_model, train};

const USAGE: &str = "\
zhuin - Zhuyin conversion engine tools
Copyright (C) 2026 Zhuin Contributors. Licensed under GNU GPL-3.0-only (NO WARRANTY).
Source & third-party notices: https://github.com/iansu0826-collab/Zhuin (see LICENSE, THIRD_PARTY_NOTICES.txt)

USAGE:
  zhuin --version | --help
  zhuin train   --lexicon <words.tsv> --corpus <text>... --out <model-dir> [--trigram-min N] [--bigram-min N] [--ctx-min N]
                [--prior <word freq file> [--prior-weight W]] [--merge <new words file>] [--join <words file>] [--list-only <rare chars file>] [--primary <char readings file>]
  zhuin count-words --words <file> --corpus <segmented text>...   (occurrences, single or adjacent tokens joined)
  zhuin eval    --model <dir> --test <test.tsv> [--order 1|2|3] [--no-tone | --toneless-stream] [--gamma G] [--gamma-short G] [--start-mix M] [--nbest N] [--strict-light] [--tai] [--typo [--typo-penalty P] [--typo-penalty-invalid P]] [--inject-typos R [--seed N]] [--rerank <dir> [--rerank-weight W] [--rerank-nbest N] [--rerank-nbest-toneless N] [--rerank-pool N] [--rerank-refine N] [--rerank-steps N]] [--split-context] [--by-key] [--verbose]
                (third column of the test file: the text before the cursor; --split-context: convert the second half of each clause of 10+ characters after its first half)
  zhuin eval-mixed --model <dir> [--test <mixed.tsv>] [--zh-test <zh.tsv>...] [--after-english <zh.tsv>...] [--en-words <words.txt> [--en-top N]] [--verbose]
  zhuin candidates --model <dir> --keys <dachen keys> [--toneless]   (candidate list for the word at the end; uppercase = Shift+letter)
  zhuin convert --model <dir> (--keys <dachen keys> | --zhuyin <ㄋㄧˇ ㄏㄠˇ>) [--toneless] [--nbest N] [--user <learning file>] [--words <user_words.tsv>]
  zhuin prune   --model <dir> --out <out.bin> [--bigram-min N] [--trigram-min N]   (compact pruned model.bin for WASM/web)
  zhuin pack-zhn4 --model <dir> --out <out.bin>   (convert ZHN3 model.bin to zero-copy ZHN4 format)
";

fn die(msg: &str) -> ! {
    eprintln!("error: {}\n\n{}", msg, USAGE);
    exit(2);
}

fn flag(args: &[String], name: &str) -> Option<String> {
    args.iter().position(|a| a == name).and_then(|i| args.get(i + 1).cloned())
}
fn flags(args: &[String], name: &str) -> Vec<String> {
    let mut out = Vec::new();
    let mut i = 0;
    while i < args.len() {
        if args[i] == name {
            i += 1;
            while i < args.len() && !args[i].starts_with("--") {
                out.push(args[i].clone());
                i += 1;
            }
        } else {
            i += 1;
        }
    }
    out
}
fn has(args: &[String], name: &str) -> bool {
    args.iter().any(|a| a == name)
}
fn req(args: &[String], name: &str) -> String {
    flag(args, name).unwrap_or_else(|| die(&format!("missing {}", name)))
}

fn load_rerank(engine: &zhuin_core::Engine, dir: &Path, args: &[String]) {
    let t = std::time::Instant::now();
    if !zhuin_core::zlm::ZlmScorer::has_model(dir) {
        die(&format!("no rerank.zlm/best.zlm + vocab.tsv in {}", dir.display()));
    }
    let scorer = zhuin_core::zlm::ZlmScorer::load_dir(dir).unwrap_or_else(|e| die(&format!("rerank (ZLM1): {e}")));
    let mut r = zhuin_core::rerank::Rerank::new(Box::new(scorer));
    r.weight = zhuin_core::zlm::ZLM_DEFAULT_WEIGHT;
    let num = |name: &str| flag(args, name).and_then(|s| s.parse::<usize>().ok());
    r.weight = flag(args, "--rerank-weight").and_then(|s| s.parse().ok()).unwrap_or(r.weight);
    r.nbest = num("--rerank-nbest").unwrap_or(r.nbest);
    r.nbest_toneless = num("--rerank-nbest-toneless").unwrap_or(r.nbest_toneless);
    r.pool = num("--rerank-pool").unwrap_or(r.pool);
    r.max_steps = num("--rerank-steps").unwrap_or(if has(args, "--by-key") {
        r.max_steps
    } else {
        usize::MAX // the limit is for a key at a time, not for a whole sentence at once
    });
    r.refine = num("--rerank-refine").unwrap_or(r.refine);
    eprintln!("rerank (ZLM1): loaded in {:.2}ms (weight {}, {} / {} toneless of {}, then {})", t.elapsed().as_secs_f64() * 1000.0, r.weight, r.nbest, r.nbest_toneless, r.pool, r.refine);
    let _ = engine.rerank.set(r);
}

struct MultiFileReader {
    paths: Vec<String>,
    idx: usize,
    cur: Option<File>,
    sep: bool,
}

impl MultiFileReader {
    fn new(paths: Vec<String>) -> Self {
        Self { paths, idx: 0, cur: None, sep: false }
    }
}

impl Read for MultiFileReader {
    fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
        if buf.is_empty() {
            return Ok(0);
        }
        loop {
            if self.sep {
                self.sep = false;
                buf[0] = b'\n';
                return Ok(1);
            }
            if let Some(f) = &mut self.cur {
                let n = f.read(buf)?;
                if n > 0 {
                    return Ok(n);
                }
                self.cur = None;
                self.sep = true;
                continue;
            }
            if self.idx >= self.paths.len() {
                return Ok(0);
            }
            let f = File::open(&self.paths[self.idx])?;
            self.idx += 1;
            self.cur = Some(f);
        }
    }
}

fn main() -> std::io::Result<()> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let Some(cmd) = args.first().map(|s| s.as_str()) else { die("missing command") };
    let rest = &args[1..];
    match cmd {
        "--version" | "-V" => {
            println!("zhuin {} — Copyright (C) 2026 Zhuin Contributors", env!("CARGO_PKG_VERSION"));
            println!("License GPL-3.0-only: GNU GPL version 3 <https://www.gnu.org/licenses/gpl-3.0.html>.");
            println!("This is free software: you are free to change and redistribute it.");
            println!("There is NO WARRANTY, to the extent permitted by law.");
            println!("Source & third-party notices: https://github.com/iansu0826-collab/Zhuin");
            return Ok(());
        }
        "--help" | "-h" => {
            print!("{}", USAGE);
            return Ok(());
        }
        "train" => {
            let lex_path = req(rest, "--lexicon");
            let corpora = flags(rest, "--corpus");
            let out = PathBuf::from(req(rest, "--out"));
            if corpora.is_empty() {
                die("missing --corpus");
            }
            let mut lex = Lexicon::new();
            let n = lex.load_tsv(BufReader::new(File::open(&lex_path)?))?;
            eprintln!("lexicon: {} lines, {} entries", n, lex.num_entries());
            // Chain all corpus files into one reader.
            let mut prune = zhuin_core::Prune::default();
            if let Some(v) = flag(rest, "--trigram-min").and_then(|s| s.parse().ok()) {
                prune.min_tri = v;
            }
            if let Some(v) = flag(rest, "--bigram-min").and_then(|s| s.parse().ok()) {
                prune.min_bi = v;
            }
            if let Some(v) = flag(rest, "--ctx-min").and_then(|s| s.parse().ok()) {
                prune.min_ctx = v;
            }
            // Stream all corpus files sequentially without keeping all file handles open.
            let reader = MultiFileReader::new(corpora);
            let prior = match flag(rest, "--prior") {
                Some(path) => {
                    let weight = flag(rest, "--prior-weight").and_then(|s| s.parse().ok()).unwrap_or(0.5);
                    let mut freq = std::collections::HashMap::new();
                    for line in fs::read_to_string(&path)?.lines() {
                        let mut it = line.split_whitespace();
                        if let (Some(w), Some(f)) = (it.next(), it.next().and_then(|f| f.parse::<f64>().ok())) {
                            freq.insert(w.to_string(), f);
                        }
                    }
                    eprintln!("prior: {} words, weight {}", freq.len(), weight);
                    Some(train::Prior { freq, weight })
                }
                None => None,
            };
            // --merge <words file>: words (first column) to find in runs of single characters.
            let merge: Option<std::collections::HashSet<String>> = flag(rest, "--merge").map(|p| {
                let text = std::fs::read_to_string(&p).unwrap_or_else(|e| die(&format!("{p}: {e}")));
                let set: std::collections::HashSet<String> =
                    text.lines().filter_map(|l| l.split('\t').next()).filter(|w| w.chars().count() >= 2).map(String::from).collect();
                eprintln!("merge: {} words", set.len());
                set
            });
            // --list-only <file>: words (first column) offered in candidate lists but never counted.
            let list_only: Option<std::collections::HashSet<String>> = flag(rest, "--list-only").map(|p| {
                let text = std::fs::read_to_string(&p).unwrap_or_else(|e| die(&format!("{p}: {e}")));
                let set: std::collections::HashSet<String> =
                    text.lines().filter_map(|l| l.split('\t').next()).filter(|w| !w.is_empty()).map(String::from).collect();
                eprintln!("list-only: {} words", set.len());
                set
            });
            // --primary <file>: "word<TAB>reading" lines, the most common reading of each character
            // (and word) that has several.
            let primary: Option<std::collections::HashMap<String, Vec<zhuin_core::bopomofo::Syllable>>> = flag(rest, "--primary").map(|p| {
                let text = std::fs::read_to_string(&p).unwrap_or_else(|e| die(&format!("{p}: {e}")));
                let map: std::collections::HashMap<_, _> = text
                    .lines()
                    .filter_map(|l| {
                        let (c, r) = l.split_once('\t')?;
                        let syl = zhuin_core::bopomofo::parse_reading(r.trim());
                        (syl.len() == c.chars().count()).then(|| (c.to_string(), syl))
                    })
                    .collect();
                eprintln!("primary readings: {}", map.len());
                map
            });
            // --join <words file>: words (first column) to form from adjacent tokens of a segmented corpus.
            let join: Option<std::collections::HashSet<String>> = flag(rest, "--join").map(|p| {
                let text = std::fs::read_to_string(&p).unwrap_or_else(|e| die(&format!("{p}: {e}")));
                let set: std::collections::HashSet<String> =
                    text.lines().filter_map(|l| l.split('\t').next()).filter(|w| w.chars().count() >= 2).map(String::from).collect();
                eprintln!("join: {} words", set.len());
                set
            });
            let extra = train::TrainExtra { merge: merge.as_ref(), list_only: list_only.as_ref(), primary: primary.as_ref(), join: join.as_ref() };
            let lm = train::train_ext(&mut lex, BufReader::with_capacity(1 << 20, reader), prune, prior.as_ref(), &extra)?;
            fs::create_dir_all(&out)?;
            lex.write_tsv(BufWriter::new(File::create(out.join("lexicon.tsv"))?))?;
            zhuin_core::model::write_bin(&lex, &lm, BufWriter::new(File::create(out.join("model.bin"))?))?;
            eprintln!(
                "wrote model to {} ({} bigrams, {} trigram contexts, {} trigrams)",
                out.display(),
                lm.num_bigrams(),
                lm.num_contexts(),
                lm.num_trigrams()
            );
        }
        "count-words" => {
            // How often each word of --words occurs in segmented corpora: as one token, or as
            // adjacent tokens joined (as `train --join` would). Prints word<TAB>count (count > 0).
            let words_path = req(rest, "--words");
            let text = fs::read_to_string(&words_path)?;
            let set: std::collections::HashSet<String> =
                text.lines().filter_map(|l| l.split('\t').next()).filter(|w| !w.is_empty()).map(String::from).collect();
            let mut counts: std::collections::HashMap<String, u64> = std::collections::HashMap::new();
            for p in flags(rest, "--corpus") {
                use std::io::BufRead;
                let r = BufReader::with_capacity(1 << 20, File::open(&p)?);
                for line in r.lines() {
                    let line = line?;
                    let raw: Vec<&str> = line.split_whitespace().collect();
                    for t in train::join_tokens(&raw, &set) {
                        if set.contains(t.as_ref()) {
                            *counts.entry(t.into_owned()).or_default() += 1;
                        }
                    }
                }
            }
            let mut all: Vec<_> = counts.into_iter().collect();
            all.sort_by(|a, b| b.1.cmp(&a.1).then(a.0.cmp(&b.0)));
            use std::io::Write;
            let mut out = BufWriter::new(std::io::stdout().lock());
            for (w, n) in all {
                writeln!(out, "{w}\t{n}")?;
            }
        }
        "eval" => {
            let mut engine = load_model(Path::new(&req(rest, "--model")))?;
            if let Some(o) = flag(rest, "--order").and_then(|s| s.parse::<u8>().ok()) {
                engine.lm.order = o.clamp(1, 3);
            }
            if let Some(g) = flag(rest, "--gamma").and_then(|s| s.parse().ok()) {
                engine.opts.prior_gamma = g;
            }
            if let Some(g) = flag(rest, "--gamma-short").and_then(|s| s.parse().ok()) {
                engine.opts.prior_gamma_short = g;
            }
            if let Some(m) = flag(rest, "--start-mix").and_then(|s| s.parse().ok()) {
                engine.lm.start_mix = m;
            }
            if let Some(m) = flag(rest, "--lone-mix").and_then(|s| s.parse().ok()) {
                engine.opts.lone_mix = m;
            }
            if let Some(w) = flag(rest, "--words") {
                engine.load_user_words(BufReader::new(File::open(&w)?))?;
            }
            if has(rest, "--strict-light") {
                engine.opts.light_tone_lenient = false; // the setting "light tones with any tone" off
            }
            // --rerank <dir>: rerank the n-best with ZLM1 in <dir>
            if let Some(dir) = flag(rest, "--rerank") {
                load_rerank(&engine, Path::new(&dir), rest);
            }
            // --by-key: convert after every key as when typing (slower).
            let by_key = has(rest, "--by-key");
            engine.use_rerank = engine.rerank.get().is_some();
            let nbest = flag(rest, "--nbest").and_then(|s| s.parse().ok()).unwrap_or(5);
            let mut cases = load_cases(BufReader::new(File::open(req(rest, "--test"))?))?;
            if has(rest, "--split-context") {
                cases = zhuin_core::eval::split_cases(cases, 10);
            }
            // --typo: adjacent-key typos matched (--typo-penalty, --typo-penalty-invalid: their costs)
            if has(rest, "--typo") {
                engine.opts.typo = true;
            }
            if let Some(v) = flag(rest, "--typo-penalty").and_then(|s| s.parse().ok()) {
                engine.opts.typo_penalty = v;
            }
            if let Some(v) = flag(rest, "--typo-penalty-invalid").and_then(|s| s.parse().ok()) {
                engine.opts.typo_penalty_invalid = v;
            }
            // --inject-typos R: each syllable typed with one neighbouring key (same kind) with
            // probability R, as a fast typist would (--seed N), to measure typo correction.
            if let Some(rate) = flag(rest, "--inject-typos").and_then(|s| s.parse::<f64>().ok()) {
                let seed: u64 = flag(rest, "--seed").and_then(|s| s.parse().ok()).unwrap_or(1);
                let mut x: u64 = if seed == 0 { 0x9e37_79b9_7f4a_7c15 } else { seed };
                let mut rnd = move || {
                    x ^= x << 13;
                    x ^= x >> 7;
                    x ^= x << 17;
                    (x >> 11) as f64 / (1u64 << 53) as f64
                };
                let (mut n, mut hit) = (0, 0);
                for c in cases.iter_mut() {
                    for syl in c.reading.iter_mut() {
                        n += 1;
                        if rnd() < rate {
                            let alts = engine.typo_alts(*syl);
                            if !alts.is_empty() {
                                *syl = alts[(rnd() * alts.len() as f64) as usize % alts.len()];
                                hit += 1;
                            }
                        }
                    }
                }
                println!("typos injected          : {hit} of {n} syllables");
            }
            // --learn: as a user correcting and committing each sentence in order (learning on);
            // --no-last-words: without using corrected words anywhere (0.12.2 behaviour).
            let t0 = std::time::Instant::now();
            let rep = if has(rest, "--learn") {
                engine.use_last_words = !has(rest, "--no-last-words");
                if let Some(v) = flag(rest, "--learned-loss").and_then(|s| s.parse().ok()) {
                    engine.opts.learned_max_loss = v;
                }
                zhuin_core::eval::evaluate_learning(&mut engine, &cases, has(rest, "--verbose"))
            } else if has(rest, "--toneless-stream") {
                let tai = |t: &str| t.replace('臺', "台");
                let same = |t: &str| t.to_string();
                let shown: &dyn Fn(&str) -> String = if has(rest, "--tai") { &tai } else { &same };
                zhuin_core::eval::evaluate_toneless_stream(&engine, &cases, nbest, has(rest, "--verbose"), by_key, shown)
            } else {
                // --tai: 臺 shown as 台, as the session does by default
                let tai = |t: &str| t.replace('臺', "台");
                let same = |t: &str| t.to_string();
                let shown: &dyn Fn(&str) -> String = if has(rest, "--tai") { &tai } else { &same };
                zhuin_core::eval::evaluate_shown(&engine, &cases, nbest, has(rest, "--no-tone"), has(rest, "--verbose"), by_key, shown)
            };
            let elapsed = t0.elapsed().as_secs_f64() * 1000.0;
            println!("{}", rep);
            if rep.sentences > 0 {
                println!("elapsed                  : {:.1} ms ({:.2} ms/sent)", elapsed, elapsed / rep.sentences as f64);
            }
        }
        "eval-mixed" => {
            let mut engine = load_model(Path::new(&req(rest, "--model")))?;
            let verbose = has(rest, "--verbose");
            if let Some(p) = flag(rest, "--test") {
                let cases = zhuin_core::eval::load_mixed_cases(BufReader::new(File::open(&p)?))?;
                let rep = zhuin_core::eval::evaluate_mixed(&mut engine, &cases, verbose);
                println!("== Mixed test ({p}) ==\n{rep}");
            }
            for zp in flags(rest, "--zh-test") {
                let cases = load_cases(BufReader::new(File::open(&zp)?))?;
                let (sents, bad_s, syls, bad_c) = zhuin_core::eval::evaluate_zh_false_english(&mut engine, &cases, verbose);
                println!(
                    "== Pure Chinese false-English ({zp}) ==\n  sentences: {bad_s} / {sents} ({:.3}%), ascii chars: {bad_c} / {syls} syls",
                    if sents == 0 { 0.0 } else { 100.0 * bad_s as f64 / sents as f64 }
                );
            }
            for zp in flags(rest, "--after-english") {
                let cases = load_cases(BufReader::new(File::open(&zp)?))?;
                let rep = zhuin_core::eval::evaluate_after_english(&mut engine, &cases, 200, verbose);
                println!("== Chinese right after English ({zp}) ==\n{rep}");
            }
            if let Some(ep) = flag(rest, "--en-words") {
                let top = flag(rest, "--en-top").and_then(|s| s.parse::<usize>().ok()).unwrap_or(5000);
                let text = fs::read_to_string(&ep)?;
                let words: Vec<String> = text
                    .lines()
                    .filter_map(|l| l.split_whitespace().next())
                    .filter(|w| !w.is_empty() && w.chars().all(|c| c.is_ascii_lowercase()))
                    .take(top)
                    .map(String::from)
                    .collect();
                let (total, exact, exact_or_cand) = zhuin_core::eval::evaluate_en_wordlist(&mut engine, &words, verbose);
                println!(
                    "== English wordlist ({ep}, top {total}) ==\n  auto exact   : {exact} / {total} ({:.2}%)\n  exact+cand   : {exact_or_cand} / {total} ({:.2}%)",
                    if total == 0 { 0.0 } else { 100.0 * exact as f64 / total as f64 },
                    if total == 0 { 0.0 } else { 100.0 * exact_or_cand as f64 / total as f64 }
                );
            }
        }
        "candidates" => {
            let mut engine = load_model(Path::new(&req(rest, "--model")))?;
            let keys = req(rest, "--keys");
            let mut s = zhuin_core::Session::new();
            if has(rest, "--toneless") {
                let mut o = s.options().clone();
                o.toneless = true;
                s.set_options(o);
            }
            // An uppercase letter is typed as Shift+letter.
            for c in keys.chars() {
                let shift = c.is_ascii_uppercase();
                s.handle_key(&mut engine, zhuin_core::Key::Char(c.to_ascii_lowercase()), shift);
            }
            println!("preedit: {}", s.preedit());
            s.handle_key(&mut engine, zhuin_core::Key::Down, false);
            let pages = s.page_count().max(1);
            for p in 0..pages {
                let page: Vec<String> = s.page_candidates().iter().map(|(k, t)| format!("{k}.{t}")).collect();
                println!("page {}/{}: {}", p + 1, pages, page.join("  "));
                s.handle_key(&mut engine, zhuin_core::Key::PageDown, false);
            }
        }
        "convert" => {
            let mut engine = load_model(Path::new(&req(rest, "--model")))?;
            if let Some(u) = flag(rest, "--user") {
                if let Ok(f) = File::open(&u) {
                    engine.load_user(BufReader::new(f))?;
                }
            }
            if let Some(m) = flag(rest, "--user-margin").and_then(|s| s.parse().ok()) {
                engine.opts.user_margin = m;
            }
            if let Some(w) = flag(rest, "--words") {
                engine.load_user_words(BufReader::new(File::open(&w)?))?;
            }
            if let Some(g) = flag(rest, "--gamma").and_then(|s| s.parse().ok()) {
                engine.opts.prior_gamma = g;
            }
            let nbest = flag(rest, "--nbest").and_then(|s| s.parse().ok()).unwrap_or(5);
            if has(rest, "--toneless") {
                let bopo = if let Some(k) = flag(rest, "--keys") {
                    zhuin_core::keyboard::keys_to_bopomofo(&k)
                } else if let Some(z) = flag(rest, "--zhuyin") {
                    z
                } else {
                    die("need --keys or --zhuyin")
                };
                let tokens = zhuin_core::engine::bopomofo_to_stream_tokens(&bopo);
                for (i, c) in engine
                    .convert_stream_in_context(&tokens, nbest, &[], false, &zhuin_core::engine::Context::bos())
                    .iter()
                    .enumerate()
                {
                    println!("{}. {}  ({:.2})", i + 1, c.text, c.score);
                }
            } else {
                let input = if let Some(k) = flag(rest, "--keys") {
                    keys_to_syllables(&k)
                } else if let Some(z) = flag(rest, "--zhuyin") {
                    parse_reading(&z)
                } else {
                    die("need --keys or --zhuyin")
                };
                for (i, c) in engine.convert(&input, nbest).iter().enumerate() {
                    println!("{}. {}  ({:.2})", i + 1, c.text, c.score);
                }
            }
        }
        "pack-zhn4" => {
            let model_dir = req(rest, "--model");
            let out_path = req(rest, "--out");
            let (lex, lm) = zhuin_core::model::open_model(&Path::new(&model_dir).join("model.bin"))?;
            if let Some(p) = Path::new(&out_path).parent() {
                if !p.as_os_str().is_empty() {
                    fs::create_dir_all(p)?;
                }
            }
            let mut w = BufWriter::new(File::create(&out_path)?);
            zhuin_core::model::write_bin(&lex, &lm, &mut w)?;
            drop(w);
            let sz = fs::metadata(&out_path)?.len() as f64 / (1024.0 * 1024.0);
            eprintln!("packed {} -> {} ({:.2} MB, ZHN4 zero-copy lexicon)", model_dir, out_path, sz);
        }
        "prune" => {
            let model_dir = req(rest, "--model");
            let out_path = req(rest, "--out");
            let min_bi: f32 = flag(rest, "--bigram-min").and_then(|s| s.parse().ok()).unwrap_or(50.0);
            let min_tri: f32 = flag(rest, "--trigram-min").and_then(|s| s.parse().ok()).unwrap_or(f32::INFINITY);
            let (lex, lm) = zhuin_core::model::open_model(&Path::new(&model_dir).join("model.bin"))?;
            let before_bi = lm.num_bigrams();
            let before_tri = lm.num_trigrams();
            let pruned = lm.prune_copy(min_bi, min_tri);
            if let Some(p) = Path::new(&out_path).parent() {
                if !p.as_os_str().is_empty() {
                    fs::create_dir_all(p)?;
                }
            }
            let mut w = BufWriter::new(File::create(&out_path)?);
            zhuin_core::model::write_bin(&lex, &pruned, &mut w)?;
            drop(w);
            let sz = fs::metadata(&out_path)?.len() as f64 / (1024.0 * 1024.0);
            eprintln!(
                "pruned {} -> {} ({:.2} MB): bigrams {} -> {}, trigrams {} -> {}",
                model_dir,
                out_path,
                sz,
                before_bi,
                pruned.num_bigrams(),
                before_tri,
                pruned.num_trigrams()
            );
        }
        _ => die("unknown command"),
    }
    Ok(())
}
