// Per-sentence latency of the preedit conversion with and without the GPT2 reranker:
//   rerank_bench <model dir> <rerank dir> <test.tsv> [threads]
// (cargo run --release -p zhuin-core --features rerank --example rerank_bench -- ...)
use std::io::BufRead;
use std::time::Instant;
use zhuin_core::engine::Context;

fn pct(v: &mut [f64], p: f64) -> f64 {
    v.sort_by(|a, b| a.partial_cmp(b).unwrap());
    v[((v.len() - 1) as f64 * p) as usize]
}

fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let threads = a.get(3).and_then(|s| s.parse().ok()).unwrap_or(4);
    let mut e = zhuin_core::load_model(std::path::Path::new(&a[0])).unwrap();
    e.use_rerank = true;
    let f = std::io::BufReader::new(std::fs::File::open(&a[2]).unwrap());
    let inputs: Vec<_> = f
        .lines()
        .map_while(Result::ok)
        .filter(|l| !l.starts_with('#'))
        .filter_map(|l| l.split_once('\t').map(|(r, _)| zhuin_core::bopomofo::parse_reading(r)))
        .take(400)
        .collect();
    let ctx = Context::bos();
    let run = |label: &str| {
        let mut ms = Vec::new();
        let mut by_len: Vec<Vec<f64>> = vec![Vec::new(); 3];
        for inp in &inputs {
            let t = Instant::now();
            let _ = e.convert_best_in_context(inp, &[], false, &ctx);
            let d = t.elapsed().as_secs_f64() * 1000.0;
            ms.push(d);
            by_len[if inp.len() <= 8 { 0 } else if inp.len() <= 14 { 1 } else { 2 }].push(d);
        }
        let mean = ms.iter().sum::<f64>() / ms.len() as f64;
        print!("{label:28} mean {mean:6.1} ms  p50 {:6.1}  p95 {:6.1}", pct(&mut ms, 0.5), pct(&mut ms, 0.95));
        for (name, v) in ["≤8 字", "9–14 字", "15+ 字"].iter().zip(by_len.iter_mut()) {
            if !v.is_empty() {
                print!("  {name} p50 {:6.1}", pct(v, 0.5));
            }
        }
        println!();
    };
    run("n-gram only");
    let t = Instant::now();
    let scorer = zhuin_core::rerank::OnnxScorer::load(std::path::Path::new(&a[1]), threads).unwrap();
    println!("rerank model loaded in {:.2}s ({threads} threads)", t.elapsed().as_secs_f64());
    let _ = e.rerank.set(zhuin_core::rerank::Rerank::new(Box::new(scorer)));
    run("+ GPT2 rerank (cold)");
    run("+ GPT2 rerank (cached)");
}
