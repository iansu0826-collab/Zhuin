//! zhuin-core: platform-independent Zhuyin (Bopomofo) conversion engine.

pub mod bopomofo;
pub mod engine;
pub mod eval;
pub mod fxhash;
pub mod keyboard;
pub mod lexicon;
pub mod lm;
pub mod model;
pub mod train;

pub use bopomofo::Syllable;
pub use engine::{Candidate, Engine, Options};
pub use lexicon::Lexicon;
pub use lm::{Lm, LmBuilder};

use std::fs::File;
use std::io::{self, BufReader};
use std::path::Path;

/// Load `model.bin` (full model), or just `lexicon.tsv` (unigram prior only).
pub fn load_model(dir: &Path) -> io::Result<Engine> {
    if let Ok(f) = File::open(dir.join("model.bin")) {
        let (lex, lm) = model::read_bin(BufReader::new(f))?;
        return Ok(Engine::new(lex, lm));
    }
    let mut lex = Lexicon::new();
    lex.load_tsv(BufReader::new(File::open(dir.join("lexicon.tsv"))?))?;
    let lm = Lm::from_lexicon(&lex);
    Ok(Engine::new(lex, lm))
}
