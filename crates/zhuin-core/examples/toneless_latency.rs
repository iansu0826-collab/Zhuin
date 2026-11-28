// Per-key latency of toneless typing with a real model, one feature switched on at a time:
//   cargo run --release -p zhuin-core --example toneless_latency -- <model dir> <test.tsv> [sentences]
// Each sentence of the test set (reading<TAB>text) is typed as one toneless key stream (no tone
// keys, no spaces), key by key, and every key's handle_key time is recorded. Prints p50 / p99 /
// max per configuration and the slowest keys of the heaviest configuration.
// Env: JOIN=<n> types n sentences as one composition; CACHE=0 turns the toneless beam cache off;
// CHECK=1 also types every key into a second engine with the cache off and asserts that the
// compositions are identical.
use std::time::Instant;
use zhuin_core::{bopomofo::parse_reading, keyboard::syllable_keys, load_model, session::Options, Key, Session};

fn pct(v: &mut [f64], p: f64) -> f64 {
    v.sort_by(|a, b| a.partial_cmp(b).unwrap());
    v[((v.len() - 1) as f64 * p) as usize]
}

fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let dir = std::path::Path::new(&a[0]);
    let n: usize = a.get(2).and_then(|s| s.parse().ok()).unwrap_or(300);
    let mut streams = Vec::new();
    for line in std::fs::read_to_string(&a[1]).unwrap().lines() {
        if line.starts_with('#') {
            continue;
        }
        let Some((reading, _)) = line.split_once('\t') else { continue };
        let keys: String = parse_reading(reading)
            .into_iter()
            .map(syllable_keys)
            .collect::<String>()
            .chars()
            .filter(|c| !matches!(c, '3' | '4' | '6' | '7' | ' '))
            .collect();
        if !keys.is_empty() {
            streams.push(keys);
        }
        if streams.len() >= n {
            break;
        }
    }
    let join: usize = std::env::var("JOIN").ok().and_then(|s| s.parse().ok()).unwrap_or(1).max(1);
    let mut streams: Vec<String> = streams.chunks(join).map(|c| c.concat()).collect();
    let env_on = |k: &str| std::env::var(k).is_ok_and(|v| v == "1");
    // RANDOM=1: adversarial streams of 30 random Bopomofo keys instead (many unknown symbols,
    // repeated and adjacent keys: the worst case for the extra-keystroke detector).
    if env_on("RANDOM") {
        const KEYS: &[u8] = b"1qaz2wsxedcrfv5tgbyhnujm8ik,9ol.0p;/-";
        let mut seed = 0x9E37_79B9_7F4A_7C15u64;
        streams = (0..streams.len())
            .map(|_| {
                (0..30)
                    .map(|_| {
                        seed ^= seed << 13;
                        seed ^= seed >> 7;
                        seed ^= seed << 17;
                        KEYS[(seed % KEYS.len() as u64) as usize] as char
                    })
                    .collect()
            })
            .collect();
    }
    let mut e = load_model(dir).unwrap();
    let rr = dir.join("rerank");
    if zhuin_core::zlm::ZlmScorer::has_model(&rr) {
        let s = zhuin_core::zlm::ZlmScorer::load_dir(&rr).unwrap();
        let mut r = zhuin_core::rerank::Rerank::new(Box::new(s));
        r.weight = zhuin_core::zlm::ZLM_DEFAULT_WEIGHT;
        let _ = e.rerank.set(r);
    }
    e.stream_beam_cache = std::env::var("CACHE").map_or(true, |v| v != "0");
    let mut check = env_on("CHECK").then(|| {
        let mut c = load_model(dir).unwrap();
        c.rerank = e.rerank.clone();
        c.stream_beam_cache = false;
        c
    });
    let mut mismatches = 0usize;
    println!("{} toneless streams, {} keys", streams.len(), streams.iter().map(|s| s.len()).sum::<usize>());
    let configs: [(&str, bool, u8, bool); 5] = [
        ("toneless", false, 0, false),
        ("+rerank", false, 0, true),
        ("+typo", true, 0, false),
        ("+fuzzy(all 4)", false, 15, false),
        ("+typo+fuzzy+rerank", true, 15, true),
    ];
    for (name, typo, fuzzy, rerank) in configs {
        e.opts.typo = typo;
        e.opts.fuzzy = fuzzy;
        e.use_rerank = rerank;
        if let Some(c) = check.as_mut() {
            c.opts.typo = typo;
            c.opts.fuzzy = fuzzy;
            c.use_rerank = rerank;
        }
        let mut lat = Vec::new();
        let mut slow: Vec<(f64, String, usize)> = Vec::new();
        for keys in &streams {
            let mut s = Session::new();
            s.set_options(Options { toneless: true, tai: true, ..Options::default() });
            let mut s2 = Session::new();
            s2.set_options(Options { toneless: true, tai: true, ..Options::default() });
            for (i, c) in keys.chars().enumerate() {
                let t = Instant::now();
                s.handle_key(&mut e, Key::Char(c), false);
                let ms = t.elapsed().as_secs_f64() * 1000.0;
                if let Some(ce) = check.as_mut() {
                    s2.handle_key(ce, Key::Char(c), false);
                    if s.preedit() != s2.preedit() {
                        mismatches += 1;
                        eprintln!("MISMATCH {name} key {} of {keys:?}: {:?} vs {:?}", i + 1, s.preedit(), s2.preedit());
                    }
                }
                lat.push(ms);
                slow.push((ms, keys.clone(), i + 1));
            }
        }
        let over50 = lat.iter().filter(|&&x| x > 50.0).count();
        let total = lat.len();
        println!(
            "{name:22} p50 {:6.2} ms  p95 {:6.2}  p99 {:7.2}  max {:8.2}  keys>50ms {over50}/{total}",
            pct(&mut lat, 0.5),
            pct(&mut lat, 0.95),
            pct(&mut lat, 0.99),
            pct(&mut lat, 1.0)
        );
        if name.starts_with("+typo+fuzzy") {
            slow.sort_by(|a, b| b.0.partial_cmp(&a.0).unwrap());
            for (ms, keys, at) in slow.iter().take(5) {
                println!("    slow {ms:8.2} ms at key {at:2} of {keys:?}");
            }
        }
    }
    if check.is_some() {
        println!("cache on/off mismatches: {mismatches}");
        assert_eq!(mismatches, 0);
    }
}
