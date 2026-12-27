//! C ABI over `zhuin-core`. See `shell/include/zhuin.h` for the contract.
//!
//! All functions are panic-safe (panics are caught and reported as
//! NULL / 0) and take/return UTF-8, NUL-terminated strings.

use std::ffi::{c_char, CStr, CString};
use std::fs::OpenOptions;
use std::io::{BufReader, Read, Seek, SeekFrom, Write};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::path::PathBuf;
use std::sync::atomic::{AtomicU64, Ordering};

use zhuin_core::bopomofo::parse_stream;
use zhuin_core::keyboard::{keys_to_bopomofo, keys_to_syllables};
use zhuin_core::{load_model, Candidate, Engine, Key, Session};

pub struct ZhuinEngine {
    engine: Engine,
    user_file: Option<PathBuf>,
    user_words: Option<PathBuf>,
    model_dir: PathBuf,
    /// The reranker was asked for once in this process (see [`start_rerank`]).
    rerank_started: bool,
    /// Unflushed lines retained if a transient sharing violation prevented writing.
    retry_user: String,
    retry_picks: String,
    retry_last: String,
}

#[cfg(windows)]
struct ProcessFileLock(*mut std::ffi::c_void);

#[cfg(windows)]
impl ProcessFileLock {
    fn acquire() -> Option<Self> {
        extern "system" {
            fn CreateMutexW(attrs: *mut std::ffi::c_void, owner: i32, name: *const u16) -> *mut std::ffi::c_void;
            fn WaitForSingleObject(handle: *mut std::ffi::c_void, ms: u32) -> u32;
            fn CloseHandle(handle: *mut std::ffi::c_void) -> i32;
        }
        const WAIT_OBJECT_0: u32 = 0;
        const WAIT_ABANDONED: u32 = 0x0000_0080;
        let name: Vec<u16> = "Local\\ZhuinUserDataLock\0".encode_utf16().collect();
        // SAFETY: valid NUL-terminated UTF-16 mutex name.
        let h = unsafe { CreateMutexW(std::ptr::null_mut(), 0, name.as_ptr()) };
        if h.is_null() {
            return None;
        }
        let r = unsafe { WaitForSingleObject(h, 2000) };
        if r == WAIT_OBJECT_0 || r == WAIT_ABANDONED {
            Some(ProcessFileLock(h))
        } else {
            unsafe { CloseHandle(h) };
            None
        }
    }
}

#[cfg(windows)]
impl Drop for ProcessFileLock {
    fn drop(&mut self) {
        extern "system" {
            fn ReleaseMutex(handle: *mut std::ffi::c_void) -> i32;
            fn CloseHandle(handle: *mut std::ffi::c_void) -> i32;
        }
        unsafe {
            ReleaseMutex(self.0);
            CloseHandle(self.0);
        }
    }
}

#[cfg(not(windows))]
struct ProcessFileLock;
#[cfg(not(windows))]
impl ProcessFileLock {
    fn acquire() -> Option<Self> {
        Some(ProcessFileLock)
    }
}

pub struct ZhuinResult {
    cands: Vec<Candidate>,
    texts: Vec<CString>,
}

fn guard<T>(default: T, f: impl FnOnce() -> T) -> T {
    catch_unwind(AssertUnwindSafe(f)).unwrap_or(default)
}

unsafe fn cstr<'a>(p: *const c_char) -> Option<&'a str> {
    if p.is_null() {
        None
    } else {
        CStr::from_ptr(p).to_str().ok()
    }
}

/// Neural reranking of the preedit ("rerank" option):
/// - Preferred: `<model dir>/rerank/rerank.zlm` + `vocab.tsv` (pure-Rust `mmap` int8 `ZLM1`,
///   ~10 MB shared across processes, ~1–2 ms load, works on both 32-bit and 64-bit Windows and
///   in sandboxed AppContainer apps).
/// - Legacy fallback (64-bit + feature `rerank` only): `<model dir>/rerank/rerank.onnx` +
///   `rerank_vocab.txt` + `onnxruntime.dll`.
///
/// `ZHUIN_RERANK=0` in the environment keeps it off.
fn start_rerank(e: &mut ZhuinEngine) {
    if e.rerank_started {
        return;
    }
    e.rerank_started = true;
    if std::env::var_os("ZHUIN_RERANK").is_some_and(|v| v == "0") {
        return;
    }
    let dir = e.model_dir.join("rerank");
    if zhuin_core::zlm::ZlmScorer::has_model(&dir) {
        let slot = e.engine.rerank.clone();
        let _ = std::thread::Builder::new().name("zhuin-rerank".into()).spawn(move || {
            if let Ok(s) = zhuin_core::zlm::ZlmScorer::load_dir(&dir) {
                let mut r = zhuin_core::rerank::Rerank::new(Box::new(s));
                r.weight = zhuin_core::zlm::ZLM_DEFAULT_WEIGHT;
                let _ = slot.set(r);
            }
        });
    } else {
        #[cfg(all(feature = "rerank", target_pointer_width = "64"))]
        if dir.join("rerank.onnx").is_file() {
            let slot = e.engine.rerank.clone();
            let _ = std::thread::Builder::new().name("zhuin-rerank".into()).spawn(move || {
                if let Ok(s) = zhuin_core::rerank::OnnxScorer::load(&dir, 4) {
                    let _ = slot.set(zhuin_core::rerank::Rerank::new(Box::new(s)));
                }
            });
        }
    }
}

/// Open a model directory (containing `model.bin`). `user_file` may be NULL.
/// Returns NULL on failure.
///
/// # Safety
/// Pointers must be NULL or valid NUL-terminated strings.
#[no_mangle]
pub unsafe extern "C" fn zhuin_open(model_dir: *const c_char, user_file: *const c_char) -> *mut ZhuinEngine {
    guard(std::ptr::null_mut(), || {
        let Some(dir) = cstr(model_dir) else { return std::ptr::null_mut() };
        let Ok(mut engine) = load_model(std::path::Path::new(dir)) else {
            return std::ptr::null_mut();
        };
        let user_file = cstr(user_file).map(PathBuf::from);
        if let Some(p) = &user_file {
            load_learning(&mut engine, p);
        }
        let user_words = user_file.as_ref().map(|p| p.with_file_name("user_words.tsv"));
        let mut e = ZhuinEngine {
            engine,
            user_file,
            user_words,
            model_dir: PathBuf::from(dir),
            rerank_started: false,
            retry_user: String::new(),
            retry_picks: String::new(),
            retry_last: String::new(),
        };
        load_words(&mut e);
        Box::into_raw(Box::new(e))
    })
}

/// # Safety
/// `e` must come from `zhuin_open` and not be used afterwards.
#[no_mangle]
pub unsafe extern "C" fn zhuin_close(e: *mut ZhuinEngine) {
    guard((), || {
        if !e.is_null() {
            drop(Box::from_raw(e));
        }
    })
}

/// Convert Dachen keystrokes to up to `nbest` candidate sentences.
/// Returns NULL on error or empty input.
///
/// # Safety
/// `e` must be valid; `keys` a valid NUL-terminated string.
#[no_mangle]
pub unsafe extern "C" fn zhuin_convert(e: *mut ZhuinEngine, keys: *const c_char, nbest: u32) -> *mut ZhuinResult {
    guard(std::ptr::null_mut(), || {
        let (Some(e), Some(keys)) = (e.as_ref(), cstr(keys)) else {
            return std::ptr::null_mut();
        };
        let input = keys_to_syllables(keys);
        let cands = e.engine.convert(&input, nbest.max(1) as usize);
        if cands.is_empty() {
            return std::ptr::null_mut();
        }
        let texts = cands
            .iter()
            .map(|c| CString::new(c.text.replace('\0', "")).unwrap_or_default())
            .collect();
        Box::into_raw(Box::new(ZhuinResult { cands, texts }))
    })
}

/// # Safety
/// `r` must be NULL or from `zhuin_convert`.
#[no_mangle]
pub unsafe extern "C" fn zhuin_result_count(r: *const ZhuinResult) -> u32 {
    guard(0, || r.as_ref().map_or(0, |r| r.cands.len() as u32))
}

/// Candidate `i` as UTF-8; valid until `zhuin_result_free`. NULL if out of range.
///
/// # Safety
/// `r` must be NULL or from `zhuin_convert`.
#[no_mangle]
pub unsafe extern "C" fn zhuin_result_text(r: *const ZhuinResult, i: u32) -> *const c_char {
    guard(std::ptr::null(), || {
        r.as_ref()
            .and_then(|r| r.texts.get(i as usize))
            .map_or(std::ptr::null(), |s| s.as_ptr())
    })
}

/// # Safety
/// `r` must be NULL or from `zhuin_convert`, and not used afterwards.
#[no_mangle]
pub unsafe extern "C" fn zhuin_result_free(r: *mut ZhuinResult) {
    guard((), || {
        if !r.is_null() {
            drop(Box::from_raw(r));
        }
    })
}

/// Tell the engine the user accepted candidate `i`; it learns from it and
/// appends new entries to the user file. Returns 1 on success.
///
/// # Safety
/// `e` and `r` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_commit(e: *mut ZhuinEngine, r: *const ZhuinResult, i: u32) -> i32 {
    guard(0, || {
        let (Some(e), Some(r)) = (e.as_mut(), r.as_ref()) else { return 0 };
        let Some(c) = r.cands.get(i as usize) else { return 0 };
        let words: Vec<&str> = c.segments.iter().map(|s| s.text.as_str()).collect();
        e.engine.learn(&words);
        persist(e);
        1
    })
}

/// 1 if the last syllable in `keys` is still being typed (no tone key or
/// space yet), else 0. Used to decide whether Space means "first tone".
///
/// # Safety
/// `keys` must be a valid NUL-terminated string.
#[no_mangle]
pub unsafe extern "C" fn zhuin_keys_pending(keys: *const c_char) -> i32 {
    guard(0, || {
        let Some(keys) = cstr(keys) else { return 0 };
        let syl = parse_stream(&keys_to_bopomofo(keys), 0);
        matches!(syl.last(), Some(s) if s.tone() == 0) as i32
    })
}

fn load_words(e: &mut ZhuinEngine) -> i32 {
    let Some(p) = &e.user_words else { return -1 };
    // A file being rewritten (by the settings program) may be missing for a moment: keep the
    // words as they are and try again at the next check (-1 tells the caller so).
    let Ok(text) = std::fs::read_to_string(p) else { return -1 };
    // Deleted words stop being boosted; changed lines (reading, weight) apply at once.
    e.engine.reload_user_words(&text).map_or(-1, |(added, _)| added as i32)
}

/// (Re)load `user_words.tsv` (next to the user file). Lines that were already
/// loaded are skipped. Returns the number of words added, or -1 on error.
///
/// # Safety
/// `e` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_reload_user_words(e: *mut ZhuinEngine) -> i32 {
    guard(-1, || e.as_mut().map_or(-1, load_words))
}

/// ABI version; bumped on incompatible changes.
#[no_mangle]
pub extern "C" fn zhuin_abi_version() -> u32 {
    14
}

/// The text before the cursor in the document (UTF-8, a few characters are enough): the first
/// words typed next are converted as its continuation. NULL or "" = start of a sentence.
///
/// # Safety
/// `s` must be valid; `text` NULL or a NUL-terminated string.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_set_context(s: *mut ZhuinSession, text: *const c_char) {
    guard((), || {
        let Some(s) = sess(s) else { return };
        // SAFETY: the engine outlives its sessions (see zhuin_session_new).
        let Some(e) = (unsafe { s.engine.as_ref() }) else { return };
        let text = cstr(text).unwrap_or("");
        s.session.set_context(&e.engine, text);
    })
}

/// Reconversion: put committed `text` (the selection in the document, UTF-8) back into the
/// composition, unchanged until another candidate is picked. Returns 1 if it did; then the
/// caller replaces the selection with the composition (preedit).
///
/// # Safety
/// `s` must be valid; `text` NULL or a NUL-terminated string.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_reconvert(s: *mut ZhuinSession, text: *const c_char) -> i32 {
    guard(0, || {
        let Some(s) = sess(s) else { return 0 };
        let Some(text) = cstr(text) else { return 0 };
        // SAFETY: as above.
        let Some(e) = (unsafe { s.engine.as_mut() }) else { return 0 };
        let ok = s.session.reconvert(&mut e.engine, text);
        s.sync();
        i32::from(ok)
    })
}

/// Compute an on-demand X-Ray diagnostic JSON snapshot (n-gram vs ZLM1 neural rerank,
/// Rank-1 flip detection, 64-char context, latency, and active feature tags).
/// Returned pointer is valid until the next call on `s`.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_xray_json(s: *mut ZhuinSession) -> *const c_char {
    guard(c"".as_ptr(), || {
        let Some(s) = sess(s) else { return c"".as_ptr() };
        // SAFETY: the engine outlives its sessions (see zhuin_session_new).
        let Some(e) = (unsafe { s.engine.as_ref() }) else { return c"".as_ptr() };
        let json = s.session.inspect_xray_json(&e.engine);
        s.xray = CString::new(json.replace('\0', "")).unwrap_or_default();
        s.xray.as_ptr()
    })
}

/// Switch an option by name: "auto_pair", "simplified", "tai" (台 for 臺), "numbers", "numbers_first", "alnum_first", "assoc", "emoji",
/// "emoji_unnumbered" (emoji take no select key), "mixed_english", "rerank" (neural reranking of the preedit, see [`start_rerank`]), and the fuzzy sounds "fuzzy_en_eng" (ㄣ/ㄥ), "fuzzy_zh_z" (ㄓ/ㄗ),
/// "fuzzy_ch_c" (ㄔ/ㄘ), "fuzzy_sh_s" (ㄕ/ㄙ), and "typo_adjacent" (adjacent-key typos: ㄎㄧˇ finds 你).
/// Returns 1 if the name is known.
///
/// # Safety
/// `s` must be valid and `name` a NUL-terminated string.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_set_option(s: *mut ZhuinSession, name: *const c_char, on: i32) -> i32 {
    guard(0, || {
        let (Some(s), Some(name)) = (sess(s), cstr(name)) else { return 0 };
        let on = on != 0;
        // Fuzzy sounds are engine options.
        let fuzzy = match name {
            "fuzzy_en_eng" => Some(zhuin_core::engine::FUZZY_EN_ENG),
            "fuzzy_zh_z" => Some(zhuin_core::engine::FUZZY_ZH_Z),
            "fuzzy_ch_c" => Some(zhuin_core::engine::FUZZY_CH_C),
            "fuzzy_sh_s" => Some(zhuin_core::engine::FUZZY_SH_S),
            _ => None,
        };
        if name == "rerank" {
            // SAFETY: the engine outlives its sessions (see zhuin_session_new).
            if let Some(e) = unsafe { s.engine.as_mut() } {
                e.engine.use_rerank = on;
                if on {
                    start_rerank(e);
                }
            }
            s.sync();
            return 1;
        }
        if name == "typo_adjacent" {
            // SAFETY: the engine outlives its sessions (see zhuin_session_new).
            if let Some(e) = unsafe { s.engine.as_mut() } {
                e.engine.opts.typo = on;
            }
            s.sync();
            return 1;
        }
        if let Some(bit) = fuzzy {
            // SAFETY: the engine outlives its sessions (see zhuin_session_new).
            if let Some(e) = unsafe { s.engine.as_mut() } {
                if on {
                    e.engine.opts.fuzzy |= bit;
                } else {
                    e.engine.opts.fuzzy &= !bit;
                }
            }
            s.sync();
            return 1;
        }
        let mut o = s.session.options().clone();
        match name {
            "auto_pair" => o.auto_pair = on,
            "select_to_word" => o.select_to_word = on,
            "simplified" => o.simplified = on,
            "tai" => o.tai = on,
            "numbers" => o.numbers = on,
            "numbers_first" => o.numbers_first = on,
            "alnum_first" => o.alnum_first = on,
            "assoc" => o.assoc = on,
            "emoji" => o.emoji = on,
            "emoji_unnumbered" => o.emoji_unnumbered = on,
            "mixed_english" => o.mixed_english = on,
            "half_width_full_punct" => o.half_width_full_punct = on,
            "toneless" => o.toneless = on,
            _ => return 0,
        }
        s.session.set_options(o);
        s.sync();
        1
    })
}

/// Forget what was learned (`picks`: pick counts and single-character defaults; `sentences`:
/// word sequences from committed text) in this process. The settings program deletes the files.
///
/// # Safety
/// `e` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_reset_learning(e: *mut ZhuinEngine, picks: i32, sentences: i32) {
    guard((), || {
        if let Some(e) = e.as_mut() {
            e.engine.reset_learning(picks != 0, sentences != 0);
        }
    })
}

/// Re-read the learning files (`user.tsv`, `picks.tsv`, `last_choice.tsv`) after they were
/// replaced (settings import): what this process learned is forgotten first.
///
/// # Safety
/// `e` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_reload_learning(e: *mut ZhuinEngine) {
    guard((), || {
        let Some(e) = e.as_mut() else { return };
        e.engine.reset_learning(true, true);
        let Some(p) = e.user_file.clone() else { return };
        load_learning(&mut e.engine, &p);
    })
}

// ---------------------------------------------------------------- sessions

pub const ZHUIN_KEY_ENTER: u32 = 0x100;
pub const ZHUIN_KEY_ESC: u32 = 0x101;
pub const ZHUIN_KEY_BACKSPACE: u32 = 0x102;
pub const ZHUIN_KEY_DELETE: u32 = 0x103;
pub const ZHUIN_KEY_LEFT: u32 = 0x104;
pub const ZHUIN_KEY_RIGHT: u32 = 0x105;
pub const ZHUIN_KEY_UP: u32 = 0x106;
pub const ZHUIN_KEY_DOWN: u32 = 0x107;
pub const ZHUIN_KEY_HOME: u32 = 0x108;
pub const ZHUIN_KEY_END: u32 = 0x109;
pub const ZHUIN_KEY_PAGEUP: u32 = 0x10A;
pub const ZHUIN_KEY_PAGEDOWN: u32 = 0x10B;
pub const ZHUIN_KEY_TAB: u32 = 0x10C;

/// An input session bound to an engine. The engine must outlive it.
pub struct ZhuinSession {
    engine: *mut ZhuinEngine,
    session: Session,
    // Strings handed out to C; refreshed by `sync`.
    commit: CString,
    preedit: CString,
    cands: Vec<CString>,
    labels: Vec<CString>,
    title: CString,
    /// Text to copy, set right after a "copy" action (empty otherwise).
    clipboard: CString,
    /// Kind and flags of each candidate on the page (GROUP_* | FLAG_*).
    infos: Vec<u32>,
    reading: CString,
    /// Set after Enter added a selection as a user word; handed out once (zhuin_session_notice).
    notice: CString,
    notice_out: CString,
    /// On-demand X-Ray JSON diagnostic snapshot (`zhuin_session_xray_json`).
    xray: CString,
}

impl ZhuinSession {
    /// Hands out the notice (kept alive in `notice_out`) and clears it.
    fn reading_notice_swap(&mut self) -> *const c_char {
        self.notice_out = std::mem::take(&mut self.notice);
        self.notice_out.as_ptr()
    }
    fn sync(&mut self) {
        if let Some(line) = self.session.take_new_user_word() {
            // SAFETY: the engine outlives its sessions (see zhuin_session_new).
            if let Some(eng) = unsafe { self.engine.as_mut() } {
                add_user_word_line(eng, &line);
            }
        }
        if let Some(word) = self.session.take_removed_user_word() {
            // SAFETY: as above.
            if let Some(eng) = unsafe { self.engine.as_mut() } {
                remove_user_word(eng, &word);
            }
        }
        if let Some(n) = self.session.take_notice() {
            self.notice = CString::new(n.replace('\0', "")).unwrap_or_default();
        }
        let clip = self.session.take_clipboard().unwrap_or_default();
        if !clip.is_empty() || !self.clipboard.as_bytes().is_empty() {
            self.clipboard = CString::new(clip.replace('\0', "")).unwrap_or_default();
        }
        // Fast path when completely idle (avoids redundant CString/Vec churn during ApplySettings).
        if !self.session.is_composing() && !self.session.is_choosing() {
            if !self.preedit.as_bytes().is_empty() {
                self.preedit = CString::default();
            }
            self.cands.clear();
            self.labels.clear();
            if !self.title.as_bytes().is_empty() {
                self.title = CString::default();
            }
            if !self.reading.as_bytes().is_empty() {
                self.reading = CString::default();
            }
            self.infos.clear();
            return;
        }
        self.preedit = CString::new(self.session.preedit().replace('\0', "")).unwrap_or_default();
        let page = self.session.page_candidates();
        self.cands = page.iter().map(|(_, t)| CString::new(t.replace('\0', "")).unwrap_or_default()).collect();
        self.labels = page.iter().map(|(k, _)| CString::new(k.to_string()).unwrap_or_default()).collect();
        self.title = CString::new(self.session.title().replace('\0', "")).unwrap_or_default();
        self.reading = CString::new(self.session.reading().replace('\0', "")).unwrap_or_default();
        // SAFETY: as above.
        self.infos = match unsafe { self.engine.as_ref() } {
            Some(eng) => self.session.page_info(&eng.engine),
            None => Vec::new(),
        };
    }
}

fn append(path: &std::path::Path, text: &str) -> bool {
    if text.is_empty() {
        return true;
    }
    let _lock = ProcessFileLock::acquire();
    if let Some(dir) = path.parent() {
        let _ = std::fs::create_dir_all(dir);
    }
    match OpenOptions::new().create(true).append(true).open(path) {
        Ok(mut f) => f.write_all(text.as_bytes()).is_ok(),
        Err(_) => false,
    }
}

/// A user word deleted from the candidate actions: drop its lines from `user_words.tsv` (the
/// other words and comments stay as they are) and stop using it.
fn remove_user_word(eng: &mut ZhuinEngine, word: &str) {
    if let Some(p) = eng.user_words.clone() {
        let _lock = ProcessFileLock::acquire();
        if let Ok(text) = std::fs::read_to_string(&p) {
            let kept: Vec<&str> = text
                .lines()
                .filter(|l| l.trim().trim_start_matches('\u{feff}').split('\t').next().map(str::trim) != Some(word))
                .collect();
            let mut out = kept.join("\n");
            if !out.is_empty() {
                out.push('\n');
            }
            rewrite_unlocked(&p, |w| w.write_all(out.as_bytes()));
        }
    }
    load_words(eng);
}

/// A word pinned from the candidate actions: append it to `user_words.tsv` (so it survives a
/// restart and can be edited there) and load it now.
fn add_user_word_line(eng: &mut ZhuinEngine, line: &str) {
    if let Some(p) = eng.user_words.clone() {
        let _lock = ProcessFileLock::acquire();
        let ends_with_newline = match std::fs::File::open(&p) {
            Ok(mut f) => match f.seek(SeekFrom::End(-1)) {
                Ok(_) => {
                    let mut b = [0u8; 1];
                    f.read_exact(&mut b).map_or(true, |_| b[0] == b'\n')
                }
                Err(_) => true, // empty file
            },
            Err(_) => true,
        };
        let text = if ends_with_newline { format!("{line}\n") } else { format!("\n{line}\n") };
        if let Some(dir) = p.parent() {
            let _ = std::fs::create_dir_all(dir);
        }
        if let Ok(mut f) = OpenOptions::new().create(true).append(true).open(&p) {
            let _ = f.write_all(text.as_bytes());
        }
    }
    let _ = eng.engine.load_user_words(BufReader::new(line.as_bytes()));
}

/// Quick text: `quick_text.tsv` next to the user file, lines `code<TAB>text` (or just `text`).
/// Every text is in the symbol menu's last category; codes are offered when typed as English.
fn load_quick_text(session: &mut Session, e: &ZhuinEngine) {
    let Some(path) = e.user_file.as_ref().map(|p| p.with_file_name("quick_text.tsv")) else { return };
    let text = std::fs::read_to_string(path).unwrap_or_default();
    let mut items = Vec::new();
    let mut codes = Vec::new();
    for l in text.lines().map(|l| l.trim().trim_start_matches('\u{feff}')).filter(|l| !l.is_empty() && !l.starts_with('#')) {
        match l.split_once('\t') {
            Some((code, t)) if !code.trim().is_empty() && !t.trim().is_empty() => {
                items.push(t.trim().to_string());
                codes.push((code.trim().to_string(), t.trim().to_string()));
            }
            _ => items.push(l.rsplit('\t').next().unwrap_or(l).trim().to_string()),
        }
    }
    session.set_quick_text(items);
    session.set_quick_codes(codes);
}

/// Re-read `quick_text.tsv` (after it was edited).
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_reload_quick_text(s: *mut ZhuinSession) {
    guard((), || {
        if let Some(s) = sess(s) {
            let e = &*s.engine;
            load_quick_text(&mut s.session, e);
            s.sync();
        }
    })
}

/// Load the learning files next to `user` (user.tsv, picks.tsv, last_choice.tsv). Programs append
/// to them as the user types; when a file has gathered many lines since it was last compacted it
/// is rewritten as one sorted line per entry with its count (no record of the order things were
/// typed in, and capped in size).
fn load_learning(engine: &mut Engine, user: &std::path::Path) {
    let picks = user.with_file_name("picks.tsv");
    let last = user.with_file_name("last_choice.tsv");
    if let Ok(f) = std::fs::File::open(user) {
        if let Ok(lines) = engine.load_user(BufReader::new(f)) {
            if lines > engine.user_sequences() + 2000 {
                rewrite(user, |w| engine.save_user(w));
            }
        }
    }
    if let Ok(f) = std::fs::File::open(&picks) {
        if let Ok(lines) = engine.load_picks(BufReader::new(f)) {
            if lines > engine.picks_len() + 1000 {
                rewrite(&picks, |w| engine.save_picks(w));
            }
        }
    }
    if let Ok(f) = std::fs::File::open(&last) {
        if let Ok(lines) = engine.load_last_choices(BufReader::new(f)) {
            if lines > engine.last_choices_len() + 1000 {
                rewrite(&last, |w| engine.save_last_choices(w));
            }
        }
    }
}

/// Replace a file through a unique temporary file in the same folder under a cross-process lock,
/// so concurrent processes/threads neither collide on temp names nor see half-written files.
fn rewrite_unlocked(path: &std::path::Path, write: impl FnOnce(&mut std::io::BufWriter<std::fs::File>) -> std::io::Result<()>) {
    static SEQ: AtomicU64 = AtomicU64::new(0);
    let seq = SEQ.fetch_add(1, Ordering::Relaxed);
    let tmp = path.with_extension(format!("tmp{}_{}", std::process::id(), seq));
    let ok = OpenOptions::new().write(true).create_new(true).open(&tmp).and_then(|f| {
        let mut w = std::io::BufWriter::new(f);
        write(&mut w)?;
        w.flush()
    });
    if ok.is_err() || std::fs::rename(&tmp, path).is_err() {
        let _ = std::fs::remove_file(&tmp);
    }
}

fn rewrite(path: &std::path::Path, write: impl FnOnce(&mut std::io::BufWriter<std::fs::File>) -> std::io::Result<()>) {
    let _lock = ProcessFileLock::acquire();
    rewrite_unlocked(path, write);
}

/// Append what the engine learned (n-grams, picks, choices) to the user files.
/// Retains buffered lines (up to a cap) on transient sharing violations instead of silently dropping them.
fn persist(eng: &mut ZhuinEngine) {
    const MAX_RETRY_BYTES: usize = 64 * 1024;
    let lines = eng.engine.take_unsaved_user_lines();
    let picks = eng.engine.take_unsaved_picks();
    let last = eng.engine.take_unsaved_last_choices();
    let Some(p) = eng.user_file.clone() else {
        return; // AppContainer or read-only mode: no user file configured.
    };
    if !lines.is_empty() && eng.retry_user.len() + lines.len() <= MAX_RETRY_BYTES {
        eng.retry_user.push_str(&lines);
    }
    if !picks.is_empty() && eng.retry_picks.len() + picks.len() <= MAX_RETRY_BYTES {
        eng.retry_picks.push_str(&picks);
    }
    if !last.is_empty() && eng.retry_last.len() + last.len() <= MAX_RETRY_BYTES {
        eng.retry_last.push_str(&last);
    }
    if !eng.retry_user.is_empty() && append(&p, &eng.retry_user) {
        eng.retry_user.clear();
    }
    if !eng.retry_picks.is_empty() && append(&p.with_file_name("picks.tsv"), &eng.retry_picks) {
        eng.retry_picks.clear();
    }
    if !eng.retry_last.is_empty() && append(&p.with_file_name("last_choice.tsv"), &eng.retry_last) {
        eng.retry_last.clear();
    }
}

unsafe fn sess<'a>(s: *mut ZhuinSession) -> Option<&'a mut ZhuinSession> {
    s.as_mut().filter(|s| !s.engine.is_null())
}

/// # Safety
/// `e` must be a valid engine that outlives the session.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_new(e: *mut ZhuinEngine) -> *mut ZhuinSession {
    guard(std::ptr::null_mut(), || {
        if e.is_null() {
            return std::ptr::null_mut();
        }
        let mut session = Session::new();
        // Quick text: `quick_text.tsv` next to the user file, lines `code<TAB>text` (or just `text`);
        // shown as the last category of the symbol menu.
        load_quick_text(&mut session, &*e);
        Box::into_raw(Box::new(ZhuinSession {
            engine: e,
            session,
            commit: CString::default(),
            preedit: CString::default(),
            cands: Vec::new(),
            labels: Vec::new(),
            title: CString::default(),
            clipboard: CString::default(),
            notice: CString::default(),
            notice_out: CString::default(),
            infos: Vec::new(),
            reading: CString::default(),
            xray: CString::default(),
        }))
    })
}

/// # Safety
/// `s` must come from `zhuin_session_new`.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_free(s: *mut ZhuinSession) {
    guard((), || {
        if !s.is_null() {
            drop(Box::from_raw(s));
        }
    })
}

/// Clear the session's rolling document history and LM context (e.g., on secure/password fields).
///
/// # Safety
/// `s` must be valid or NULL.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_clear_history(s: *mut ZhuinSession) {
    guard((), || {
        if let Some(s) = sess(s) {
            s.session.clear_history();
        }
    })
}

/// Configure the session. `select_keys` (e.g. "123456789" or "asdfghjkl") are the
/// keys that pick candidates; `per_page` is capped by their number.
///
/// # Safety
/// `s` must be valid; `select_keys` NULL or a valid string.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_set_options(
    s: *mut ZhuinSession,
    select_keys: *const c_char,
    per_page: u32,
    commit_on_punct: i32,
    chinese_punct: i32,
) {
    guard((), || {
        let Some(s) = sess(s) else { return };
        let mut o = s.session.options().clone();
        if let Some(k) = cstr(select_keys) {
            let keys: Vec<char> = k.chars().filter(|c| !c.is_whitespace()).take(10).collect();
            if !keys.is_empty() {
                o.select_keys = keys;
            }
        }
        if per_page > 0 {
            o.per_page = per_page as usize;
        }
        o.commit_on_punct = commit_on_punct != 0;
        o.chinese_punct = chinese_punct != 0;
        s.session.set_options(o);
        s.sync();
    })
}

fn to_key(code: u32) -> Option<Key> {
    Some(match code {
        ZHUIN_KEY_ENTER => Key::Enter,
        ZHUIN_KEY_ESC => Key::Esc,
        ZHUIN_KEY_BACKSPACE => Key::Backspace,
        ZHUIN_KEY_DELETE => Key::Delete,
        ZHUIN_KEY_LEFT => Key::Left,
        ZHUIN_KEY_RIGHT => Key::Right,
        ZHUIN_KEY_UP => Key::Up,
        ZHUIN_KEY_DOWN => Key::Down,
        ZHUIN_KEY_HOME => Key::Home,
        ZHUIN_KEY_END => Key::End,
        ZHUIN_KEY_PAGEUP => Key::PageUp,
        ZHUIN_KEY_PAGEDOWN => Key::PageDown,
        ZHUIN_KEY_TAB => Key::Tab,
        0x20..=0x7e => Key::Char(code as u8 as char),
        _ => return None,
    })
}

/// Feed a key: a printable ASCII character as on a US keyboard without Shift
/// (letters lowercase), or a `ZHUIN_KEY_*` code. Returns 1 if the key was
/// consumed, 0 if the application should handle it (first insert any text
/// from `zhuin_session_commit`).
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_key(s: *mut ZhuinSession, key: u32, shift: i32) -> i32 {
    guard(0, || {
        let Some(s) = sess(s) else { return 0 };
        let Some(k) = to_key(key) else { return 0 };
        let eng = &mut (*s.engine);
        let handled = s.session.handle_key(&mut eng.engine, k, shift != 0);
        persist(eng);
        s.sync();
        handled as i32
    })
}

/// Would `zhuin_session_key` consume this key now? (No side effects; for key *tests*.)
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_would_handle(s: *mut ZhuinSession, key: u32, shift: i32) -> i32 {
    guard(0, || {
        let Some(s) = sess(s) else { return 0 };
        to_key(key).map_or(0, |k| s.session.would_handle(k, shift != 0) as i32)
    })
}

/// Learn from the user's choices (1, default) or not (0). Off also ignores what was learned
/// before (it is kept on disk and used again when turned back on). User words are unaffected.
///
/// # Safety
/// `e` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_set_learning(e: *mut ZhuinEngine, on: i32) {
    guard((), || {
        if let Some(e) = e.as_mut() {
            e.engine.set_learning(on != 0);
        }
    })
}

/// A light-tone reading (這個 ˙ㄍㄜ) also matches other typed tones (1, default) or only
/// the light tone and Space (0).
///
/// # Safety
/// `e` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_set_light_tone_lenient(e: *mut ZhuinEngine, on: i32) {
    guard((), || {
        if let Some(e) = e.as_mut() {
            e.engine.opts.light_tone_lenient = on != 0;
        }
    })
}

/// Number keys type digits where they cannot be Bopomofo (1, default) or are always Bopomofo (0).
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_set_numbers(s: *mut ZhuinSession, on: i32) {
    guard((), || {
        if let Some(s) = sess(s) {
            let mut o = s.session.options().clone();
            o.numbers = on != 0;
            s.session.set_options(o);
            s.sync();
        }
    })
}

/// Associated phrases after a commit (1, default) or not (0).
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_set_assoc(s: *mut ZhuinSession, on: i32) {
    guard((), || {
        if let Some(s) = sess(s) {
            let mut o = s.session.options().clone();
            o.assoc = on != 0;
            s.session.set_options(o);
            s.sync();
        }
    })
}

/// Show emoji related to the word at the cursor in the candidate list (1, default) or not (0).
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_set_emoji(s: *mut ZhuinSession, on: i32) {
    guard((), || {
        if let Some(s) = sess(s) {
            let mut o = s.session.options().clone();
            o.emoji = on != 0;
            s.session.set_options(o);
            s.sync();
        }
    })
}

/// Mixed Chinese/English typing (1, default): letters typed without tone keys that cannot be
/// Bopomofo become English automatically. 0 = always Bopomofo.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_set_mixed_english(s: *mut ZhuinSession, on: i32) {
    guard((), || {
        if let Some(s) = sess(s) {
            let mut o = s.session.options().clone();
            o.mixed_english = on != 0;
            s.session.set_options(o);
            s.sync();
        }
    })
}

/// Full-width (1) or half-width (0, default) Chinese mode.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_set_full_width(s: *mut ZhuinSession, on: i32) {
    guard((), || {
        if let Some(s) = sess(s) {
            let mut o = s.session.options().clone();
            o.full_width = on != 0;
            s.session.set_options(o);
            s.sync();
        }
    })
}

/// Ctrl(+Shift)+`key` (US layout key without Shift, e.g. ',' or '['): Chinese punctuation.
/// Returns 1 if consumed. Check with `zhuin_session_would_handle_ctrl` in key *tests*.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_ctrl_key(s: *mut ZhuinSession, key: u32, shift: i32) -> i32 {
    guard(0, || {
        let Some(s) = sess(s) else { return 0 };
        let Some(c) = char::from_u32(key).filter(|c| c.is_ascii_graphic()) else { return 0 };
        let eng = &mut (*s.engine);
        let handled = s.session.ctrl_key(&mut eng.engine, c, shift != 0);
        persist(eng);
        s.sync();
        handled as i32
    })
}

/// Mouse click on row `row` (0-based) of the current page of the candidate list or symbol menu.
/// Returns 1 if a list was open. Then fetch `zhuin_session_commit` / preedit as after a key.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_select_row(s: *mut ZhuinSession, row: u32) -> i32 {
    guard(0, || {
        let Some(s) = sess(s) else { return 0 };
        let eng = &mut (*s.engine);
        let r = s.session.select_row(&mut eng.engine, row as usize);
        persist(eng);
        s.sync();
        r as i32
    })
}

/// Show the next (`delta` > 0) or previous (`delta` < 0) page of the open list (mouse wheel,
/// clickable page arrows). Returns 1 if a list was open.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_turn_page(s: *mut ZhuinSession, delta: i32) -> i32 {
    guard(0, || {
        let Some(s) = sess(s) else { return 0 };
        let eng = &mut (*s.engine);
        let r = s.session.turn_page(&mut eng.engine, delta);
        s.sync();
        r as i32
    })
}

/// Right-click on row `row` of the candidate list: show that candidate's actions (use, pin as
/// a user word, forget what was learned, copy) in the list. Returns 1 if they opened.
/// After picking "copy", `zhuin_session_clipboard` holds the text.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_candidate_menu(s: *mut ZhuinSession, row: u32) -> i32 {
    guard(0, || {
        let Some(s) = sess(s) else { return 0 };
        let eng = &mut (*s.engine);
        let r = s.session.open_candidate_menu(&mut eng.engine, row as usize);
        s.sync();
        r as i32
    })
}

/// Kind of candidate `i` on the page (low byte: 0 other, 1 word, 2 single character, 3 emoji,
/// 4 English, 5 number) with flags 0x100 (the user's own word) and 0x200 (picked before).
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_candidate_info(s: *mut ZhuinSession, i: u32) -> u32 {
    guard(0, || sess(s).and_then(|s| s.infos.get(i as usize).copied()).unwrap_or(0))
}

/// Bopomofo of the word whose candidates are listed (e.g. "ㄍㄜˋ"), "" for other lists.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_reading(s: *mut ZhuinSession) -> *const c_char {
    guard(std::ptr::null(), || sess(s).map_or(std::ptr::null(), |s| s.reading.as_ptr()))
}

/// Columns of the expanded candidate grid, 0 for a normal list. Rows are laid out left to
/// right, top to bottom; only the highlighted row has select-key labels.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_grid_cols(s: *mut ZhuinSession) -> u32 {
    guard(0, || sess(s).map_or(0, |s| s.session.grid_cols() as u32))
}

/// Expand the candidate list into a grid or back (same as Tab). Returns 1 if a list was open.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_toggle_grid(s: *mut ZhuinSession) -> i32 {
    guard(0, || {
        let Some(s) = sess(s) else { return 0 };
        let eng = &mut (*s.engine);
        let r = s.session.toggle_grid(&mut eng.engine);
        s.sync();
        r as i32
    })
}

/// Text the user just asked to copy (UTF-8), or "" — valid until the next session call.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_clipboard(s: *mut ZhuinSession) -> *const c_char {
    guard(std::ptr::null(), || sess(s).map_or(std::ptr::null(), |s| s.clipboard.as_ptr()))
}

/// Would `zhuin_session_ctrl_key` consume this key? (No side effects.)
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_would_handle_ctrl(s: *mut ZhuinSession, key: u32, shift: i32) -> i32 {
    guard(0, || {
        let Some(s) = sess(s) else { return 0 };
        let Some(c) = char::from_u32(key).filter(|c| c.is_ascii_graphic()) else { return 0 };
        s.session.would_handle_ctrl(c, shift != 0) as i32
    })
}

/// Title of the open list: the symbol category (e.g. "括號 (2/8)"), "" for ordinary candidates.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_title(s: *mut ZhuinSession) -> *const c_char {
    guard(std::ptr::null(), || sess(s).map_or(std::ptr::null(), |s| s.title.as_ptr()))
}

/// Commit everything in the buffer (e.g. on focus loss). Fetch the text with `zhuin_session_commit`.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_flush(s: *mut ZhuinSession) {
    guard((), || {
        let Some(s) = sess(s) else { return };
        let eng = &mut (*s.engine);
        s.session.flush(&mut eng.engine);
        persist(eng);
        s.sync();
    })
}

/// Discard the buffer without committing.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_reset(s: *mut ZhuinSession) {
    guard((), || {
        if let Some(s) = sess(s) {
            s.session.reset();
            s.sync();
        }
    })
}

/// Text to insert into the application; clears it. Valid until the next call to this function.
/// Never NULL for a valid session ("" if nothing).
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_commit(s: *mut ZhuinSession) -> *const c_char {
    guard(std::ptr::null(), || {
        let Some(s) = sess(s) else { return std::ptr::null() };
        s.commit = CString::new(s.session.take_commit().replace('\0', "")).unwrap_or_default();
        s.commit.as_ptr()
    })
}

/// Where the caret goes with the text just taken from `zhuin_session_commit`: < 0 = that many
/// UTF-16 units before the end of the inserted text (the composition ended inside a bracket
/// pair); > 0 = the text is a closing bracket: if the same character follows the caret, move
/// past it instead of inserting; 0 = after the text. Cleared by the call.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_caret_move(s: *mut ZhuinSession) -> i32 {
    guard(0, || sess(s).map_or(0, |s| s.session.take_caret_move()))
}

/// The selection (Shift+arrows while composing) in the preedit, UTF-16 units: returns 1 and
/// sets `start` / `end`, or 0 when nothing is selected.
///
/// # Safety
/// `s` must be valid; `start` / `end` valid pointers or NULL.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_selection(s: *mut ZhuinSession, start: *mut u32, end: *mut u32) -> i32 {
    guard(0, || {
        let Some((a, b)) = sess(s).and_then(|s| s.session.selection_utf16()) else { return 0 };
        if !start.is_null() {
            *start = a as u32;
        }
        if !end.is_null() {
            *end = b as u32;
        }
        1
    })
}

/// The word at the cursor (the one the candidate list is open for, or would open for after the
/// cursor was moved into the composition) in the preedit, UTF-16 units: 1 and start/end, or 0.
///
/// # Safety
/// `s` must be valid; `start` and `end` may be null.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_cursor_word(s: *mut ZhuinSession, start: *mut u32, end: *mut u32) -> i32 {
    guard(0, || {
        let Some((a, b)) = sess(s).and_then(|s| s.session.cursor_word_utf16()) else { return 0 };
        if !start.is_null() {
            *start = a as u32;
        }
        if !end.is_null() {
            *end = b as u32;
        }
        1
    })
}

/// A short message to show once ("已加入自訂詞彙：…"), "" if none; cleared by the call. Valid
/// until the next call to this function.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_notice(s: *mut ZhuinSession) -> *const c_char {
    guard(std::ptr::null(), || {
        let Some(s) = sess(s) else { return std::ptr::null() };
        s.reading_notice_swap()
    })
}

/// 1 while a composition is active.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_composing(s: *mut ZhuinSession) -> i32 {
    guard(0, || sess(s).map_or(0, |s| s.session.is_composing() as i32))
}

/// Preedit text (converted sentence + Bopomofo being typed). Valid until the next key.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_preedit(s: *mut ZhuinSession) -> *const c_char {
    guard(std::ptr::null(), || sess(s).map_or(std::ptr::null(), |s| s.preedit.as_ptr()))
}

/// Caret position inside the preedit, in UTF-16 code units.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_cursor(s: *mut ZhuinSession) -> u32 {
    guard(0, || sess(s).map_or(0, |s| s.session.cursor_utf16() as u32))
}

/// 1 while the candidate list is open.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_choosing(s: *mut ZhuinSession) -> i32 {
    guard(0, || sess(s).map_or(0, |s| s.session.is_choosing() as i32))
}

/// Number of candidates on the current page.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_candidate_count(s: *mut ZhuinSession) -> u32 {
    guard(0, || sess(s).map_or(0, |s| s.cands.len() as u32))
}

/// Candidate `i` of the current page (UTF-8), or NULL.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_candidate_text(s: *mut ZhuinSession, i: u32) -> *const c_char {
    guard(std::ptr::null(), || {
        sess(s).and_then(|s| s.cands.get(i as usize)).map_or(std::ptr::null(), |c| c.as_ptr())
    })
}

/// Select key label of row `i` (e.g. "1" or "a"), or NULL.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_candidate_label(s: *mut ZhuinSession, i: u32) -> *const c_char {
    guard(std::ptr::null(), || {
        sess(s).and_then(|s| s.labels.get(i as usize)).map_or(std::ptr::null(), |c| c.as_ptr())
    })
}

/// Highlighted row within the page (`UINT32_MAX` when no row is highlighted, e.g. associated phrases).
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_candidate_selected(s: *mut ZhuinSession) -> u32 {
    guard(0, || sess(s).map_or(0, |s| s.session.selected() as u32))
}

/// Current page (0-based) and page count.
///
/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_page(s: *mut ZhuinSession) -> u32 {
    guard(0, || sess(s).map_or(0, |s| s.session.page() as u32))
}

/// # Safety
/// `s` must be valid.
#[no_mangle]
pub unsafe extern "C" fn zhuin_session_page_count(s: *mut ZhuinSession) -> u32 {
    guard(0, || sess(s).map_or(0, |s| s.session.page_count() as u32))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::ffi::CString;

    fn model_dir() -> CString {
        // Build a tiny model on the fly from the sample data.
        use std::fs::File;
        let base = std::path::PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../data/sample");
        let mut lex = zhuin_core::Lexicon::new();
        lex.load_tsv(BufReader::new(File::open(base.join("lexicon.tsv")).unwrap())).unwrap();
        let lm = zhuin_core::train::train(&mut lex, BufReader::new(File::open(base.join("corpus.txt")).unwrap())).unwrap();
        static N: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
        let n = N.fetch_add(1, std::sync::atomic::Ordering::SeqCst);
        let dir = std::env::temp_dir().join(format!("zhuin-ffi-test-{}-{}", std::process::id(), n));
        std::fs::create_dir_all(&dir).unwrap();
        zhuin_core::model::write_bin(&lex, &lm, File::create(dir.join("model.bin")).unwrap()).unwrap();
        CString::new(dir.to_str().unwrap()).unwrap()
    }

    #[test]
    fn open_convert_commit_roundtrip() {
        unsafe {
            let dir = model_dir();
            let user = std::env::temp_dir().join(format!("zhuin-ffi-user-{}.tsv", std::process::id()));
            let _ = std::fs::remove_file(&user);
            let user_c = CString::new(user.to_str().unwrap()).unwrap();
            let e = zhuin_open(dir.as_ptr(), user_c.as_ptr());
            assert!(!e.is_null());

            // 你好 = ㄋㄧˇ ㄏㄠˇ = s u 3 c l 3
            let keys = CString::new("su3cl3").unwrap();
            let r = zhuin_convert(e, keys.as_ptr(), 3);
            assert!(!r.is_null());
            assert!(zhuin_result_count(r) >= 1);
            let top = CStr::from_ptr(zhuin_result_text(r, 0)).to_str().unwrap().to_string();
            assert_eq!(top, "你好");
            assert_eq!(zhuin_commit(e, r, 0), 1);
            zhuin_result_free(r);
            let saved = std::fs::read_to_string(&user).unwrap();
            assert!(saved.contains("<s>\t<s>\t你") && saved.contains("你\t好"), "{saved:?}");

            let none = CString::new("").unwrap();
            assert!(zhuin_convert(e, none.as_ptr(), 3).is_null());
            zhuin_close(e);
        }
    }

    #[test]
    fn pending_detection() {
        unsafe {
            for (k, want) in [("su", 1), ("su3", 0), ("su ", 0), ("", 0), ("su3c", 1)] {
                let c = CString::new(k).unwrap();
                assert_eq!(zhuin_keys_pending(c.as_ptr()), want, "keys={k:?}");
            }
        }
    }

    #[test]
    fn null_safety() {
        unsafe {
            assert!(zhuin_open(std::ptr::null(), std::ptr::null()).is_null());
            assert!(zhuin_convert(std::ptr::null_mut(), std::ptr::null(), 3).is_null());
            assert_eq!(zhuin_result_count(std::ptr::null()), 0);
            zhuin_close(std::ptr::null_mut());
            zhuin_result_free(std::ptr::null_mut());
        }
    }

    unsafe fn type_keys(s: *mut ZhuinSession, keys: &str) {
        for c in keys.chars() {
            zhuin_session_key(s, c as u32, 0);
        }
    }

    #[test]
    fn session_roundtrip_through_c_api() {
        unsafe {
            let dir = model_dir();
            let user = std::env::temp_dir().join(format!("zhuin-ffi-sess-{}", std::process::id())).join("user.tsv");
            let _ = std::fs::remove_dir_all(user.parent().unwrap());
            std::fs::create_dir_all(user.parent().unwrap()).unwrap();
            std::fs::write(user.with_file_name("user_words.tsv"), "愛台\n").unwrap();
            let user_c = CString::new(user.to_str().unwrap()).unwrap();
            let e = zhuin_open(dir.as_ptr(), user_c.as_ptr());
            assert!(!e.is_null());
            let s = zhuin_session_new(e);
            assert!(!s.is_null());

            type_keys(s, "su3cl3");
            assert_eq!(zhuin_session_composing(s), 1);
            assert_eq!(CStr::from_ptr(zhuin_session_preedit(s)).to_str().unwrap(), "你好");
            assert_eq!(zhuin_session_cursor(s), 2);
            // Down opens the candidate list for the word at the cursor.
            assert_eq!(zhuin_session_key(s, ZHUIN_KEY_DOWN, 0), 1);
            assert_eq!(zhuin_session_choosing(s), 1);
            assert!(zhuin_session_candidate_count(s) >= 1);
            assert_eq!(CStr::from_ptr(zhuin_session_candidate_label(s, 0)).to_str().unwrap(), "1");
            zhuin_session_key(s, ZHUIN_KEY_ESC, 0);
            assert_eq!(zhuin_session_choosing(s), 0);
            // Commit.
            assert_eq!(zhuin_session_key(s, ZHUIN_KEY_ENTER, 0), 1);
            assert_eq!(CStr::from_ptr(zhuin_session_commit(s)).to_str().unwrap(), "你好");
            assert_eq!(CStr::from_ptr(zhuin_session_commit(s)).to_str().unwrap(), "");
            assert_eq!(zhuin_session_composing(s), 0);
            assert!(std::fs::read_to_string(&user).unwrap().contains("你"));

            // Default Chinese mode is half-width: idle Space and Shift+symbols are left to the
            // application, Shift+letters start English, while Ctrl Chinese punctuation stays full-width (half_width_full_punct=1).
            assert_eq!(zhuin_session_would_handle(s, ' ' as u32, 0), 0);
            assert_eq!(zhuin_session_would_handle(s, 'a' as u32, 0), 1);
            assert_eq!(zhuin_session_would_handle(s, 'a' as u32, 1), 1);
            assert_eq!(zhuin_session_key(s, ' ' as u32, 0), 0);
            assert_eq!(zhuin_session_key(s, ',' as u32, 1), 0);
            assert_eq!(zhuin_session_would_handle_ctrl(s, ',' as u32, 0), 1);
            assert_eq!(zhuin_session_ctrl_key(s, ',' as u32, 0), 1);
            assert_eq!(CStr::from_ptr(zhuin_session_commit(s)).to_str().unwrap(), "，");

            // Turning half_width_full_punct off restores legacy behavior: Ctrl punctuation becomes half-width.
            assert_eq!(zhuin_session_set_option(s, c"half_width_full_punct".as_ptr(), 0), 1);
            assert_eq!(zhuin_session_ctrl_key(s, ',' as u32, 0), 1);
            assert_eq!(CStr::from_ptr(zhuin_session_commit(s)).to_str().unwrap(), ",");

            // Full-width mode: Space, symbol keys, Shift+letters, mixed English, numbers, Ctrl punct and symbol menu are all full-width.
            zhuin_session_set_full_width(s, 1);
            assert_eq!(zhuin_session_would_handle(s, ' ' as u32, 0), 1);
            assert_eq!(zhuin_session_would_handle(s, 'a' as u32, 1), 1);
            assert_eq!(zhuin_session_key(s, ' ' as u32, 0), 1);
            assert_eq!(CStr::from_ptr(zhuin_session_commit(s)).to_str().unwrap(), "\u{3000}");
            assert_eq!(zhuin_session_key(s, 'a' as u32, 1), 1);
            assert_eq!(zhuin_session_key(s, ZHUIN_KEY_ENTER, 0), 1);
            assert_eq!(CStr::from_ptr(zhuin_session_commit(s)).to_str().unwrap(), "Ａ");
            assert_eq!(zhuin_session_key(s, ',' as u32, 1), 1); // full width: Shift+, types ＜
            assert_eq!(CStr::from_ptr(zhuin_session_commit(s)).to_str().unwrap(), "＜");
            assert_eq!(zhuin_session_ctrl_key(s, ',' as u32, 0), 1);
            assert_eq!(CStr::from_ptr(zhuin_session_commit(s)).to_str().unwrap(), "，");
            type_keys(s, "hello");
            assert_eq!(CStr::from_ptr(zhuin_session_preedit(s)).to_str().unwrap(), "ｈｅｌｌｏ");
            zhuin_session_key(s, ZHUIN_KEY_ENTER, 0);
            assert_eq!(CStr::from_ptr(zhuin_session_commit(s)).to_str().unwrap(), "ｈｅｌｌｏ");
            // backtick opens the symbol menu at its categories; a category shows a grid of symbols
            assert_eq!(zhuin_session_key(s, '`' as u32, 0), 1);
            assert_eq!(zhuin_session_choosing(s), 1);
            assert!(CStr::from_ptr(zhuin_session_title(s)).to_str().unwrap().starts_with("符號"));
            assert_eq!(zhuin_session_grid_cols(s), 0);
            zhuin_session_key(s, '1' as u32, 0);
            assert!(CStr::from_ptr(zhuin_session_title(s)).to_str().unwrap().starts_with("常用標點"));
            assert_eq!(zhuin_session_grid_cols(s), 6);
            zhuin_session_key(s, ZHUIN_KEY_TAB, 0);
            assert!(CStr::from_ptr(zhuin_session_title(s)).to_str().unwrap().starts_with("括號"));
            assert_eq!(zhuin_session_select_row(s, 1), 1); // mouse click on 」 (「 would open a pair)
            assert_eq!(zhuin_session_choosing(s), 0);
            assert_eq!(CStr::from_ptr(zhuin_session_commit(s)).to_str().unwrap(), "」");
            assert_eq!(zhuin_session_select_row(s, 0), 0); // nothing open any more
            // Restore default half-width mode for subsequent checks.
            zhuin_session_set_full_width(s, 0);
            zhuin_session_set_option(s, c"half_width_full_punct".as_ptr(), 1);
            // picking a word candidate is remembered in picks.tsv
            type_keys(s, "g4");
            zhuin_session_key(s, ZHUIN_KEY_DOWN, 0);
            assert_eq!(zhuin_session_select_row(s, 1), 1);
            zhuin_session_key(s, ZHUIN_KEY_ENTER, 0);
            zhuin_session_commit(s);
            assert_eq!(std::fs::read_to_string(user.with_file_name("picks.tsv")).unwrap().lines().count(), 1);
            assert_eq!(std::fs::read_to_string(user.with_file_name("last_choice.tsv")).unwrap().lines().count(), 1);
            zhuin_set_learning(e, 0);
            type_keys(s, "g4");
            zhuin_session_key(s, ZHUIN_KEY_DOWN, 0);
            zhuin_session_select_row(s, 1);
            zhuin_session_key(s, ZHUIN_KEY_ENTER, 0);
            zhuin_session_commit(s);
            assert_eq!(std::fs::read_to_string(user.with_file_name("picks.tsv")).unwrap().lines().count(), 1); // off: not recorded
            zhuin_set_learning(e, 1);
            zhuin_session_set_emoji(s, 0);
            // mixed English
            zhuin_session_reset(s);
            type_keys(s, "hello");
            assert_eq!(CStr::from_ptr(zhuin_session_preedit(s)).to_str().unwrap(), "hello");
            zhuin_session_reset(s);
            zhuin_session_set_mixed_english(s, 0);
            type_keys(s, "hello");
            assert_ne!(CStr::from_ptr(zhuin_session_preedit(s)).to_str().unwrap(), "hello");
            zhuin_session_reset(s);
            zhuin_session_set_mixed_english(s, 1);

            // User word from user_words.tsv is active.
            type_keys(s, "94w96");
            assert_eq!(CStr::from_ptr(zhuin_session_preedit(s)).to_str().unwrap(), "愛台");
            zhuin_session_reset(s);
            assert_eq!(zhuin_session_composing(s), 0);

            // Right-click actions: copy hands out the text once; pinning appends user_words.tsv.
            type_keys(s, "su3cl3");
            zhuin_session_key(s, ZHUIN_KEY_DOWN, 0);
            let first = CStr::from_ptr(zhuin_session_candidate_text(s, 0)).to_str().unwrap().to_string();
            assert_eq!(zhuin_session_candidate_menu(s, 0), 1);
            let n = zhuin_session_candidate_count(s);
            let label = |i: u32| CStr::from_ptr(zhuin_session_candidate_text(s, i)).to_str().unwrap().to_string();
            let copy = (0..n).find(|&i| label(i) == "複製").unwrap();
            zhuin_session_select_row(s, copy);
            assert_eq!(CStr::from_ptr(zhuin_session_clipboard(s)).to_str().unwrap(), first);
            zhuin_session_key(s, ZHUIN_KEY_ESC, 0); // close the list again
            assert_eq!(CStr::from_ptr(zhuin_session_clipboard(s)).to_str().unwrap(), "");
            zhuin_session_key(s, ZHUIN_KEY_DOWN, 0);
            zhuin_session_candidate_menu(s, 0);
            let pin = (0..zhuin_session_candidate_count(s)).find(|&i| label(i).starts_with("加入自訂詞彙")).unwrap();
            zhuin_session_select_row(s, pin);
            let words = std::fs::read_to_string(user.with_file_name("user_words.tsv")).unwrap();
            assert!(words.contains(&format!("{first}\t")), "{words}");
            assert_eq!(zhuin_session_turn_page(s, 1), 0); // no list open
            zhuin_session_reset(s);

            // ...and deleting it from its actions removes only its line; 愛台 stays.
            type_keys(s, "su3cl3");
            zhuin_session_key(s, ZHUIN_KEY_DOWN, 0);
            let row = (0..zhuin_session_candidate_count(s)).find(|&i| label(i) == first).unwrap();
            zhuin_session_candidate_menu(s, row);
            let del = (0..zhuin_session_candidate_count(s)).find(|&i| label(i) == "從自訂詞彙刪除").expect("delete offered");
            zhuin_session_select_row(s, del);
            let words = std::fs::read_to_string(user.with_file_name("user_words.tsv")).unwrap();
            assert!(!words.contains(&format!("{first}\t")), "{words}");
            assert!(words.contains("愛台"), "{words}");
            zhuin_session_reset(s);
            type_keys(s, "94w96");
            assert_eq!(CStr::from_ptr(zhuin_session_preedit(s)).to_str().unwrap(), "愛台");
            zhuin_session_reset(s);

            zhuin_session_set_options(s, c"asd".as_ptr(), 3, 0, 1);
            type_keys(s, "g4");
            zhuin_session_key(s, ZHUIN_KEY_DOWN, 0);
            assert!(zhuin_session_candidate_count(s) <= 3);
            assert_eq!(CStr::from_ptr(zhuin_session_candidate_label(s, 0)).to_str().unwrap(), "a");
            zhuin_session_flush(s);
            assert!(!CStr::from_ptr(zhuin_session_commit(s)).to_bytes().is_empty());

            assert_eq!(zhuin_session_key(std::ptr::null_mut(), 'a' as u32, 0), 0);
            assert!(zhuin_session_commit(std::ptr::null_mut()).is_null());
            zhuin_session_free(s);
            zhuin_close(e);
        }
    }

    /// Every entry point with null pointers, out-of-range indexes, invalid key codes and invalid
    /// UTF-8: the IME passes whatever Windows gives it, and a panic or a crash here would take the
    /// host program down.
    #[test]
    fn hostile_arguments_do_not_crash() {
        let null_s: *mut ZhuinSession = std::ptr::null_mut();
        let null_e: *mut ZhuinEngine = std::ptr::null_mut();
        let bad = [0xFFu8, 0xFE, 0x00];
        let bad = bad.as_ptr() as *const c_char;
        unsafe {
            assert!(zhuin_open(std::ptr::null(), std::ptr::null()).is_null());
            assert!(zhuin_open(bad, bad).is_null());
            zhuin_close(null_e);
            assert!(zhuin_convert(null_e, bad, 5).is_null());
            assert_eq!(zhuin_result_count(std::ptr::null()), 0);
            let _ = zhuin_result_text(std::ptr::null(), 3);
            zhuin_result_free(std::ptr::null_mut());
            let _ = zhuin_commit(null_e, std::ptr::null(), 0);
            let _ = zhuin_keys_pending(std::ptr::null());
            let _ = zhuin_keys_pending(bad);
            let _ = zhuin_reload_user_words(null_e);
            let _ = zhuin_session_set_option(null_s, bad, 1);
            zhuin_reset_learning(null_e, 1, 1);
            zhuin_reload_learning(null_e);
            zhuin_session_reload_quick_text(null_s);
            assert!(zhuin_session_new(null_e).is_null());
            zhuin_session_free(null_s);
            for f in [zhuin_session_key, zhuin_session_would_handle, zhuin_session_ctrl_key, zhuin_session_would_handle_ctrl] {
                assert_eq!(f(null_s, 'a' as u32, 0), 0);
            }
            zhuin_set_learning(null_e, 1);
            zhuin_set_light_tone_lenient(null_e, 1);
            for f in [zhuin_session_set_numbers, zhuin_session_set_assoc, zhuin_session_set_emoji, zhuin_session_set_mixed_english, zhuin_session_set_full_width] {
                f(null_s, 1);
            }
            zhuin_session_set_options(null_s, bad, 99, 1, 1);
            let _ = (zhuin_session_select_row(null_s, 0), zhuin_session_turn_page(null_s, 1), zhuin_session_candidate_menu(null_s, 0));
            let _ = (zhuin_session_candidate_info(null_s, 0), zhuin_session_reading(null_s), zhuin_session_grid_cols(null_s));
            let _ = (zhuin_session_toggle_grid(null_s), zhuin_session_clipboard(null_s), zhuin_session_title(null_s));
            zhuin_session_flush(null_s);
            zhuin_session_reset(null_s);
            let _ = (zhuin_session_commit(null_s), zhuin_session_composing(null_s), zhuin_session_preedit(null_s));
            let _ = (zhuin_session_cursor(null_s), zhuin_session_choosing(null_s), zhuin_session_candidate_count(null_s));
            let _ = (zhuin_session_candidate_text(null_s, 0), zhuin_session_candidate_label(null_s, 0));
            let _ = (zhuin_session_candidate_selected(null_s), zhuin_session_page(null_s), zhuin_session_page_count(null_s));
            let _ = (zhuin_session_reconvert(null_s, bad), zhuin_session_reconvert(null_s, std::ptr::null()));
            zhuin_session_set_context(null_s, bad);
            zhuin_session_set_context(null_s, std::ptr::null());
            zhuin_session_clear_history(null_s);
            let _ = zhuin_session_xray_json(null_s);
            let _ = (zhuin_session_selection(null_s, std::ptr::null_mut(), std::ptr::null_mut()), zhuin_session_cursor_word(null_s, std::ptr::null_mut(), std::ptr::null_mut()));
            let _ = (zhuin_session_notice(null_s), zhuin_session_caret_move(null_s));

            // A live session: invalid key codes, rows and indexes far out of range, bad strings.
            let dir = model_dir();
            let e = zhuin_open(dir.as_ptr(), std::ptr::null());
            assert!(!e.is_null());
            let s = zhuin_session_new(e);
            zhuin_session_set_options(s, bad, 0, 1, 1);
            zhuin_session_set_options(s, std::ptr::null(), u32::MAX, 1, 1);
            let _ = zhuin_session_set_option(s, std::ptr::null(), 1);
            let _ = zhuin_session_set_option(s, bad, 1);
            zhuin_session_set_context(s, bad);
            zhuin_session_set_context(s, std::ptr::null());
            let _ = zhuin_session_reconvert(s, bad);
            let _ = zhuin_session_reconvert(s, std::ptr::null());
            let _ = zhuin_session_selection(s, std::ptr::null_mut(), std::ptr::null_mut());
            let _ = zhuin_session_cursor_word(s, std::ptr::null_mut(), std::ptr::null_mut());
            let _ = zhuin_session_xray_json(s);
            zhuin_session_clear_history(s);
            for key in [0u32, 0x7F, 0xD800, 0xDFFF, 0x10FFFF, 0x110000, 0x1FF, 0x10D, u32::MAX, 's' as u32, 'u' as u32, '3' as u32, '`' as u32, ZHUIN_KEY_DOWN] {
                let _ = zhuin_session_would_handle(s, key, 1);
                let _ = zhuin_session_key(s, key, 0);
                let _ = zhuin_session_would_handle_ctrl(s, key, 1);
                let _ = zhuin_session_ctrl_key(s, key, 1);
                for row in [0u32, 9, 255, u32::MAX] {
                    let _ = zhuin_session_candidate_text(s, row);
                    let _ = zhuin_session_candidate_label(s, row);
                    let _ = zhuin_session_candidate_info(s, row);
                }
                let _ = zhuin_session_turn_page(s, i32::MAX);
                let _ = zhuin_session_turn_page(s, i32::MIN);
            }
            let _ = zhuin_session_candidate_menu(s, u32::MAX);
            let _ = zhuin_session_select_row(s, u32::MAX);
            let _ = zhuin_session_preedit(s);
            let r = zhuin_convert(e, bad, u32::MAX);
            zhuin_result_free(r);
            let r = zhuin_convert(e, c"su3cl3".as_ptr(), 3);
            let _ = zhuin_result_text(r, u32::MAX);
            let _ = zhuin_commit(e, r, u32::MAX);
            zhuin_result_free(r);
            zhuin_session_free(s);
            zhuin_close(e);
        }
    }

    #[test]
    fn ffi_toneless_option_works() {
        unsafe {
            let dir = model_dir();
            let e = zhuin_open(dir.as_ptr(), std::ptr::null());
            assert!(!e.is_null());
            let s = zhuin_session_new(e);
            assert!(!s.is_null());
            assert_eq!(zhuin_session_set_option(s, c"toneless".as_ptr(), 1), 1);
            assert_eq!(zhuin_session_would_handle(s, 'm' as u32, 1), 1);
            for c in "sucl".bytes() {
                assert_eq!(zhuin_session_key(s, c as u32, 0), 1);
            }
            let pre = CStr::from_ptr(zhuin_session_preedit(s)).to_str().unwrap();
            assert!(!pre.is_ascii(), "expected Chinese preedit in toneless mode, got {pre:?}");
            zhuin_session_free(s);
            zhuin_close(e);
        }
    }

    #[test]
    fn all_named_options_and_xray_reconvert_roundtrip() {
        unsafe {
            let dir = model_dir();
            let e = zhuin_open(dir.as_ptr(), std::ptr::null());
            assert!(!e.is_null());
            let s = zhuin_session_new(e);
            assert!(!s.is_null());

            let known = [
                c"auto_pair",
                c"select_to_word",
                c"simplified",
                c"tai",
                c"numbers",
                c"numbers_first",
                c"alnum_first",
                c"assoc",
                c"emoji",
                c"emoji_unnumbered",
                c"mixed_english",
                c"half_width_full_punct",
                c"toneless",
                c"rerank",
                c"typo_adjacent",
                c"fuzzy_en_eng",
                c"fuzzy_zh_z",
                c"fuzzy_ch_c",
                c"fuzzy_sh_s",
            ];
            for opt in known {
                assert_eq!(zhuin_session_set_option(s, opt.as_ptr(), 1), 1, "option {opt:?} should be known");
                assert_eq!(zhuin_session_set_option(s, opt.as_ptr(), 0), 1);
            }
            assert_eq!(zhuin_session_set_option(s, c"nonexistent_option".as_ptr(), 1), 0);

            // Restore defaults needed for ASCII rescue reconversion + X-Ray inspection
            zhuin_session_set_option(s, c"mixed_english".as_ptr(), 1);
            zhuin_session_set_option(s, c"tai".as_ptr(), 1);
            zhuin_session_set_context(s, c"我們".as_ptr());
            assert_eq!(zhuin_session_reconvert(s, c"su3cl3".as_ptr()), 1);
            assert_eq!(CStr::from_ptr(zhuin_session_preedit(s)).to_str().unwrap(), "你好");
            let x = CStr::from_ptr(zhuin_session_xray_json(s)).to_str().unwrap();
            assert!(x.contains("\"preedit\":\"你好\"") && x.contains("忘切英文救回"), "unexpected xray json: {x}");

            // Esc cancels ASCII rescue and restores the original ASCII string
            assert_eq!(zhuin_session_key(s, ZHUIN_KEY_ESC, 0), 1);
            assert_eq!(CStr::from_ptr(zhuin_session_commit(s)).to_str().unwrap(), "su3cl3");

            zhuin_session_clear_history(s);
            zhuin_session_free(s);
            zhuin_close(e);
        }
    }

    #[test]
    fn concurrent_persistence_does_not_corrupt_tsv() {
        let dir = model_dir();
        let work = std::env::temp_dir().join(format!("zhuin-ffi-conc-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&work);
        std::fs::create_dir_all(&work).unwrap();
        let user = work.join("user.tsv");
        let user_s = user.to_str().unwrap().to_string();
        let dir_s = dir.into_string().unwrap();

        let mut handles = Vec::new();
        for t in 0..4 {
            let d = dir_s.clone();
            let u = user_s.clone();
            handles.push(std::thread::spawn(move || unsafe {
                let dc = CString::new(d).unwrap();
                let uc = CString::new(u).unwrap();
                let e = zhuin_open(dc.as_ptr(), uc.as_ptr());
                assert!(!e.is_null());
                let s = zhuin_session_new(e);
                for i in 0..30 {
                    for c in (if (t + i) % 2 == 0 { "su3cl3" } else { "94w96" }).bytes() {
                        zhuin_session_key(s, c as u32, 0);
                    }
                    zhuin_session_key(s, ZHUIN_KEY_ENTER, 0);
                    let _ = zhuin_session_commit(s);
                    if i % 10 == 0 {
                        zhuin_reload_learning(e);
                    }
                }
                zhuin_session_free(s);
                zhuin_close(e);
            }));
        }
        for h in handles {
            h.join().unwrap();
        }
        let content = std::fs::read_to_string(&user).unwrap();
        assert!(!content.is_empty());
        for line in content.lines() {
            let cols = line.split('\t').count();
            assert!(cols >= 2, "corrupted TSV line in user.tsv: {line:?}");
        }
        let _ = std::fs::remove_dir_all(&work);
    }

}
