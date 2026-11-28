// Prints the Rust `ZlmScorer` log-probability of every line of a text file (`text<TAB>score`),
// for parity checks against the NumPy reference (tools/distill/check_zlm_parity.py):
//   cargo run --release -p zhuin-core --example zlm_score -- <dir with rerank.zlm + vocab.tsv> <texts.txt>
// Set ZHUIN_ZLM_FAST_INT8=0 for the exact f32 x i8 path.
fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    if a.len() < 2 {
        eprintln!("usage: zlm_score <rerank dir> <texts.txt>");
        std::process::exit(2);
    }
    let scorer = zhuin_core::zlm::ZlmScorer::load_dir(std::path::Path::new(&a[0])).unwrap_or_else(|e| {
        eprintln!("cannot load {}: {e}", a[0]);
        std::process::exit(2);
    });
    let text = std::fs::read_to_string(&a[1]).unwrap_or_else(|e| {
        eprintln!("cannot read {}: {e}", a[1]);
        std::process::exit(2);
    });
    for line in text.lines().map(str::trim).filter(|l| !l.is_empty()) {
        scorer.clear_kv_cache();
        let s = scorer.score_texts(&[line])[0];
        println!("{line}\t{s:.6}");
    }
}
