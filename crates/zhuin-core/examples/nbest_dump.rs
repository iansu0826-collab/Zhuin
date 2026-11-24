// Dumps the n-best conversions of a test set for reranking experiments:
//   nbest_dump <model dir> <test.tsv> <n>  ->  index<TAB>expected<TAB>candidate<TAB>score  (臺 shown as 台)
use std::io::BufRead;
fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let e = zhuin_core::load_model(std::path::Path::new(&a[0])).unwrap();
    let n: usize = a[2].parse().unwrap();
    let tai = |t: &str| t.replace('臺', "台");
    let f = std::io::BufReader::new(std::fs::File::open(&a[1]).unwrap());
    for (i, l) in f.lines().map_while(Result::ok).filter(|l| !l.starts_with('#')).enumerate() {
        let Some((r, t)) = l.split_once('\t') else { continue };
        for c in e.convert(&zhuin_core::bopomofo::parse_reading(r), n) {
            println!("{i}\t{}\t{}\t{:.3}", tai(t), tai(&c.text), c.score);
        }
    }
}
