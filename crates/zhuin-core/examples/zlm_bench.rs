// Benchmark for the pure-Rust mmap `ZLM1` int8 reranker:
//   zlm_bench <model dir> <zlm file> <vocab.tsv> <test.tsv> [--fast-int8]
//
// Measures:
// - mmap load time
// - n-gram only vs + ZLM1 (cold, incremental typing simulation, cached)
// - optional exact f32×i8 vs fast i8×i8 comparison
use std::io::BufRead;
use std::path::Path;
use std::sync::Arc;
use std::time::Instant;

use zhuin_core::engine::Context;
use zhuin_core::rerank::{Rerank, Rescore};
use zhuin_core::zlm::{ZlmScorer, ZLM_DEFAULT_WEIGHT};

fn pct(v: &mut [f64], p: f64) -> f64 {
    v.sort_by(|a, b| a.partial_cmp(b).unwrap());
    v[((v.len() - 1) as f64 * p) as usize]
}

struct SharedScorer(Arc<ZlmScorer>);
impl Rescore for SharedScorer {
    fn logprob(&self, texts: &[&str]) -> Option<Vec<f64>> {
        self.0.logprob(texts)
    }
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.len() < 4 {
        eprintln!("usage: zlm_bench <model dir> <zlm file> <vocab.tsv> <test.tsv> [--fast-int8]");
        std::process::exit(2);
    }
    let fast_int8 = args.iter().any(|a| a == "--fast-int8");
    let mut e = zhuin_core::load_model(Path::new(&args[0])).unwrap();
    e.use_rerank = true;

    let f = std::io::BufReader::new(std::fs::File::open(&args[3]).unwrap());
    let inputs: Vec<_> = f
        .lines()
        .map_while(Result::ok)
        .filter(|l| !l.starts_with('#'))
        .filter_map(|l| l.split_once('\t').map(|(r, _)| zhuin_core::bopomofo::parse_reading(r)))
        .take(200)
        .collect();
    let ctx = Context::bos();

    let run = |label: &str, e: &zhuin_core::Engine, clear: Option<&ZlmScorer>| {
        let mut ms = Vec::new();
        let mut by_len: Vec<Vec<f64>> = vec![Vec::new(); 3];
        for inp in &inputs {
            if let Some(z) = clear {
                z.clear_kv_cache();
            }
            let t = Instant::now();
            let _ = e.convert_best_in_context(inp, &[], false, &ctx);
            let d = t.elapsed().as_secs_f64() * 1000.0;
            ms.push(d);
            by_len[if inp.len() <= 8 { 0 } else if inp.len() <= 14 { 1 } else { 2 }].push(d);
        }
        let mean = ms.iter().sum::<f64>() / ms.len() as f64;
        print!("{label:30} mean {mean:6.2} ms  p50 {:6.2}  p95 {:6.2}", pct(&mut ms, 0.5), pct(&mut ms, 0.95));
        for (name, v) in ["<=8", "9-14", "15+"].iter().zip(by_len.iter_mut()) {
            if !v.is_empty() {
                print!("  {name} p50 {:6.2}", pct(v, 0.5));
            }
        }
        println!();
    };

    run("n-gram only", &e, None);

    let t = Instant::now();
    let mut scorer = ZlmScorer::load_files(Path::new(&args[1]), Path::new(&args[2])).unwrap();
    scorer.fast_int8 = fast_int8;
    let load_ms = t.elapsed().as_secs_f64() * 1000.0;
    println!(
        "ZLM1 loaded in {load_ms:.2} ms (layers={}, d={}, vocab={}, fast_int8={})",
        scorer.cfg.n_layer, scorer.cfg.d_model, scorer.cfg.vocab_size, scorer.fast_int8
    );

    let scorer = Arc::new(scorer);
    let mut rr = Rerank::new(Box::new(SharedScorer(scorer.clone())));
    rr.weight = ZLM_DEFAULT_WEIGHT;
    let _ = e.rerank.set(rr);

    // 1. Cold full-sentence conversion (no prior KV cache)
    run("+ ZLM1 (cold)", &e, Some(&scorer));

    // 2. Cached exact-text hit (cursor move / candidate list navigation)
    run("+ ZLM1 (text cached)", &e, None);

    // 3. Simulated syllable-by-syllable real typing (uses cross-keystroke incremental KV cache!)
    // Use sentences 150..200 (not in the first 50? Actually clear_kv_cache per sentence, and use
    // fresh prefixes so text cache misses while incremental KV cache hits!).
    let mut step_ms = Vec::new();
    for inp in inputs.iter().take(50) {
        scorer.clear_kv_cache();
        for len in 2..inp.len() {
            let t = Instant::now();
            let _ = e.convert_best_in_context(&inp[..len], &[], false, &ctx);
            step_ms.push(t.elapsed().as_secs_f64() * 1000.0);
        }
    }
    let mean = step_ms.iter().sum::<f64>() / step_ms.len() as f64;
    println!(
        "{:30} mean {mean:6.2} ms  p50 {:6.2}  p95 {:6.2}  ({} keystrokes)",
        "+ ZLM1 (incremental typing)",
        pct(&mut step_ms, 0.5),
        pct(&mut step_ms, 0.95),
        step_ms.len()
    );
}
