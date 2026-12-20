// Per-key latency by composition length, up to the item limit, with a real model:
//   cargo run --release -p zhuin-core --example long_latency -- <model dir> <test.tsv> [compositions]
// Joins test sentences into compositions of 200 syllables, typed key by key with tones (and once
// without), English word every ~20 syllables, and reports handle_key time per length bucket.
use std::time::Instant;
use zhuin_core::{bopomofo::parse_reading, keyboard::syllable_keys, load_model, session::Options, Key, Session};

fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let dir = std::path::Path::new(&a[0]);
    let n: usize = a.get(2).and_then(|s| s.parse().ok()).unwrap_or(6);
    let syls: Vec<String> = std::fs::read_to_string(&a[1])
        .unwrap()
        .lines()
        .filter(|l| !l.starts_with('#'))
        .filter_map(|l| l.split_once('\t'))
        .flat_map(|(r, _)| parse_reading(r).into_iter().map(syllable_keys).collect::<Vec<_>>())
        .take(n * 200)
        .collect();
    let mut e = load_model(dir).unwrap();
    let rr = dir.join("rerank");
    if zhuin_core::zlm::ZlmScorer::has_model(&rr) {
        let mut r = zhuin_core::rerank::Rerank::new(Box::new(zhuin_core::zlm::ZlmScorer::load_dir(&rr).unwrap()));
        r.weight = zhuin_core::zlm::ZLM_DEFAULT_WEIGHT;
        let _ = e.rerank.set(r);
    }
    for (name, toneless, english, typo, rerank) in [
        ("toned", false, false, false, true),
        ("toned+english+typo", false, true, true, true),
        ("toned, no rerank", false, true, true, false),
        ("toneless+typo", true, false, true, true),
    ] {
        e.opts.typo = typo;
        e.use_rerank = rerank;
        let mut b: Vec<Vec<f64>> = vec![Vec::new(); 5];
        let mut longest = 0;
        let mut edits: Vec<f64> = Vec::new();
        for comp in syls.chunks(200) {
            let mut s = Session::new();
            s.set_options(Options { toneless, tai: true, mixed_english: english, commit_on_punct: false, ..Options::default() });
            for (i, k) in comp.iter().enumerate() {
                let mut keys = if toneless { k.replace(['3', '4', '6', '7', ' '], "") } else { k.clone() };
                if english && i % 20 == 19 {
                    keys.push_str("google");
                }
                for c in keys.chars() {
                    let t = Instant::now();
                    s.handle_key(&mut e, Key::Char(c), false);
                    b[i / 40].push(t.elapsed().as_secs_f64() * 1000.0);
                }
            }
            longest = longest.max(s.preedit().chars().count());
            // Edits in the middle of the full composition: one syllable deleted, two typed.
            for _ in 0..8 {
                for _ in 0..20 {
                    s.handle_key(&mut e, Key::Left, false);
                }
                let mut keys = vec![Key::Backspace];
                keys.extend(comp.iter().take(2).flat_map(|k| k.chars()).filter(|c| !toneless || !"3467 ".contains(*c)).map(Key::Char));
                for k in keys {
                    let t = Instant::now();
                    s.handle_key(&mut e, k, false);
                    edits.push(t.elapsed().as_secs_f64() * 1000.0);
                }
            }
        }
        println!("{name}: longest composition {longest} characters");
        edits.sort_by(|a, b| a.partial_cmp(b).unwrap());
        println!(
            "  edits in the middle p50 {:6.2}  p95 {:6.2}  max {:7.2} ms",
            edits[edits.len() / 2], edits[edits.len() * 95 / 100], edits[edits.len() - 1]
        );
        for (i, v) in b.iter_mut().enumerate().filter(|(_, v)| !v.is_empty()) {
            v.sort_by(|a, b| a.partial_cmp(b).unwrap());
            let p = |q: f64| v[((v.len() - 1) as f64 * q) as usize];
            println!(
                "  {:3}-{:3} syllables  p50 {:6.2}  p95 {:6.2}  p99 {:6.2}  max {:7.2} ms  >50ms {}/{}",
                i * 40 + 1, i * 40 + 40, p(0.5), p(0.95), p(0.99), p(1.0),
                v.iter().filter(|&&x| x > 50.0).count(), v.len()
            );
        }
    }
}
