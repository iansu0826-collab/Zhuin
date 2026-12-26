//! Zero-dependency WebAssembly bindings for `zhuin-core` + `ZLM1` + X-Ray inspection.
//!
//! Designed to be compiled with plain:
//!   `cargo build --release --target wasm32-unknown-unknown -p zhuin-wasm`
//! and instantiated directly from any browser (including standalone offline `file://` HTML).

use std::cell::RefCell;
use std::slice;

use zhuin_core::rerank::Rerank;
use zhuin_core::session::json_esc;
use zhuin_core::zlm::{ZlmScorer, ZLM_DEFAULT_WEIGHT};
use zhuin_core::{load_model_bytes, Engine, Key, Session};

struct WasmState {
    engine: Option<Engine>,
    session: Session,
    last_json: Vec<u8>,
}

thread_local! {
    static STATE: RefCell<WasmState> = RefCell::new(WasmState {
        engine: None,
        session: Session::new(),
        last_json: Vec::new(),
    });
}

#[no_mangle]
pub extern "C" fn alloc(len: usize) -> *mut u8 {
    if len == 0 {
        return std::ptr::null_mut();
    }
    let mut buf = Vec::<u8>::with_capacity(len);
    let ptr = buf.as_mut_ptr();
    std::mem::forget(buf);
    ptr
}

/// Free a buffer previously returned by [`alloc`].
///
/// # Safety
/// `ptr` must be null or a pointer returned by [`alloc`] with the exact same `len` and not yet freed.
#[no_mangle]
pub unsafe extern "C" fn dealloc(ptr: *mut u8, len: usize) {
    if !ptr.is_null() {
        let _ = Vec::from_raw_parts(ptr, 0, len);
    }
}

/// Load the conversion model from a byte buffer in WASM linear memory.
///
/// # Safety
/// When `ptr` is non-null and `len > 0`, `ptr` must be valid for reads of `len` bytes.
#[no_mangle]
pub unsafe extern "C" fn init_model(ptr: *const u8, len: usize) -> i32 {
    if ptr.is_null() || len == 0 {
        return 0;
    }
    let bytes = slice::from_raw_parts(ptr, len).to_vec();
    match load_model_bytes(bytes) {
        Ok(mut eng) => {
            eng.use_rerank = true;
            eng.opts.typo = true;
            STATE.with(|s| {
                let mut st = s.borrow_mut();
                st.engine = Some(eng);
                st.session = Session::new();
            });
            1
        }
        Err(_) => 0,
    }
}

/// Load the `ZLM1` neural reranker and vocabulary from byte buffers in WASM linear memory.
///
/// # Safety
/// When non-null and non-empty, `zlm_ptr` and `vocab_ptr` must be valid for reads of `zlm_len`
/// and `vocab_len` bytes respectively.
#[no_mangle]
pub unsafe extern "C" fn init_zlm(
    zlm_ptr: *const u8,
    zlm_len: usize,
    vocab_ptr: *const u8,
    vocab_len: usize,
) -> i32 {
    if zlm_ptr.is_null() || zlm_len == 0 || vocab_ptr.is_null() || vocab_len == 0 {
        return 0;
    }
    let zlm_bytes = slice::from_raw_parts(zlm_ptr, zlm_len).to_vec();
    let Ok(vocab_str) = std::str::from_utf8(slice::from_raw_parts(vocab_ptr, vocab_len)) else {
        return 0;
    };
    match ZlmScorer::from_bytes(zlm_bytes, vocab_str) {
        Ok(scorer) => STATE.with(|s| {
            let mut st = s.borrow_mut();
            let Some(eng) = st.engine.as_mut() else { return 0 };
            let mut rr = Rerank::new(Box::new(scorer));
            rr.weight = ZLM_DEFAULT_WEIGHT;
            let _ = eng.rerank.set(rr);
            eng.use_rerank = true;
            1
        }),
        Err(_) => 0,
    }
}

/// Toggle a named boolean option on the active engine or session.
///
/// # Safety
/// When `name_ptr` is non-null, it must be valid for reads of `name_len` bytes.
#[no_mangle]
pub unsafe extern "C" fn set_option(name_ptr: *const u8, name_len: usize, on: i32) -> i32 {
    if name_ptr.is_null() {
        return 0;
    }
    let Ok(name) = std::str::from_utf8(slice::from_raw_parts(name_ptr, name_len)) else {
        return 0;
    };
    let on = on != 0;
    STATE.with(|s| {
        let mut st = s.borrow_mut();
        let Some(eng) = st.engine.as_mut() else { return 0 };
        match name {
            "rerank" => {
                eng.use_rerank = on;
                return 1;
            }
            "typo_adjacent" => {
                eng.opts.typo = on;
                return 1;
            }
            _ => {}
        }
        let mut o = st.session.options().clone();
        match name {
            "toneless" => o.toneless = on,
            "mixed_english" => o.mixed_english = on,
            "numbers" => o.numbers = on,
            "tai" => o.tai = on,
            "simplified" => o.simplified = on,
            "emoji" => o.emoji = on,
            "assoc" => o.assoc = on,
            _ => return 0,
        }
        st.session.set_options(o);
        1
    })
}

/// Set the preceding UTF-8 text context for neural reranking.
///
/// # Safety
/// When `ptr` is non-null and `len > 0`, `ptr` must be valid for reads of `len` bytes.
#[no_mangle]
pub unsafe extern "C" fn set_context(ptr: *const u8, len: usize) {
    let text = if ptr.is_null() || len == 0 {
        ""
    } else {
        std::str::from_utf8(slice::from_raw_parts(ptr, len)).unwrap_or("")
    };
    STATE.with(|s| {
        let mut st = s.borrow_mut();
        let WasmState { engine, session, .. } = &mut *st;
        if let Some(eng) = engine.as_ref() {
            session.set_context(eng, text);
        }
    });
}

#[no_mangle]
pub extern "C" fn reset() {
    STATE.with(|s| s.borrow_mut().session.reset());
}

#[no_mangle]
pub extern "C" fn clear_history() {
    STATE.with(|s| {
        let mut st = s.borrow_mut();
        st.session.reset();
        st.session.clear_history();
    });
}

fn decode_key(code: u32) -> Option<Key> {
    Some(match code {
        0x100 => Key::Enter,
        0x101 => Key::Esc,
        0x102 => Key::Backspace,
        0x103 => Key::Delete,
        0x104 => Key::Left,
        0x105 => Key::Right,
        0x106 => Key::Up,
        0x107 => Key::Down,
        0x108 => Key::Home,
        0x109 => Key::End,
        0x10A => Key::PageUp,
        0x10B => Key::PageDown,
        0x10C => Key::Tab,
        c => Key::Char(char::from_u32(c)?),
    })
}

#[no_mangle]
pub extern "C" fn handle_key(code: u32, shift: i32) -> i32 {
    let Some(key) = decode_key(code) else { return 0 };
    STATE.with(|s| {
        let mut st = s.borrow_mut();
        let WasmState { engine, session, .. } = &mut *st;
        let Some(eng) = engine.as_mut() else { return 0 };
        i32::from(session.handle_key(eng, key, shift != 0))
    })
}

/// Reconvert an already-committed UTF-8 phrase in the active session.
///
/// # Safety
/// When `ptr` is non-null and `len > 0`, `ptr` must be valid for reads of `len` bytes.
#[no_mangle]
pub unsafe extern "C" fn reconvert(ptr: *const u8, len: usize) -> i32 {
    if ptr.is_null() || len == 0 {
        return 0;
    }
    let Ok(text) = std::str::from_utf8(slice::from_raw_parts(ptr, len)) else {
        return 0;
    };
    STATE.with(|s| {
        let mut st = s.borrow_mut();
        let WasmState { engine, session, .. } = &mut *st;
        let Some(eng) = engine.as_mut() else { return 0 };
        i32::from(session.reconvert(eng, text))
    })
}

#[no_mangle]
pub extern "C" fn select_row(row: u32) -> i32 {
    STATE.with(|s| {
        let mut st = s.borrow_mut();
        let WasmState { engine, session, .. } = &mut *st;
        let Some(eng) = engine.as_mut() else { return 0 };
        i32::from(session.select_row(eng, row as usize))
    })
}

#[no_mangle]
pub extern "C" fn build_state_json() -> usize {
    STATE.with(|s| {
        let mut st = s.borrow_mut();
        let WasmState { engine, session, last_json } = &mut *st;
        let Some(eng) = engine.as_ref() else {
            *last_json = b"{}".to_vec();
            return last_json.len();
        };
        let commit = session.take_commit();
        let preedit = session.preedit().to_string();
        let cursor = session.cursor_utf16();
        let choosing = session.is_choosing();
        let title = session.title().to_string();
        let reading = session.reading();
        let page = session.page();
        let page_count = session.page_count();
        let sel = session.selected();
        let cands = session.page_candidates();
        let xray = session.inspect_xray_json(eng);

        let mut out = String::with_capacity(xray.len() + 512);
        out.push_str("{\"preedit\":");
        out.push_str(&json_esc(&preedit));
        out.push_str(",\"commit\":");
        out.push_str(&json_esc(&commit));
        out.push_str(&format!(
            ",\"cursor\":{cursor},\"composing\":{},\"choosing\":{},\"title\":{},\"reading\":{},\"page\":{page},\"page_count\":{page_count},\"selected\":{},\"candidates\":[",
            session.is_composing(),
            choosing,
            json_esc(&title),
            json_esc(&reading),
            sel as i32
        ));
        for (i, (lbl, txt)) in cands.iter().enumerate() {
            if i > 0 {
                out.push(',');
            }
            out.push_str("{\"label\":");
            let lbl_s = lbl.to_string();
            out.push_str(&json_esc(&lbl_s));
            out.push_str(",\"text\":");
            out.push_str(&json_esc(txt));
            out.push('}');
        }
        out.push_str("],\"xray\":");
        out.push_str(&xray);
        out.push('}');
        *last_json = out.into_bytes();
        last_json.len()
    })
}

#[no_mangle]
pub extern "C" fn state_json_ptr() -> *const u8 {
    STATE.with(|s| s.borrow().last_json.as_ptr())
}
