// Types Dachen keys into a Session with a real model and prints the composition after each key:
//   cargo run --release -p zhuin-core --example sim -- <model dir> <keys>...   (STRICT=1: light tones only as typed; FUZZY=<bits>; RERANK=<dir>)
use zhuin_core::{load_model, Key, Session};
fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let mut e = load_model(std::path::Path::new(&a[0])).unwrap();
    if std::env::var("STRICT").map_or(false, |v| v == "1") { e.opts.light_tone_lenient = false; }
    if let Ok(f) = std::env::var("FUZZY") { e.opts.fuzzy = f.parse().unwrap(); }
    // RERANK=<dir>: with the GPT2 reranker (build with --features rerank)
    #[cfg(feature = "rerank")]
    if let Ok(d) = std::env::var("RERANK") {
        let r = zhuin_core::rerank::OnnxScorer::load(std::path::Path::new(&d), 4).unwrap();
        let _ = e.rerank.set(zhuin_core::rerank::Rerank::new(Box::new(r)));
        e.use_rerank = true;
    }
    for keys in &a[1..] {
        let mut s = Session::new();
        let mut trace = Vec::new();
        for c in keys.chars() { s.handle_key(&mut e, Key::Char(c), false); trace.push(s.preedit().to_string()); }
        println!("{keys}\t{}\t[{}]", s.preedit(), trace.join(" | "));
    }
}
