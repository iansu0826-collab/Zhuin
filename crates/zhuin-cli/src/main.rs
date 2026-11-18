use std::fs::{self, File};
use std::io::{BufReader, BufWriter};
use std::path::{Path, PathBuf};
use std::process::exit;

use zhuin_core::bopomofo::parse_reading;
use zhuin_core::eval::{evaluate, load_cases};
use zhuin_core::keyboard::keys_to_syllables;
use zhuin_core::lexicon::Lexicon;
use zhuin_core::{load_model, train};

const USAGE: &str = "\
zhuin - Zhuyin conversion engine tools

USAGE:
  zhuin train   --lexicon <words.tsv> --corpus <text>... --out <model-dir>
  zhuin eval    --model <dir> --test <test.tsv> [--order 1|2] [--no-tone] [--nbest N] [--verbose]
  zhuin convert --model <dir> (--keys <dachen keys> | --zhuyin <ㄋㄧˇ ㄏㄠˇ>) [--nbest N] [--user <file>]
";

fn die(msg: &str) -> ! {
    eprintln!("error: {}\n\n{}", msg, USAGE);
    exit(2);
}

fn flag(args: &[String], name: &str) -> Option<String> {
    args.iter().position(|a| a == name).and_then(|i| args.get(i + 1).cloned())
}
fn flags(args: &[String], name: &str) -> Vec<String> {
    let mut out = Vec::new();
    let mut i = 0;
    while i < args.len() {
        if args[i] == name {
            i += 1;
            while i < args.len() && !args[i].starts_with("--") {
                out.push(args[i].clone());
                i += 1;
            }
        } else {
            i += 1;
        }
    }
    out
}
fn has(args: &[String], name: &str) -> bool {
    args.iter().any(|a| a == name)
}
fn req(args: &[String], name: &str) -> String {
    flag(args, name).unwrap_or_else(|| die(&format!("missing {}", name)))
}

fn main() -> std::io::Result<()> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let Some(cmd) = args.first().map(|s| s.as_str()) else { die("missing command") };
    let rest = &args[1..];
    match cmd {
        "train" => {
            let lex_path = req(rest, "--lexicon");
            let corpora = flags(rest, "--corpus");
            let out = PathBuf::from(req(rest, "--out"));
            if corpora.is_empty() {
                die("missing --corpus");
            }
            let mut lex = Lexicon::new();
            let n = lex.load_tsv(BufReader::new(File::open(&lex_path)?))?;
            eprintln!("lexicon: {} lines, {} entries", n, lex.num_entries());
            // Chain all corpus files into one reader.
            let mut lm = None;
            let mut buf = Vec::new();
            for p in &corpora {
                buf.extend(fs::read(p)?);
                buf.push(b'\n');
            }
            lm = lm.or(Some(train::train(&mut lex, buf.as_slice())?));
            let lm = lm.unwrap();
            fs::create_dir_all(&out)?;
            lex.write_tsv(BufWriter::new(File::create(out.join("lexicon.tsv"))?))?;
            lm.write_bigrams(&lex, BufWriter::new(File::create(out.join("bigram.tsv"))?))?;
            zhuin_core::model::write_bin(&lex, &lm, BufWriter::new(File::create(out.join("model.bin"))?))?;
            eprintln!("wrote model to {} ({} bigrams)", out.display(), lm.num_bigrams());
        }
        "eval" => {
            let mut engine = load_model(Path::new(&req(rest, "--model")))?;
            if flag(rest, "--order").as_deref() == Some("1") {
                engine.lm.use_bigram = false;
            }
            let nbest = flag(rest, "--nbest").and_then(|s| s.parse().ok()).unwrap_or(5);
            let cases = load_cases(BufReader::new(File::open(req(rest, "--test"))?))?;
            let rep = evaluate(&engine, &cases, nbest, has(rest, "--no-tone"), has(rest, "--verbose"));
            println!("{}", rep);
        }
        "convert" => {
            let mut engine = load_model(Path::new(&req(rest, "--model")))?;
            if let Some(u) = flag(rest, "--user") {
                if let Ok(f) = File::open(&u) {
                    engine.load_user(BufReader::new(f))?;
                }
            }
            let input = if let Some(k) = flag(rest, "--keys") {
                keys_to_syllables(&k)
            } else if let Some(z) = flag(rest, "--zhuyin") {
                parse_reading(&z)
            } else {
                die("need --keys or --zhuyin")
            };
            let nbest = flag(rest, "--nbest").and_then(|s| s.parse().ok()).unwrap_or(5);
            for (i, c) in engine.convert(&input, nbest).iter().enumerate() {
                println!("{}. {}  ({:.2})", i + 1, c.text, c.score);
            }
        }
        _ => die("unknown command"),
    }
    Ok(())
}
