// Per-key latency of the reranked conversion after 64 characters of text, toned (one conversion
// per syllable) and toneless (one per Bopomofo key):
//   cargo run --release -p zhuin-core --example context_latency -- <model dir> <test.tsv> [sentences]
// Each sentence is typed after the 64 characters before it in the file; the first 20 conversions
// (a freshly loaded engine) are not counted. DUMP=<path> writes every key's time, to take the
// minimum of several runs (which leaves out what the rest of the system did). Env: NBEST, NBEST_TONELESS, POOL, REFINE, STEPS.
use std::time::Instant;
use zhuin_core::{bopomofo::parse_reading, engine::bopomofo_to_stream_tokens, load_model, rerank::Rerank, zlm};

fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let dir = std::path::Path::new(&a[0]);
    let n: usize = a.get(2).and_then(|s| s.parse().ok()).unwrap_or(200);
    let mut e = load_model(dir).unwrap();
    e.use_rerank = true;
    let mut r = Rerank::new(Box::new(zlm::ZlmScorer::load_dir(&dir.join("rerank")).unwrap()));
    r.weight = zlm::ZLM_DEFAULT_WEIGHT;
    let env = |k: &str| std::env::var(k).ok().and_then(|v| v.parse::<usize>().ok());
    r.nbest = env("NBEST").unwrap_or(r.nbest);
    r.nbest_toneless = env("NBEST_TONELESS").unwrap_or(r.nbest_toneless);
    r.pool = env("POOL").unwrap_or(r.pool);
    r.refine = env("REFINE").unwrap_or(r.refine);
    r.max_steps = env("STEPS").unwrap_or(r.max_steps);
    let _ = e.rerank.set(r);
    let text = std::fs::read_to_string(&a[1]).unwrap();
    let cases: Vec<(&str, &str)> = text.lines().filter(|l| !l.starts_with('#')).filter_map(|l| l.split_once('\t')).take(n).collect();
    // Also with the first key, which has to read the 64 characters: FIRST_KEY=1.
    let first_key = std::env::var("FIRST_KEY").is_ok_and(|v| v == "1");
    for toneless in [false, true] {
        let mut ms = Vec::new();
        let mut before = String::new();
        let mut right = 0;
        for (reading, t) in &cases {
            let ctx = e.context_of(&before);
            if !first_key {
                // Read the text before first, so that only the typing is measured.
                e.convert_best_in_context(&parse_reading("ㄉㄜ˙ ㄕˋ"), &[], false, &ctx);
            }
            let syls = parse_reading(reading);
            let mut last = None;
            if toneless {
                let keys: String = syls.iter().map(|s| s.with_tone(0).to_string()).collect();
                let tokens = bopomofo_to_stream_tokens(&keys);
                for k in 2..=tokens.len() {
                    let t0 = Instant::now();
                    last = e.convert_stream_best_in_context(&tokens[..k], &[], false, &ctx).map(|c| c.text);
                    ms.push(t0.elapsed().as_secs_f64() * 1000.0);
                }
            } else {
                for k in 2..=syls.len() {
                    let t0 = Instant::now();
                    last = e.convert_best_in_context(&syls[..k], &[], false, &ctx).map(|c| c.text);
                    ms.push(t0.elapsed().as_secs_f64() * 1000.0);
                }
            }
            let t = t.split('\t').next().unwrap_or("");
            right += last.is_some_and(|l| l.replace('臺', "台") == t.replace('臺', "台")) as usize;
            before.push_str(t);
        }
        let mut v = ms.split_off(20);
        if let Ok(d) = std::env::var("DUMP") {
            let lines: Vec<String> = v.iter().map(|x| format!("{x:.3}")).collect();
            std::fs::write(format!("{d}-{}.txt", if toneless { "toneless" } else { "toned" }), lines.join("\n")).unwrap();
        }
        v.sort_by(f64::total_cmp);
        let pct = |p: f64| v[((v.len() - 1) as f64 * p) as usize];
        println!(
            "{:9} {:5} keys  p50 {:6.2} ms  p95 {:6.2}  p99 {:6.2}  p99.9 {:6.2}  max {:6.2}  >50 ms {}  right {right}/{}",
            if toneless { "toneless" } else { "toned" },
            v.len(), pct(0.5), pct(0.95), pct(0.99), pct(0.999), pct(1.0),
            v.iter().filter(|&&x| x > 50.0).count(),
            cases.len()
        );
    }
}
