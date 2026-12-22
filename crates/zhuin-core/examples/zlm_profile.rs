// Where the neural reranker spends its time, per key:
//   cargo run --release -p zhuin-core --features zlm-profile --example zlm_profile -- <model dir> <test.tsv> [sentences] [rerank dir]
// Toned: every syllable prefix of each sentence converted with a 64-character context (as the
// latency tool does). Toneless: each sentence typed key by key without tones through a Session.
// Reports, for all keys and for the slowest 5%, the share of key time spent in the reranker and
// how that splits into context prefill, candidate steps, lm_head (vocabulary softmax) and attention.
use std::time::Instant;
use zhuin_core::{
    bopomofo::parse_reading,
    engine::Context,
    keyboard::syllable_keys,
    load_model,
    rerank::Rerank,
    session::Options,
    zlm::{prof, ZlmScorer, ZLM_DEFAULT_WEIGHT},
    Key, Session,
};

struct KeyStat {
    ms: f64,
    c: [u64; 12],
}

fn report(name: &str, keys: &mut [KeyStat]) {
    keys.sort_by(|a, b| a.ms.partial_cmp(&b.ms).unwrap());
    let n = keys.len();
    let pct = |q: f64| keys[((n - 1) as f64 * q) as usize].ms;
    println!("== {name}: {n} keys, p50 {:.2} ms, p95 {:.2}, max {:.2}", pct(0.5), pct(0.95), pct(1.0));
    for (label, part) in [("all keys", &keys[..]), ("slowest 5%", &keys[n - n / 20..])] {
        let mut c = [0u64; 12];
        let mut ms = 0.0;
        for k in part {
            ms += k.ms;
            for i in 0..12 {
                c[i] += k.c[i];
            }
        }
        let m = part.len() as f64;
        let share = |i: usize| 100.0 * c[i] as f64 / 1e6 / ms;
        println!(
            "  {label:10}: {:.2} ms/key, reranker {:.0}% (context prefill {:.0}%, candidate steps {:.0}%, lm_head {:.0}%, of which attention {:.0}%)",
            ms / m,
            share(5),
            share(6),
            share(7),
            share(8),
            share(9),
        );
        println!(
            "              per key: {:.2} reranker calls, {:.1} candidates, {:.1} prefill steps, {:.1} candidate steps, {:.1} lm_head rows; {:.1} us per step",
            c[0] as f64 / m,
            c[1] as f64 / m,
            c[2] as f64 / m,
            c[3] as f64 / m,
            c[4] as f64 / m,
            (c[6] + c[7]) as f64 / 1e3 / (c[2] + c[3]).max(1) as f64,
        );
        println!(
            "              {:.1} batched levels/key ({:.1} nodes per level), matrix products {:.0}% of key time",
            c[10] as f64 / m,
            c[3] as f64 / c[10].max(1) as f64,
            share(11),
        );
    }
}

fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let dir = std::path::Path::new(&a[0]);
    let n: usize = a.get(2).and_then(|s| s.parse().ok()).unwrap_or(200);
    let rr = a.get(3).map_or(dir.join("rerank"), std::path::PathBuf::from);
    let readings: Vec<_> = std::fs::read_to_string(&a[1])
        .unwrap()
        .lines()
        .filter(|l| !l.starts_with('#'))
        .filter_map(|l| l.split_once('\t').map(|(r, _)| parse_reading(r)))
        .take(n)
        .collect();
    let mut e = load_model(dir).unwrap();
    e.use_rerank = true;
    let mut r = Rerank::new(Box::new(ZlmScorer::load_dir(&rr).unwrap()));
    r.weight = ZLM_DEFAULT_WEIGHT;
    assert!(e.rerank.set(r).is_ok());

    let ctx: Context = e.context_of("我女朋友的媽媽昨天生日，我們全家一起去餐廳吃飯，大家都很開心，後來又去看了一場電影，回到家已經很晚了，");
    let mut toned = Vec::new();
    prof::take();
    for inp in &readings {
        for k in 1..=inp.len() {
            let t = Instant::now();
            std::hint::black_box(e.convert_best_in_context(&inp[..k], &[], false, &ctx));
            toned.push(KeyStat { ms: t.elapsed().as_secs_f64() * 1000.0, c: prof::take() });
        }
    }
    report("toned, 64-character context", &mut toned);

    let mut toneless = Vec::new();
    for inp in &readings {
        let keys: String = inp
            .iter()
            .copied()
            .map(syllable_keys)
            .collect::<String>()
            .chars()
            .filter(|c| !matches!(c, '3' | '4' | '6' | '7' | ' '))
            .collect();
        let mut s = Session::new();
        s.set_options(Options { toneless: true, tai: true, ..Options::default() });
        prof::take();
        for c in keys.chars() {
            let t = Instant::now();
            s.handle_key(&mut e, Key::Char(c), false);
            toneless.push(KeyStat { ms: t.elapsed().as_secs_f64() * 1000.0, c: prof::take() });
        }
    }
    report("toneless session, no context", &mut toneless);
}
