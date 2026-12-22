// Dumps the n-best conversions of a test set for reranking experiments (臺 shown as 台):
//   nbest_dump <model dir> <test.tsv> <n>  ->  index, expected, candidate, score (tab separated)
// Env: TONELESS=1 types without tones, NEURAL=1 adds the neural score as a fifth column,
// BEAM sets the search width. The third column of the test set is the text before.
use zhuin_core::{bopomofo::parse_reading, engine::bopomofo_to_stream_tokens};
fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let dir = std::path::Path::new(&a[0]);
    let mut e = zhuin_core::load_model(dir).unwrap();
    let env = |k: &str| std::env::var(k).ok().and_then(|v| v.parse::<usize>().ok());
    e.opts.beam = env("BEAM").unwrap_or(e.opts.beam);
    let n: usize = a[2].parse().unwrap();
    let neural = env("NEURAL").map(|_| zhuin_core::zlm::ZlmScorer::load_dir(&dir.join("rerank")).unwrap());
    let tai = |t: &str| t.replace('臺', "台");
    let t0 = std::time::Instant::now();
    let mut search = 0.0;
    for (i, l) in std::fs::read_to_string(&a[1]).unwrap().lines().filter(|l| !l.starts_with('#')).enumerate() {
        let mut f = l.split('\t');
        let (Some(r), Some(t)) = (f.next(), f.next()) else { continue };
        let ctx = e.context_of(f.next().unwrap_or(""));
        let r = parse_reading(r);
        let s0 = t0.elapsed().as_secs_f64();
        let c: Vec<(String, f64)> = if env("TONELESS").is_some() {
            let keys: String = r.iter().map(|s| s.with_tone(0).to_string()).collect();
            let c = e.convert_stream_in_context(&bopomofo_to_stream_tokens(&keys), n, &[], false, &ctx);
            c.into_iter().map(|c| (c.text, c.score)).collect()
        } else {
            e.convert_in_context(&r, n, &[], false, &ctx).into_iter().map(|c| (c.text, c.score)).collect()
        };
        search += t0.elapsed().as_secs_f64() - s0;
        let texts: Vec<&str> = c.iter().map(|c| c.0.as_str()).collect();
        let lp = neural.as_ref().map(|z| z.score_texts_with_prefix(ctx.neural(), &texts));
        for (k, (text, score)) in c.iter().enumerate() {
            let nn = lp.as_ref().map_or(String::new(), |v| format!("\t{:.3}", v[k]));
            println!("{i}\t{}\t{}\t{score:.3}{nn}", tai(t), tai(text));
        }
    }
    eprintln!("search {:.1} s", search);
}
