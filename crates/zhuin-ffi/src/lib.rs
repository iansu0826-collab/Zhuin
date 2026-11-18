//! C ABI over `zhuin-core`. See `shell/include/zhuin.h` for the contract.
//!
//! All functions are panic-safe (panics are caught and reported as
//! NULL / 0) and take/return UTF-8, NUL-terminated strings.

use std::ffi::{c_char, CStr, CString};
use std::fs::OpenOptions;
use std::io::{BufReader, Write};
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::path::PathBuf;

use zhuin_core::bopomofo::parse_stream;
use zhuin_core::keyboard::{keys_to_bopomofo, keys_to_syllables};
use zhuin_core::{load_model, Candidate, Engine};

pub struct ZhuinEngine {
    engine: Engine,
    user_file: Option<PathBuf>,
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
            if let Ok(f) = std::fs::File::open(p) {
                let _ = engine.load_user(BufReader::new(f));
            }
        }
        Box::into_raw(Box::new(ZhuinEngine { engine, user_file }))
    })
}

/// # Safety
/// `e` must come from `zhuin_open` and not be used afterwards.
#[no_mangle]
pub unsafe extern "C" fn zhuin_close(e: *mut ZhuinEngine) {
    if !e.is_null() {
        drop(Box::from_raw(e));
    }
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
    r.as_ref().map_or(0, |r| r.cands.len() as u32)
}

/// Candidate `i` as UTF-8; valid until `zhuin_result_free`. NULL if out of range.
///
/// # Safety
/// `r` must be NULL or from `zhuin_convert`.
#[no_mangle]
pub unsafe extern "C" fn zhuin_result_text(r: *const ZhuinResult, i: u32) -> *const c_char {
    r.as_ref()
        .and_then(|r| r.texts.get(i as usize))
        .map_or(std::ptr::null(), |s| s.as_ptr())
}

/// # Safety
/// `r` must be NULL or from `zhuin_convert`, and not used afterwards.
#[no_mangle]
pub unsafe extern "C" fn zhuin_result_free(r: *mut ZhuinResult) {
    if !r.is_null() {
        drop(Box::from_raw(r));
    }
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
        let lines = e.engine.take_unsaved_user_lines();
        if let (Some(p), false) = (&e.user_file, lines.is_empty()) {
            if let Some(dir) = p.parent() {
                let _ = std::fs::create_dir_all(dir);
            }
            if let Ok(mut f) = OpenOptions::new().create(true).append(true).open(p) {
                let _ = f.write_all(lines.as_bytes());
            }
        }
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

/// ABI version; bumped on incompatible changes.
#[no_mangle]
pub extern "C" fn zhuin_abi_version() -> u32 {
    1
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
        let dir = std::env::temp_dir().join(format!("zhuin-ffi-test-{}", std::process::id()));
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
}
