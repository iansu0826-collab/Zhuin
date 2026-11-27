//! Reranking the n-best conversions with a neural language model (prototype).
//!
//! The beam search keeps its n-gram scores; a reranker adds `weight × log P(text)` from a
//! character-level GPT2 (CKIP `gpt2-base-chinese`, exported by `tools/export_gpt2_onnx.py`) and
//! puts the best of the first `nbest` candidates first. Offline, w = 0.4 over the top 5 lowered
//! selections / 100 chars 3.16 → 2.91 (PTT), 3.77 → 3.43 (Gossiping), 1.90 → 1.66 (Dcard); see
//! docs/BASELINE.md. The ONNX Runtime scorer needs the cargo feature `rerank`.

use std::collections::HashMap;
use std::sync::Mutex;

use crate::engine::Candidate;

/// A language model that scores whole sentences, optionally conditioned on preceding text.
pub trait Rescore: Send + Sync {
    /// Natural-log probability of each text; `None` if scoring failed (the order is then kept).
    fn logprob(&self, texts: &[&str]) -> Option<Vec<f64>>;

    /// Conditional natural-log probability `log P(text | prefix)` for each candidate.
    /// Defaults to unconditional `logprob(texts)` when unsupported.
    fn logprob_with_prefix(&self, prefix: &str, texts: &[&str]) -> Option<Vec<f64>> {
        if prefix.is_empty() {
            self.logprob(texts)
        } else {
            self.logprob(texts)
        }
    }

    /// Predict the top-`top_k` most likely next Han characters `(char, log_prob)` directly
    /// following `prefix`. Returns `None` if the scorer does not support next-token decoding.
    fn next_chars(&self, prefix: &str, top_k: usize) -> Option<Vec<(char, f64)>> {
        let _ = (prefix, top_k);
        None
    }
}

/// Weight of the neural score next to the n-gram score (tuned offline: 0.3–0.6 all similar).
pub const DEFAULT_WEIGHT: f64 = 0.4;
/// How many candidates are rescored (top 5 gave the same result as top 10).
pub const DEFAULT_NBEST: usize = 5;
const CACHE_MAX: usize = 4096;

pub struct Rerank {
    pub(crate) scorer: Box<dyn Rescore>,
    pub weight: f64,
    pub nbest: usize,
    /// Scores of `(prefix, text)` pairs seen recently: the preedit is rendered again for every
    /// cursor move and candidate-list action without the syllables changing.
    cache: Mutex<HashMap<String, f64>>,
}

fn cache_key(prefix: &str, text: &str) -> String {
    if prefix.is_empty() {
        text.to_string()
    } else {
        let mut k = String::with_capacity(prefix.len() + 1 + text.len());
        k.push_str(prefix);
        k.push('\x1f');
        k.push_str(text);
        k
    }
}

impl Rerank {
    pub fn new(scorer: Box<dyn Rescore>) -> Self {
        Rerank { scorer, weight: DEFAULT_WEIGHT, nbest: DEFAULT_NBEST, cache: Mutex::new(HashMap::new()) }
    }

    /// Sort the first `nbest` candidates by n-gram score + weight × neural score (stable, so
    /// ties keep the search order). The rest of the list is left as it is.
    pub fn reorder(&self, cands: &mut [Candidate]) {
        self.reorder_with_prefix("", cands);
    }

    /// Like [`Rerank::reorder`], scoring each candidate conditioned on up to 64 characters of
    /// preceding document text (`prefix`).
    pub fn reorder_with_prefix(&self, prefix: &str, cands: &mut [Candidate]) {
        self.reorder_with_prefix_limit(prefix, cands, self.nbest);
    }

    /// Like [`Rerank::reorder_with_prefix`], rescoring up to `limit` candidates.
    pub fn reorder_with_prefix_limit(&self, prefix: &str, cands: &mut [Candidate], limit: usize) {
        let n = cands.len().min(limit);
        if n < 2 {
            return;
        }
        let mut lp: Vec<Option<f64>> = Vec::with_capacity(n);
        let mut missing: Vec<&str> = Vec::new();
        {
            let cache = self.cache.lock().unwrap_or_else(|e| e.into_inner());
            for c in &cands[..n] {
                let key = cache_key(prefix, &c.text);
                let v = cache.get(&key).copied();
                if v.is_none() && !missing.contains(&c.text.as_str()) {
                    missing.push(&c.text);
                }
                lp.push(v);
            }
        }
        if !missing.is_empty() {
            let scores = if prefix.is_empty() {
                self.scorer.logprob(&missing)
            } else {
                self.scorer.logprob_with_prefix(prefix, &missing)
            };
            let Some(scores) = scores else { return };
            let mut cache = self.cache.lock().unwrap_or_else(|e| e.into_inner());
            if cache.len() + missing.len() > CACHE_MAX {
                cache.clear();
            }
            for (t, s) in missing.iter().zip(scores) {
                cache.insert(cache_key(prefix, t), s);
            }
            for (v, c) in lp.iter_mut().zip(&cands[..n]) {
                if v.is_none() {
                    *v = cache.get(&cache_key(prefix, &c.text)).copied();
                }
            }
        }
        let total: Vec<f64> = cands[..n].iter().zip(&lp).map(|(c, v)| c.score + self.weight * v.unwrap_or(0.0)).collect();
        let mut order: Vec<usize> = (0..n).collect();
        order.sort_by(|&a, &b| total[b].partial_cmp(&total[a]).unwrap_or(std::cmp::Ordering::Equal));
        let sorted: Vec<Candidate> = order.iter().map(|&i| cands[i].clone()).collect();
        for (slot, c) in cands[..n].iter_mut().zip(sorted) {
            *slot = c;
        }
    }

    /// Conditional log-probabilities `log P(cand | prefix)` for next-word prediction.
    pub fn score_continuations(&self, prefix: &str, cands: &[&str]) -> Option<Vec<f64>> {
        if cands.is_empty() {
            return Some(Vec::new());
        }
        self.scorer.logprob_with_prefix(prefix, cands)
    }

    /// Top-`top_k` predicted next Han characters `(char, log_prob)` after `prefix`.
    pub fn next_chars(&self, prefix: &str, top_k: usize) -> Option<Vec<(char, f64)>> {
        self.scorer.next_chars(prefix, top_k)
    }
}

#[cfg(feature = "rerank")]
pub use onnx::OnnxScorer;

#[cfg(feature = "rerank")]
mod onnx {
    use std::collections::HashMap;
    use std::path::Path;
    use std::sync::Mutex;

    use ort::session::builder::GraphOptimizationLevel;
    use ort::session::Session;
    use ort::value::Tensor;

    /// GPT2 scorer from `rerank.onnx` + `rerank_vocab.txt` (written by tools/export_gpt2_onnx.py),
    /// run by the `onnxruntime.dll` in the same folder.
    pub struct OnnxScorer {
        session: Mutex<Session>,
        _env: ort::environment::Environment,
        vocab: HashMap<char, i64>,
        cls: i64,
        unk: i64,
    }

    fn err(e: impl std::fmt::Display) -> String {
        e.to_string()
    }

    /// Load onnxruntime.dll so that its own dependencies (the Visual C++ runtime, shipped next to
    /// it) are found in its folder before the program's folder and the system: the IME runs in
    /// programs that may not have the runtime installed. `ort` then gets the loaded module.
    #[cfg(windows)]
    fn preload(dll: &Path) -> Result<(), String> {
        use std::os::windows::ffi::OsStrExt;
        const LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR: u32 = 0x100;
        const LOAD_LIBRARY_SEARCH_DEFAULT_DIRS: u32 = 0x1000;
        extern "system" {
            fn LoadLibraryExW(name: *const u16, file: *mut std::ffi::c_void, flags: u32) -> *mut std::ffi::c_void;
        }
        // LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR needs an absolute path (else ERROR_INVALID_PARAMETER).
        let dll = std::path::absolute(dll).map_err(err)?;
        let wide: Vec<u16> = dll.as_os_str().encode_wide().chain(Some(0)).collect();
        // SAFETY: `wide` is a NUL-terminated path; the module stays loaded for the process.
        let h = unsafe { LoadLibraryExW(wide.as_ptr(), std::ptr::null_mut(), LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS) };
        if h.is_null() {
            return Err(format!("cannot load {} ({})", dll.display(), std::io::Error::last_os_error()));
        }
        Ok(())
    }
    #[cfg(not(windows))]
    fn preload(_: &Path) -> Result<(), String> {
        Ok(())
    }

    impl OnnxScorer {
        pub fn load(dir: &Path, threads: usize) -> Result<Self, String> {
            let text = std::fs::read_to_string(dir.join("rerank_vocab.txt")).map_err(err)?;
            let mut vocab = HashMap::new();
            let (mut cls, mut unk) = (None, None);
            for (i, tok) in text.lines().enumerate() {
                match tok {
                    "[CLS]" => cls = Some(i as i64),
                    "[UNK]" => unk = Some(i as i64),
                    _ => {
                        let mut cs = tok.chars();
                        if let (Some(c), None) = (cs.next(), cs.next()) {
                            vocab.entry(c).or_insert(i as i64);
                        }
                    }
                }
            }
            let (Some(cls), Some(unk)) = (cls, unk) else { return Err("rerank_vocab.txt lacks [CLS]/[UNK]".into()) };
            preload(&dir.join("onnxruntime.dll"))?;
            let env = ort::init_from(dir.join("onnxruntime.dll")).map_err(err)?.with_name("zhuin-rerank").build().map_err(err)?;
            let session = Session::builder(&env)
                .map_err(err)?
                .with_optimization_level(GraphOptimizationLevel::Level3)
                .map_err(err)?
                .with_intra_threads(threads)
                .map_err(err)?
                .commit_from_file(dir.join("rerank.onnx"))
                .map_err(err)?;
            Ok(OnnxScorer { session: Mutex::new(session), _env: env, vocab, cls, unk })
        }

        fn ids(&self, text: &str) -> Vec<i64> {
            // The model was scored offline with 臺 written as 台 (the default display).
            let mut v = vec![self.cls];
            v.extend(text.chars().map(|c| if c == '臺' { '台' } else { c }).map(|c| *self.vocab.get(&c).unwrap_or(&self.unk)));
            v
        }

        fn run(&self, texts: &[&str]) -> Result<Vec<f64>, String> {
            let rows: Vec<Vec<i64>> = texts.iter().map(|t| self.ids(t)).collect();
            let len = rows.iter().map(Vec::len).max().unwrap_or(1);
            let mut ids = Vec::with_capacity(rows.len() * len);
            let mut mask = Vec::with_capacity(rows.len() * len);
            for r in &rows {
                ids.extend(r.iter().copied().chain(std::iter::repeat(0).take(len - r.len())));
                mask.extend(std::iter::repeat(1i64).take(r.len()).chain(std::iter::repeat(0).take(len - r.len())));
            }
            let shape = [rows.len(), len];
            let ids = Tensor::from_array((shape, ids)).map_err(err)?;
            let mask = Tensor::from_array((shape, mask)).map_err(err)?;
            let mut s = self.session.lock().unwrap_or_else(|e| e.into_inner());
            let out = s.run(ort::inputs!["input_ids" => ids, "attention_mask" => mask]).map_err(err)?;
            let tensor = out.get("logprob").ok_or_else(|| "rerank.onnx missing 'logprob' output".to_string())?;
            let (_, lp) = tensor.try_extract_tensor::<f32>().map_err(err)?;
            Ok(lp.iter().map(|&x| x as f64).collect())
        }
    }

    impl super::Rescore for OnnxScorer {
        fn logprob(&self, texts: &[&str]) -> Option<Vec<f64>> {
            self.run(texts).ok()
        }
    }
}
