// Readings for plain clauses from the model's own lexicon, to make a quick development test set
// without pypinyin (noisier on heteronyms; never use it to report accuracy):
//   lex_reread <model dir> <clauses.txt>  ->  reading<TAB>text
// Each clause is split by forward maximum match and every word takes its most frequent reading;
// clauses with a character the lexicon does not know are dropped.
use std::io::Write;
fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let e = zhuin_core::load_model(std::path::Path::new(&a[0])).unwrap();
    let text = std::fs::read_to_string(&a[1]).unwrap();
    let mut out = std::io::BufWriter::new(std::io::stdout().lock());
    'clause: for line in text.lines() {
        let line = line.trim();
        if line.is_empty() {
            continue;
        }
        let mut syls = Vec::new();
        for id in e.lex.segment(line) {
            if id <= zhuin_core::lexicon::UNK {
                continue 'clause;
            }
            match e.lex.auto_reading(e.lex.word_str(id)) {
                Some(r) => syls.extend(r),
                None => continue 'clause,
            }
        }
        if syls.len() != line.chars().count() {
            continue;
        }
        let r: Vec<String> = syls.iter().map(|s| s.to_string()).collect();
        writeln!(out, "{}\t{line}", r.join(" ")).unwrap();
    }
}
