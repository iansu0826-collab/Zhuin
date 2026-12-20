//! zhuin-core: platform-independent Zhuyin (Bopomofo) conversion engine.

pub mod bopomofo;
pub mod engine;
pub mod english;
pub mod emoji;
pub mod eval;
pub mod fxhash;
pub mod keyboard;
pub mod lexicon;
pub mod lm;
pub mod model;
pub mod pronoun;
pub mod rerank;
pub mod session;
pub mod t2s;
pub mod train;
pub mod zlm;

pub use bopomofo::Syllable;
pub use engine::{Candidate, Engine, Options};
pub use lexicon::Lexicon;
pub use lm::{Lm, LmBuilder, Prune};
pub use session::{Key, Session};

#[cfg(not(target_arch = "wasm32"))]
use std::fs::File;
use std::io;
#[cfg(not(target_arch = "wasm32"))]
use std::io::BufReader;
#[cfg(not(target_arch = "wasm32"))]
use std::path::Path;

/// Internet, forum and game terms the trained lexicon lacks (see [`Engine::add_builtin_words`]).
pub static BUILTIN_WORDS: &str = include_str!("../data/net_words.tsv");

/// Readings of dictionary words the trained lexicon lacks (see [`Engine::add_extra_readings`]).
pub static EXTRA_READINGS: &str = include_str!("../data/extra_readings.tsv");

/// Dictionary readings that are never the default (see [`Engine::demote_readings`]).
pub static DEMOTED_READINGS: &str = include_str!("../data/demoted_readings.tsv");

/// Load an `Engine` from in-memory `model.bin` bytes (works on native and `wasm32`).
pub fn load_model_bytes(bytes: Vec<u8>) -> io::Result<Engine> {
    let (lex, lm) = model::open_bytes(bytes)?;
    let mut e = Engine::new(lex, lm);
    e.add_builtin_words(BUILTIN_WORDS);
    e.add_extra_readings(EXTRA_READINGS);
    e.demote_readings(DEMOTED_READINGS);
    Ok(e)
}

/// Memory-map `model.bin` from a model directory, or fall back to
/// `lexicon.tsv` alone (unigram prior only).
#[cfg(not(target_arch = "wasm32"))]
pub fn load_model(dir: &Path) -> io::Result<Engine> {
    let bin = dir.join("model.bin");
    if bin.exists() {
        let (lex, lm) = model::open_model(&bin)?;
        let mut e = Engine::new(lex, lm);
        e.add_builtin_words(BUILTIN_WORDS);
        e.add_extra_readings(EXTRA_READINGS);
        e.demote_readings(DEMOTED_READINGS);
        return Ok(e);
    }
    let mut lex = Lexicon::new();
    lex.load_tsv(BufReader::new(File::open(dir.join("lexicon.tsv"))?))?;
    let lm = Lm::from_lexicon(&lex);
    Ok(Engine::new(lex, lm))
}
