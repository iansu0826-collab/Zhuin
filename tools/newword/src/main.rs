// New-word discovery in a jieba-segmented corpus (HMM off): unknown words appear as runs of
// single-character tokens. Pass 1 counts substrings (2..=5 chars) of those runs; pass 2 collects
// the neighbours of the frequent ones (boundary entropy). Output: word, freq, pmi, left/right entropy.
use std::collections::HashMap;
use std::io::{BufRead, BufReader, Write};

fn cjk(c: char) -> bool { ('\u{3400}'..='\u{9fff}').contains(&c) }

fn runs(line: &str) -> Vec<Vec<char>> {
    let mut out = Vec::new();
    let mut cur: Vec<char> = Vec::new();
    for tok in line.split(' ') {
        let mut it = tok.chars();
        match (it.next(), it.next()) {
            (Some(c), None) if cjk(c) => cur.push(c),
            _ => { if cur.len() >= 2 { out.push(std::mem::take(&mut cur)); } else { cur.clear(); } }
        }
    }
    if cur.len() >= 2 { out.push(cur); }
    out
}

const USAGE: &str = "usage: newword <segmented corpus> <min freq> [every Nth line]";

fn die(msg: &str) -> ! {
    eprintln!("error: {msg}\n{USAGE}");
    std::process::exit(2);
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.len() < 3 || args.iter().any(|a| a == "--help" || a == "-h") {
        die("missing arguments");
    }
    let path = &args[1];
    let min: u32 = args[2].parse().unwrap_or_else(|_| die("<min freq> must be a non-negative integer"));
    let every: usize = match args.get(3) {
        Some(s) => s.parse().ok().filter(|&n: &usize| n > 0).unwrap_or_else(|| die("[every] must be a positive integer")),
        None => 1,
    };
    let open = || std::fs::File::open(path).unwrap_or_else(|e| die(&format!("cannot open {path}: {e}")));
    let mut sub: HashMap<String, u32> = HashMap::new();
    let mut chars: HashMap<char, u64> = HashMap::new();
    let mut total: u64 = 0;
    let f = BufReader::with_capacity(1 << 20, open());
    for (n, line) in f.lines().enumerate() {
        if n % every != 0 { continue; }
        let Ok(line) = line else { continue };
        for tok in line.split(' ') {
            for c in tok.chars() { if cjk(c) { *chars.entry(c).or_default() += 1; total += 1; } }
        }
        for r in runs(&line) {
            for i in 0..r.len() {
                for l in 2..=5 {
                    if i + l > r.len() { break; }
                    let s: String = r[i..i + l].iter().collect();
                    *sub.entry(s).or_default() += 1;
                }
            }
        }
        if sub.len() > 60_000_000 { sub.retain(|_, v| *v > 1); }
        if n % 2_000_000 == 0 { eprintln!("line {n}, {} substrings", sub.len()); }
    }
    sub.retain(|_, v| *v >= min);
    eprintln!("pass 1 done: {} candidates", sub.len());
    // pass 2: neighbours
    let mut left: HashMap<String, HashMap<char, u32>> = HashMap::new();
    let mut right: HashMap<String, HashMap<char, u32>> = HashMap::new();
    let f = BufReader::with_capacity(1 << 20, open());
    for (n, line) in f.lines().enumerate() {
        if n % every != 0 { continue; }
        let Ok(line) = line else { continue };
        for r in runs(&line) {
            for i in 0..r.len() {
                for l in 2..=5 {
                    if i + l > r.len() { break; }
                    let s: String = r[i..i + l].iter().collect();
                    if !sub.contains_key(&s) { continue; }
                    let lc = if i == 0 { '^' } else { r[i - 1] };
                    let rc = if i + l == r.len() { '$' } else { r[i + l] };
                    *left.entry(s.clone()).or_default().entry(lc).or_default() += 1;
                    *right.entry(s).or_default().entry(rc).or_default() += 1;
                }
            }
        }
    }
    let ent = |m: Option<&HashMap<char, u32>>| -> f64 {
        let Some(m) = m else { return 0.0 };
        let t: f64 = m.values().map(|&v| v as f64).sum();
        // run edges ('^' '$') are real word boundaries: count each occurrence as its own neighbour
        let mut e = 0.0;
        for (&c, &v) in m {
            if c == '^' || c == '$' { let p = 1.0 / t; e -= v as f64 * p * p.ln(); }
            else { let p = v as f64 / t; e -= p * p.ln(); }
        }
        e
    };
    let out = std::io::stdout();
    let mut out = std::io::BufWriter::new(out.lock());
    for (w, &f) in &sub {
        let cs: Vec<char> = w.chars().collect();
        // weakest split: PMI of the two parts (parts' counts from substrings or chars)
        let cnt = |s: &[char]| -> f64 {
            if s.len() == 1 { *chars.get(&s[0]).unwrap_or(&1) as f64 }
            else { let k: String = s.iter().collect(); *sub.get(&k).unwrap_or(&1) as f64 }
        };
        let mut pmi = f64::MAX;
        for k in 1..cs.len() {
            let p = (f as f64 * total as f64 / (cnt(&cs[..k]) * cnt(&cs[k..]))).ln();
            if p < pmi { pmi = p; }
        }
        writeln!(out, "{w}\t{f}\t{pmi:.2}\t{:.2}\t{:.2}", ent(left.get(w)), ent(right.get(w))).unwrap();
    }
}
