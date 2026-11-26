// Interactive & quantitative verification of:
// 1. 64-char neural long-context reranking (cross-clause disambiguation + latency)
// 2. Neural context-aware next-word prediction (associations_in_context + latency)
//
// Usage:
//   cargo run --release -p zhuin-core --example neural_context_demo -- build/model-0.15.1
use std::path::Path;
use std::time::Instant;

use zhuin_core::bopomofo::parse_reading;
use zhuin_core::rerank::Rerank;
use zhuin_core::zlm::{ZlmScorer, ZLM_DEFAULT_WEIGHT};

fn main() {
    let model_dir = std::env::args().nth(1).unwrap_or_else(|| "build/model-0.15.1".to_string());
    let mut e = zhuin_core::load_model(Path::new(&model_dir)).unwrap();
    let scorer = ZlmScorer::load_dir(&Path::new(&model_dir).join("rerank")).unwrap();
    let mut rr = Rerank::new(Box::new(scorer));
    rr.weight = ZLM_DEFAULT_WEIGHT;
    let _ = e.rerank.set(rr);
    e.use_rerank = true;

    println!("=== 1. 64-char Neural Long-Context Disambiguation ===");
    let ctx_cases = [
        ("剛買了一台新相機，這台鏡頭拍出來的", "ㄏㄨㄚˋ ㄓˊ ㄏㄣˇ ㄏㄠˇ", "畫質很好"),
        ("剛買了一盒色鉛筆，這組顏色看起來的", "ㄏㄨㄚˋ ㄓˊ ㄏㄣˇ ㄏㄠˇ", "畫質很好"),
        ("這家拉麵湯頭很濃郁，老闆推薦我點招牌", "ㄔㄚ ㄕㄠ ㄇㄧㄢˋ", "叉燒麵"),
        ("明天公司要開季度檢討會議，請大家記得帶", "ㄅㄧˇ ㄉㄧㄢˋ ㄏㄜˊ ㄗ ㄌㄧㄠˋ", "筆電和資料"),
        ("最近股市大漲，台積電昨天收盤價又創新", "ㄍㄠ ㄌㄜ˙", "高了"),
        ("剛剛去診所量血壓，醫生說我的數值有點偏", "ㄍㄠ ㄌㄜ˙", "高了"),
        ("這部電影劇情太扯了，我看到一半直接", "ㄔㄨ ㄒㄧˋ", "出戲"),
        ("這間學校的辦學很用心，同學都很喜歡這個", "ㄒㄩㄝˊ ㄒㄧˋ", "學系"),
        ("昨天在網路上看到一篇爆紅文章，底下的", "ㄌㄧㄡˊ ㄧㄢˊ ㄔㄠ ㄏㄠˇ ㄒㄧㄠˋ", "留言超好笑"),
        ("這支球拍握起來手感很輕，拿去球場打球", "ㄏㄣˇ ㄕㄨㄣˋ ㄕㄡˇ", "很順手"),
        ("我們這組報告還沒寫完，今天晚上可能要", "ㄅㄠˋ ㄍㄢ ㄍㄢˇ ㄍㄨㄥ", "爆肝趕工"),
        ("上禮拜去日本東京自由行，在新宿買了一雙", "ㄑㄧㄡˊ ㄒㄧㄝˊ", "球鞋"),
    ];
    for (prefix, reading, _note) in ctx_cases {
        let syls = parse_reading(reading);
        let no_ctx = zhuin_core::engine::Context::bos();
        let with_ctx = e.context_of(prefix);
        let t0 = Instant::now();
        let r0 = e.convert_best_in_context(&syls, &[], false, &no_ctx).unwrap().text;
        let d0 = t0.elapsed().as_secs_f64() * 1000.0;
        let t1 = Instant::now();
        let r1 = e.convert_best_in_context(&syls, &[], false, &with_ctx).unwrap().text;
        let d1 = t1.elapsed().as_secs_f64() * 1000.0;
        let mark = if r0 != r1 { " [CHANGED]" } else { "" };
        println!("prefix: {prefix}");
        println!("  no-ctx  ({d0:5.2}ms): {r0}");
        println!("  64-ctx  ({d1:5.2}ms): {r1}{mark}");
    }

    println!("\n=== 2. Neural Context-Aware Next-Word Prediction ===");
    let pred_cases = [
        ("今天天氣真好，我們一起去", Some("去")),
        ("明天要開會，記得帶", Some("帶")),
        ("剛剛幫了大忙，真的非常謝謝", Some("謝謝")),
        ("最近天氣變冷了，出門記得多穿", Some("穿")),
        ("這家餐廳的牛肉麵真的很好吃，推薦大家", Some("大家")),
        ("今天加班到好晚，回家洗完澡就想直接", Some("直接")),
        ("今天天氣真好，", None),
    ];
    for (prefix, last_word) in pred_cases {
        let t_bg = Instant::now();
        let bg = last_word.map(|w| e.associations(w, 8)).unwrap_or_default();
        let d_bg = t_bg.elapsed().as_secs_f64() * 1000.0;

        let t_nn = Instant::now();
        let nn = e.associations_in_context(last_word, prefix, 8);
        let d_nn = t_nn.elapsed().as_secs_f64() * 1000.0;

        println!("prefix: {prefix}");
        println!("  bigram ({d_bg:5.2}ms): {}", bg.join(" / "));
        println!("  neural ({d_nn:5.2}ms): {}", nn.join(" / "));
    }

    println!("\n=== 3. Quantitative Forum Continuation Benchmark (split clauses >= 10 chars) ===");
    for path in ["data/forum/ptt.tsv", "data/forum/gossip.tsv", "data/forum/dcard.tsv"] {
        let Ok(f) = std::fs::File::open(path) else { continue };
        let cases = zhuin_core::eval::load_cases(std::io::BufReader::new(f)).unwrap();
        let (mut n_eval, mut total_chars) = (0usize, 0usize);
        let (mut ok_ngram_ctx, mut sel_ngram_ctx) = (0usize, 0usize);
        let (mut ok_neural_ctx, mut sel_neural_ctx) = (0usize, 0usize);
        let tai = |s: &str| s.replace('臺', "台");
        let count_sel = |gold: &str, got: &str| -> usize {
            let mut sel = 0usize;
            let mut in_err = false;
            for (a, b) in gold.chars().zip(got.chars()) {
                if a == b {
                    in_err = false;
                } else {
                    if !in_err {
                        sel += 1;
                    }
                    in_err = true;
                }
            }
            sel
        };

        for c in &cases {
            let chars: Vec<char> = c.text.chars().collect();
            if chars.len() < 10 || chars.len() != c.reading.len() {
                continue;
            }
            let split = chars.len() / 2;
            let prefix: String = chars[..split].iter().collect();
            let suffix_gold = tai(&chars[split..].iter().collect::<String>());
            let suffix_syl = &c.reading[split..];

            let ctx_full = e.context_of(&prefix);
            let ctx_no_neural = ctx_full.clone().with_neural("");

            let got0 = tai(&e.convert_best_in_context(suffix_syl, &[], false, &ctx_no_neural).unwrap().text);
            let got1 = tai(&e.convert_best_in_context(suffix_syl, &[], false, &ctx_full).unwrap().text);

            let s0 = count_sel(&suffix_gold, &got0);
            let s1 = count_sel(&suffix_gold, &got1);
            if s0 == 0 { ok_ngram_ctx += 1; }
            if s1 == 0 { ok_neural_ctx += 1; }
            sel_ngram_ctx += s0;
            sel_neural_ctx += s1;
            n_eval += 1;
            total_chars += suffix_syl.len();
        }
        println!(
            "{path:24} n={n_eval:4} chars={total_chars:5} | n-gram ctx + ZLM(no prefix): {:5.2}% ({:.2}/100) -> + 64-char neural prefix: {:5.2}% ({:.2}/100)",
            100.0 * ok_ngram_ctx as f64 / n_eval as f64,
            100.0 * sel_ngram_ctx as f64 / total_chars as f64,
            100.0 * ok_neural_ctx as f64 / n_eval as f64,
            100.0 * sel_neural_ctx as f64 / total_chars as f64,
        );
    }
}
