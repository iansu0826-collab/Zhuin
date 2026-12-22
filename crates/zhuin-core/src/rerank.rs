//! Reranking the n-best conversions with a neural language model (prototype).
//!
//! The beam search keeps its n-gram scores; a reranker adds `weight × log P(text)` from a
//! character-level GPT2 (CKIP `gpt2-base-chinese`, exported by `tools/export_gpt2_onnx.py`) and
//! puts the best of up to `nbest` + `refine` candidates first. Offline, w = 0.4 over the top 5 lowered
//! selections / 100 chars 3.16 → 2.91 (PTT), 3.77 → 3.43 (Gossiping), 1.90 → 1.66 (Dcard); see
//! docs/BASELINE.md. The ONNX Runtime scorer needs the cargo feature `rerank`.

use std::collections::{HashMap, HashSet};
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

    /// Like [`Rescore::logprob_with_prefix`], but leaves texts out (`None`) once the ones before
    /// them take more than `max_steps` steps of the model. Defaults to scoring all.
    fn logprob_within(&self, prefix: &str, texts: &[&str], max_steps: usize) -> Option<Vec<Option<f64>>> {
        let _ = max_steps;
        Some(self.logprob_with_prefix(prefix, texts)?.into_iter().map(Some).collect())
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
/// How many candidates are rescored first, at most, out of how many, and how many more once the
/// scores of the first ones are known (docs/NBEST_PLAN.md: about as good as rescoring all 64).
pub const DEFAULT_NBEST: usize = 12;
pub const DEFAULT_NBEST_TONELESS: usize = 12;
pub const DEFAULT_POOL: usize = 64;
pub const DEFAULT_REFINE: usize = 4;
pub const DEFAULT_MAX_STEPS: usize = 16;
/// A candidate is rescored in the second round only if its estimated total is at most this much
/// (ln) below the best total so far.
const REFINE_MARGIN: f64 = 1.0;
/// Candidates whose n-gram score is further (ln) below the first one's are not rescored: the
/// neural score hardly ever makes up for more.
pub const MAX_LOSS: f64 = 8.0;
/// What a candidate loses (ln) for each 嗎／嘛／麼 of the first one it has another of these for:
/// they sound the same and stand in the same places, and the neural score is wrong as often as
/// right where it prefers another by little (docs/NBEST_PLAN.md, 7).
const PARTICLE_PENALTY: f64 = 1.5;
const CACHE_MAX: usize = 4096;

pub struct Rerank {
    pub(crate) scorer: Box<dyn Rescore>,
    pub weight: f64,
    /// How many candidates are rescored first (toned input).
    pub nbest: usize,
    /// The same for toneless input, where more sentences fit the keys.
    pub nbest_toneless: usize,
    /// How many candidates the search hands over; those rescored are chosen from them
    /// ([`pick_diverse`]).
    pub pool: usize,
    /// How many more may be rescored once the scores of the first ones are known.
    pub refine: usize,
    /// How many characters the model may read for one conversion, besides those it has read for
    /// earlier ones: bounds the time a key takes. Candidates over it are not rescored.
    pub max_steps: usize,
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

/// One place where a candidate differs from the first one: `(start, end)` in characters of the
/// first one and what stands there instead.
type Edit = (usize, usize, String);

/// Where each candidate differs from the first one: every run of different characters when they
/// are equally long, else everything between the common beginning and end. 他／她／它 and 臺／台
/// count as the same (the reranker does not decide between them).
fn edits_from_first(cands: &[Candidate]) -> Vec<Vec<Edit>> {
    let plain = |t: &str| -> Vec<char> {
        t.chars()
            .map(|c| match c {
                '她' | '它' => '他',
                '臺' => '台',
                c => c,
            })
            .collect()
    };
    let top = plain(&cands[0].text);
    cands
        .iter()
        .map(|c| {
            let t = plain(&c.text);
            let mut out = Vec::new();
            if t.len() == top.len() {
                let mut i = 0;
                while i < t.len() {
                    let start = i;
                    while i < t.len() && t[i] != top[i] {
                        i += 1;
                    }
                    if i > start {
                        out.push((start, i, t[start..i].iter().collect()));
                    }
                    i += 1;
                }
            } else {
                let a = t.iter().zip(&top).take_while(|(x, y)| x == y).count();
                let most = t.len().min(top.len()) - a;
                let b = t.iter().rev().zip(top.iter().rev()).take(most).take_while(|(x, y)| x == y).count();
                out.push((a, top.len() - b, t[a..t.len() - b].iter().collect()));
            }
            out
        })
        .collect()
}

/// How many 嗎／嘛／麼 of `top` are another of the three in `text`.
fn particle_swaps(top: &str, text: &str) -> usize {
    let particle = |c: char| matches!(c, '嗎' | '嘛' | '麼');
    if top.chars().count() != text.chars().count() {
        return 0;
    }
    top.chars().zip(text.chars()).filter(|&(a, b)| a != b && particle(a) && particle(b)).count()
}

/// The `n` candidates to rescore, best first: the first one, then in search order those that bring
/// an edit not seen yet (the n-best list is mostly the same few edits combined in every way),
/// then the best of the others if there is room.
fn pick_diverse(edits: &[Vec<Edit>], n: usize) -> Vec<usize> {
    let mut seen: HashSet<&Edit> = HashSet::new();
    let mut picked = vec![0];
    let mut others = Vec::new();
    for (i, e) in edits.iter().enumerate().skip(1) {
        if picked.len() == n {
            break;
        }
        if e.iter().any(|x| !seen.contains(x)) {
            seen.extend(e);
            picked.push(i);
        } else {
            others.push(i);
        }
    }
    others.truncate(n - picked.len());
    picked.extend(others);
    picked.sort_unstable();
    picked
}

impl Rerank {
    /// Candidates to ask the search for when `limit` are rescored first.
    pub fn search_size(&self, limit: usize) -> usize {
        self.pool.max(limit)
    }

    pub fn new(scorer: Box<dyn Rescore>) -> Self {
        Rerank { scorer, weight: DEFAULT_WEIGHT, nbest: DEFAULT_NBEST, nbest_toneless: DEFAULT_NBEST_TONELESS, pool: DEFAULT_POOL, refine: DEFAULT_REFINE, max_steps: DEFAULT_MAX_STEPS, cache: Mutex::new(HashMap::new()) }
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

    /// Like [`Rerank::reorder_with_prefix`], rescoring up to `limit` candidates (and up to
    /// `refine` more in a second round when there is a larger pool).
    pub fn reorder_with_prefix_limit(&self, prefix: &str, cands: &mut [Candidate], limit: usize) {
        if cands.len() < 2 || limit < 2 {
            return;
        }
        // N-gram scores as they count against the neural ones.
        let base: Vec<f64> =
            cands.iter().map(|c| c.score - PARTICLE_PENALTY * particle_swaps(&cands[0].text, &c.text) as f64).collect();
        let mut lp: Vec<Option<f64>> = vec![None; cands.len()];
        let least = cands[0].score - MAX_LOSS;
        let pool = cands.iter().take(self.search_size(limit)).take_while(|c| c.score >= least).count();
        let edits = edits_from_first(&cands[..pool]);
        let first = pick_diverse(&edits, limit);
        if !self.score_into(prefix, cands, &first, self.max_steps, &mut lp) {
            return;
        }
        let more = self.pick_refine(&base, &edits, &first, &lp);
        if !more.is_empty() {
            self.score_into(prefix, cands, &more, self.max_steps / 4, &mut lp);
        }
        // The rescored ones by total (stable), then the others in search order.
        let mut order: Vec<usize> = (0..cands.len()).collect();
        order.sort_by(|&a, &b| match (lp[a], lp[b]) {
            (Some(x), Some(y)) => (base[b] + self.weight * y).total_cmp(&(base[a] + self.weight * x)),
            (x, y) => y.is_some().cmp(&x.is_some()),
        });
        let sorted: Vec<Candidate> = order.iter().map(|&i| cands[i].clone()).collect();
        for (slot, c) in cands.iter_mut().zip(sorted) {
            *slot = c;
        }
    }

    /// Neural scores of the candidates `which` into `lp`; false if the scorer failed.
    fn score_into(&self, prefix: &str, cands: &[Candidate], which: &[usize], max_steps: usize, lp: &mut [Option<f64>]) -> bool {
        let mut missing: Vec<&str> = Vec::new();
        {
            let cache = self.cache.lock().unwrap_or_else(|e| e.into_inner());
            for &i in which {
                let text = cands[i].text.as_str();
                lp[i] = cache.get(&cache_key(prefix, text)).copied();
                if lp[i].is_none() && !missing.contains(&text) {
                    missing.push(text);
                }
            }
        }
        if missing.is_empty() {
            return true;
        }
        let Some(scores) = self.scorer.logprob_within(prefix, &missing, max_steps) else { return false };
        for &i in which {
            if lp[i].is_none() {
                lp[i] = missing.iter().position(|t| *t == cands[i].text).and_then(|k| scores.get(k).copied().flatten());
            }
        }
        let mut cache = self.cache.lock().unwrap_or_else(|e| e.into_inner());
        if cache.len() + missing.len() > CACHE_MAX {
            cache.clear();
        }
        for (t, s) in missing.iter().zip(scores) {
            if let Some(s) = s {
                cache.insert(cache_key(prefix, t), s);
            }
        }
        true
    }

    /// The second round: what each edit did to the neural score in the first one gives an estimate
    /// for the candidates not rescored yet (most of them combine edits already seen). The up to
    /// `refine` best estimates that could still win.
    fn pick_refine(&self, scores: &[f64], edits: &[Vec<Edit>], first: &[usize], lp: &[Option<f64>]) -> Vec<usize> {
        let Some(base) = lp[0].filter(|_| self.refine > 0) else { return Vec::new() };
        let mut gain: HashMap<&Edit, f64> = HashMap::new();
        for &i in first {
            let Some(v) = lp[i] else { continue };
            let known: f64 = edits[i].iter().filter_map(|e| gain.get(e)).sum();
            let new: Vec<&Edit> = edits[i].iter().filter(|e| !gain.contains_key(e)).collect();
            let each = (v - base - known) / new.len().max(1) as f64;
            for e in new {
                gain.insert(e, each);
            }
        }
        let best = first.iter().filter_map(|&i| lp[i].map(|v| scores[i] + self.weight * v)).fold(f64::MIN, f64::max);
        let mut est: Vec<(f64, usize)> = (0..edits.len())
            .filter(|&i| lp[i].is_none())
            .filter_map(|i| {
                let g: f64 = edits[i].iter().map(|e| gain.get(e).copied()).sum::<Option<f64>>()?;
                Some((scores[i] + self.weight * (base + g), i))
            })
            .filter(|&(t, _)| t > best - REFINE_MARGIN)
            .collect();
        est.sort_by(|a, b| b.0.total_cmp(&a.0));
        est.truncate(self.refine);
        est.into_iter().map(|(_, i)| i).collect()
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

#[cfg(test)]
mod tests {
    use super::*;

    /// Likes some characters; remembers what it was asked to score.
    struct Likes(&'static str, std::sync::Arc<Mutex<Vec<String>>>);
    impl Rescore for Likes {
        fn logprob(&self, texts: &[&str]) -> Option<Vec<f64>> {
            self.1.lock().unwrap().extend(texts.iter().map(|t| t.to_string()));
            Some(texts.iter().map(|t| t.chars().filter(|&c| self.0.contains(c)).count() as f64 * 10.0).collect())
        }
    }

    fn cands(list: &[(&str, f64)]) -> Vec<Candidate> {
        list.iter().map(|(t, s)| Candidate { text: t.to_string(), segments: Vec::new(), score: *s }).collect()
    }

    #[test]
    fn edits_are_runs_of_different_characters() {
        let e = edits_from_first(&cands(&[("他今天在家", 0.0), ("她今天再佳", 0.0), ("她今天在家", 0.0), ("他今天在", 0.0), ("他天在家", 0.0)]));
        assert!(e[0].is_empty() && e[2].is_empty(), "a pronoun is no edit");
        assert_eq!(e[1], [(3, 5, "再佳".to_string())]);
        assert_eq!(e[3], [(4, 5, String::new())]);
        assert_eq!(e[4], [(1, 2, String::new())]);
    }

    #[test]
    fn rescores_new_edits_first_and_finds_their_combination() {
        let asked = std::sync::Arc::new(Mutex::new(Vec::new()));
        let mut r = Rerank::new(Box::new(Likes("乙丁", asked.clone())));
        r.nbest = 3;
        // Two independent edits (甲/乙, 丙/丁); a third candidate repeats them in another way.
        let mut c = cands(&[("甲的丙戊", 0.0), ("乙的丙戊", -1.0), ("他的丙戊", -1.5), ("甲的丁戊", -2.0), ("乙的丁戊", -3.0), ("他的丁戊", -3.5)]);
        r.reorder(&mut c);
        assert_eq!(c[0].text, "乙的丙戊", "丁 is not among the first three with a new edit");
        r.nbest = 4;
        asked.lock().unwrap().clear();
        let mut c = cands(&[("甲的丙己", 0.0), ("乙的丙己", -1.0), ("他的丙己", -1.5), ("甲的丁己", -2.0), ("乙的丁己", -3.0), ("他的丁己", -3.5)]);
        r.reorder(&mut c);
        assert_eq!(c[0].text, "乙的丁己", "not rescored in the first round, estimated best");
        assert!(!asked.lock().unwrap().contains(&"他的丁己".to_string()), "cannot win: not rescored");
        assert_eq!(c.len(), 6);
    }

    #[test]
    fn question_particles_change_only_for_a_clear_gain() {
        assert_eq!(particle_swaps("你要喝嗎這樣嘛", "你要喝嘛這樣麼"), 2);
        assert_eq!(particle_swaps("你要嗎", "你要媽"), 0);
        assert_eq!(particle_swaps("他好嗎", "他好的嘛"), 0);
        // The neural score speaks for the second one by 4 (0.4 × 10) in each case.
        let first = |list: &[(&str, f64)]| {
            let mut c = cands(list);
            Rerank::new(Box::new(Likes("嘛乙", Default::default()))).reorder(&mut c);
            c[0].text.clone()
        };
        assert_eq!(first(&[("喝嗎", 0.0), ("喝嘛", -3.0)]), "喝嗎", "by 1.0");
        assert_eq!(first(&[("喝嗎", 0.0), ("喝嘛", -2.0)]), "喝嘛", "by 2.0");
        assert_eq!(first(&[("喝甲", 0.0), ("喝乙", -3.0)]), "喝乙", "any other character by 1.0");
        // Together with another edit the particle still has to be worth it on its own.
        assert_eq!(first(&[("甲喝嗎", 0.0), ("乙喝嗎", -1.0), ("乙喝嘛", -4.0)]), "乙喝嗎");
    }

    #[test]
    fn candidates_far_below_the_first_are_not_rescored() {
        let asked = std::sync::Arc::new(Mutex::new(Vec::new()));
        let r = Rerank::new(Box::new(Likes("乙", asked.clone())));
        let mut c = cands(&[("甲", 0.0), ("丙", -1.0), ("乙", -MAX_LOSS - 0.1)]);
        r.reorder(&mut c);
        assert_eq!(c[2].text, "乙");
        assert_eq!(asked.lock().unwrap().len(), 2);
    }
}
