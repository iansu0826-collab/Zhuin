//! zhuin-core: platform-independent Zhuyin (Bopomofo) conversion engine.

pub mod bopomofo;
pub mod engine;
pub mod eval;
pub mod keyboard;
pub mod lexicon;
pub mod lm;
pub mod train;

pub use bopomofo::Syllable;
pub use engine::{Candidate, Engine, Options};
pub use lexicon::Lexicon;
pub use lm::Lm;

use std::fs::File;
use std::io::{self, BufReader};
use std::path::Path;

/// Load `lexicon.tsv` and `bigram.tsv` from a model directory.
pub fn load_model(dir: &Path) -> io::Result<Engine> {
    let mut lex = Lexicon::new();
    lex.load_tsv(BufReader::new(File::open(dir.join("lexicon.tsv"))?))?;
    let mut lm = Lm::from_lexicon(&lex);
    if let Ok(f) = File::open(dir.join("bigram.tsv")) {
        lm.load_bigrams(&lex, BufReader::new(f))?;
    }
    Ok(Engine::new(lex, lm))
}
