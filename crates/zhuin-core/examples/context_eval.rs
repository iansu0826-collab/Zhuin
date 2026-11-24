// How much longer context helps: context_eval <model dir> <post<TAB>reading<TAB>text file>
// Clauses of a post in order. Modes: A alone; B the previous clause as context (across the
// punctuation that now resets it); C = B + learning each committed clause (gold) within the post
// (NOCTX=1: without the previous clause; NORESET=1: learning kept across posts, as the input method does)
// (a document cache), forgotten at the next post. Prints sentence top1 and selections per 100 chars.
use std::io::BufRead;
use zhuin_core::bopomofo::parse_reading;
use zhuin_core::engine::Context;

fn score(gold: &str, segs: &[zhuin_core::engine::Segment]) -> (bool, usize) {
    let g: Vec<char> = gold.chars().collect();
    let mut out = vec![None; g.len()];
    for s in segs {
        let cs: Vec<char> = s.text.chars().collect();
        if cs.len() == s.end - s.start {
            for (i, c) in cs.into_iter().enumerate() { out[s.start + i] = Some(c); }
        }
    }
    let (mut sel, mut run) = (0, false);
    for (a, b) in g.iter().zip(&out) {
        if Some(*a) == *b { run = false } else { if !run { sel += 1 } run = true }
    }
    (sel == 0, sel)
}

fn main() {
    let a: Vec<String> = std::env::args().skip(1).collect();
    let mut e = zhuin_core::load_model(std::path::Path::new(&a[0])).unwrap();
    let rows: Vec<(String, String, String)> = std::io::BufReader::new(std::fs::File::open(&a[1]).unwrap())
        .lines().map_while(Result::ok)
        .filter_map(|l| { let p: Vec<&str> = l.split('\t').collect(); (p.len() == 3).then(|| (p[0].into(), p[1].into(), p[2].into())) })
        .collect();
    let tai = |t: &str| t.replace('臺', "台");
    let mut tot = [(0usize, 0usize); 3];
    let (mut chars, mut n) = (0, 0);
    let mut prev_post = String::new();
    let mut prev_text = String::new();
    for (post, reading, text) in &rows {
        if *post != prev_post {
            e.reset_learning(false, true);
            prev_text.clear();
            prev_post = post.clone();
        }
        if !reading.is_empty() {
            let syl = parse_reading(reading);
            if syl.len() == text.chars().count() {
                let gold = tai(text);
                let ctx_b = e.context_of(&prev_text);
                for (m, ctx) in [Context::bos(), ctx_b.clone(), ctx_b].into_iter().enumerate() {
                    let mut c = e.convert_in_context(&syl, 1, &[], false, &ctx);
                    let Some(top) = c.first_mut() else { continue };
                    for s in top.segments.iter_mut() { s.text = tai(&s.text); }
                    if m == 2 { continue; } // C is measured below, after learning is on
                    let (ok, sel) = score(&gold, &top.segments);
                    tot[m].0 += ok as usize; tot[m].1 += sel;
                }
                n += 1; chars += syl.len();
            }
        }
        prev_text = text.clone();
    }
    // C: again, learning each gold clause after it is typed, per post
    e.reset_learning(false, true);
    prev_post.clear(); prev_text.clear();
    for (post, reading, text) in &rows {
        if *post != prev_post {
            // NORESET=1: keep what was learned across posts, as the input method does (mode E)
            if std::env::var("NORESET").is_err() { e.reset_learning(false, true); }
            prev_text.clear();
            prev_post = post.clone();
        }
        if !reading.is_empty() {
            let syl = parse_reading(reading);
            if syl.len() == text.chars().count() {
                // NOCTX=1: learning within the post without the previous clause as context (mode D)
                let ctx = if std::env::var("NOCTX").is_ok() { Context::bos() } else { e.context_of(&prev_text) };
                let mut c = e.convert_in_context(&syl, 1, &[], false, &ctx);
                if let Some(top) = c.first_mut() {
                    for s in top.segments.iter_mut() { s.text = tai(&s.text); }
                    let (ok, sel) = score(&tai(text), &top.segments);
                    tot[2].0 += ok as usize; tot[2].1 += sel;
                }
            }
        }
        let words: Vec<String> = e.lexicon().segment(text).iter().map(|&w| e.lexicon().word_str(w).to_string()).collect();
        let refs: Vec<&str> = words.iter().map(|s| s.as_str()).collect();
        e.learn(&refs);
        prev_text = text.clone();
    }
    println!("clauses {n}, chars {chars}");
    for (m, name) in ["A alone", "B previous clause as context", "C B + learning within the post"].iter().enumerate() {
        println!("{name:34} top1 {:.2}%  selections/100 {:.2}", 100.0 * tot[m].0 as f64 / n as f64, 100.0 * tot[m].1 as f64 / chars as f64);
    }
}
