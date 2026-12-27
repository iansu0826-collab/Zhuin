/* C ABI of zhuin_ffi.dll (crate `zhuin-ffi`). All strings are UTF-8, NUL-terminated.
 * Every function is safe to call with NULL arguments (it then fails gracefully).
 * Thread safety: callers MUST serialize all calls on a ZhuinEngine and every ZhuinSession bound
 * to it (session calls internally access `&mut ZhuinEngine`). */
#ifndef ZHUIN_H
#define ZHUIN_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct ZhuinEngine ZhuinEngine;
typedef struct ZhuinResult ZhuinResult;

#define ZHUIN_ABI_VERSION 14
uint32_t zhuin_abi_version(void);

/* Open <model_dir>/model.bin; user_file (optional, may be NULL) stores learned words.
 * Returns NULL on failure. Opening memory-maps the model (~0.25 s). */
ZhuinEngine* zhuin_open(const char* model_dir, const char* user_file);
void zhuin_close(ZhuinEngine*);

/* Convert Dachen-layout keystrokes (e.g. "su3cl3") into up to `nbest` candidate
 * sentences, best first. Returns NULL on error or empty input. Free with zhuin_result_free. */
ZhuinResult* zhuin_convert(ZhuinEngine*, const char* keys, uint32_t nbest);
uint32_t zhuin_result_count(const ZhuinResult*);
/* Valid until zhuin_result_free. NULL if i is out of range. */
const char* zhuin_result_text(const ZhuinResult*, uint32_t i);
void zhuin_result_free(ZhuinResult*);

/* The user accepted candidate i: learn from it and append to the user file. Returns 1 on success. */
int32_t zhuin_commit(ZhuinEngine*, const ZhuinResult*, uint32_t i);

/* 1 if the last syllable in `keys` has no tone key / space yet (still being typed). */
int32_t zhuin_keys_pending(const char* keys);

/* Learn from the user's choices (1, default) or not (0). Off also ignores what was learned before
 * (kept in user.tsv / picks.tsv and used again when turned back on). User words are unaffected. */
void zhuin_set_learning(ZhuinEngine*, int32_t on);

/* (Re)load <user dir>/user_words.tsv; lines already loaded are skipped.
 * Returns the number of words added, or -1 on error. */
int32_t zhuin_reload_user_words(ZhuinEngine*);

/* ---- Input session: the editing buffer behind the IME ------------------------------
 * The session owns the typed syllables, the cursor, per-word choices, the candidate
 * list and the text waiting to be committed. The engine must outlive the session. */
typedef struct ZhuinSession ZhuinSession;

enum {
  ZHUIN_KEY_ENTER = 0x100, ZHUIN_KEY_ESC, ZHUIN_KEY_BACKSPACE, ZHUIN_KEY_DELETE,
  ZHUIN_KEY_LEFT, ZHUIN_KEY_RIGHT, ZHUIN_KEY_UP, ZHUIN_KEY_DOWN,
  ZHUIN_KEY_HOME, ZHUIN_KEY_END, ZHUIN_KEY_PAGEUP, ZHUIN_KEY_PAGEDOWN, ZHUIN_KEY_TAB
};

ZhuinSession* zhuin_session_new(ZhuinEngine*);
void zhuin_session_free(ZhuinSession*);
/* select_keys e.g. "123456789" or "asdfghjkl" (<=10 keys); per_page is capped by their number. */
void zhuin_session_set_options(ZhuinSession*, const char* select_keys, uint32_t per_page,
                               int32_t commit_on_punct, int32_t chinese_punct);

/* Feed a key: a printable ASCII char as on a US keyboard WITHOUT Shift (letters lowercase,
 * ' ' for space), or a ZHUIN_KEY_*. Returns 1 if consumed. If 0, first insert any text from
 * zhuin_session_commit() and then let the application handle the key. */
int32_t zhuin_session_key(ZhuinSession*, uint32_t key, int32_t shift);
/* Would zhuin_session_key consume this key now? No side effects (use in key *tests*). */
int32_t zhuin_session_would_handle(ZhuinSession*, uint32_t key, int32_t shift);
/* Mixed Chinese/English (1, default): letters typed without tone keys that cannot be Bopomofo become English. */
void zhuin_session_set_mixed_english(ZhuinSession*, int32_t on);
/* Emoji related to the word at the cursor in the candidate list (1, default) or not (0). */
void zhuin_session_set_emoji(ZhuinSession*, int32_t on);
/* Full-width (1) or half-width (0, default) Chinese mode. In full-width mode every printable
 * character (Space, symbols, punctuation, Shift+letters, mixed English, numbers) is full-width. */
void zhuin_session_set_full_width(ZhuinSession*, int32_t on);
/* Ctrl(+Shift)+key: Chinese punctuation (ASUS/MS style). `key` = US-layout key without Shift
 * (',' '.' '\'' ';' '[' ']' and with shift '/' '1' '9' '0' '-' ';' '[' ']'). Returns 1 if consumed. */
int32_t zhuin_session_ctrl_key(ZhuinSession*, uint32_t key, int32_t shift);
int32_t zhuin_session_would_handle_ctrl(ZhuinSession*, uint32_t key, int32_t shift);
/* Title of the open list (symbol category, e.g. "括號 (2/8)"); "" for ordinary candidates. */
const char* zhuin_session_title(ZhuinSession*);
void zhuin_session_flush(ZhuinSession*);  /* commit the buffer (e.g. focus loss) */
void zhuin_session_reset(ZhuinSession*);  /* discard the buffer */

/* Text to insert; cleared by the call. "" if none. Valid until the next call. */
const char* zhuin_session_commit(ZhuinSession*);
/* With the text just taken: < 0 = caret that many UTF-16 units before its end (inside a bracket
 * pair); > 0 = a closing bracket: step over the same character after the caret instead of
 * inserting it; 0 = caret after the text. Cleared by the call. */
int32_t zhuin_session_caret_move(ZhuinSession*);
/* Selection while composing (Shift+arrows, option "select_to_word") in the preedit, UTF-16
 * units: 1 and start/end, or 0. */
int32_t zhuin_session_selection(ZhuinSession*, uint32_t* start, uint32_t* end);
/* The word at the cursor (the candidate list is open for it, or the cursor was moved onto it)
 * in the preedit, UTF-16 units: 1 and start/end, or 0. Optional: added after ABI 14. */
int32_t zhuin_session_cursor_word(ZhuinSession*, uint32_t* start, uint32_t* end);
/* A short message to show once ("已加入自訂詞彙：…"), "" if none; cleared by the call. */
const char* zhuin_session_notice(ZhuinSession*);
int32_t zhuin_session_composing(ZhuinSession*);
const char* zhuin_session_preedit(ZhuinSession*);  /* valid until the next key */
uint32_t zhuin_session_cursor(ZhuinSession*);      /* caret in the preedit, UTF-16 units */

int32_t zhuin_session_choosing(ZhuinSession*);     /* candidate list or symbol menu open? */
uint32_t zhuin_session_candidate_count(ZhuinSession*);  /* rows on this page */
const char* zhuin_session_candidate_text(ZhuinSession*, uint32_t i);
const char* zhuin_session_candidate_label(ZhuinSession*, uint32_t i);
/* Highlighted row within the page (UINT32_MAX when no row is highlighted, e.g. associated phrases). */
uint32_t zhuin_session_candidate_selected(ZhuinSession*);
/* Mouse click on row `row` of the current page. Returns 1 if a list was open; then read commit/preedit. */
int32_t zhuin_session_select_row(ZhuinSession*, uint32_t row);
uint32_t zhuin_session_page(ZhuinSession*);
uint32_t zhuin_session_page_count(ZhuinSession*);
/* Next (delta > 0) / previous (delta < 0) page of the open list (mouse wheel, page arrows). */
int32_t zhuin_session_turn_page(ZhuinSession*, int32_t delta);
/* Right-click on row `row`: show that candidate's actions in the list. Returns 1 if opened. */
int32_t zhuin_session_candidate_menu(ZhuinSession*, uint32_t row);
/* Text the user just chose to copy (UTF-8), or "". */
const char* zhuin_session_clipboard(ZhuinSession*);
/* Kind of candidate i: low byte 0 other, 1 word, 2 character, 3 emoji, 4 English, 5 number;
   flags 0x100 the user's own word, 0x200 picked before. */
uint32_t zhuin_session_candidate_info(ZhuinSession*, uint32_t i);
/* Bopomofo of the word whose candidates are listed, "" for other lists. */
const char* zhuin_session_reading(ZhuinSession*);
/* Columns of the expanded grid (0 = normal list); Tab or zhuin_session_toggle_grid switches. */
uint32_t zhuin_session_grid_cols(ZhuinSession*);
int32_t zhuin_session_toggle_grid(ZhuinSession*);
void zhuin_session_set_numbers(ZhuinSession*, int32_t on);
void zhuin_session_set_assoc(ZhuinSession*, int32_t on);
void zhuin_set_light_tone_lenient(ZhuinEngine*, int32_t on);
/* Forget what was learned in this process (picks: pick counts / single-character defaults;
   sentences: word sequences). The settings program deletes the files themselves. */
void zhuin_reset_learning(ZhuinEngine*, int32_t picks, int32_t sentences);
/* Re-read user.tsv, picks.tsv and last_choice.tsv (after a settings import). */
void zhuin_reload_learning(ZhuinEngine*);
/* Switch a session option by name: "auto_pair" (brackets closed automatically, default 1),
   "simplified" (Simplified Chinese output, default 0), "tai" (台 for 臺, default 1), "rerank" (neural
   reranking of the preedit, default 0; the model loads in the background), "half_width_full_punct"
   (keep Ctrl Chinese punctuation full-width in half-width mode, default 1), "numbers", "numbers_first", "alnum_first", "assoc", "emoji",
   "mixed_english". Returns 1 if the name is known. */
int32_t zhuin_session_set_option(ZhuinSession*, const char* name, int32_t on);
/* Re-read quick_text.tsv (lines `code<TAB>text`; typing the code as English offers the text). */
void zhuin_session_reload_quick_text(ZhuinSession*);
/* The text before the cursor (UTF-8): the next words are converted as its continuation. */
void zhuin_session_set_context(ZhuinSession*, const char* text_before);
/* Reconversion: put committed text (the selection, UTF-8) back into the composition; returns 1
   if it did, then replace the selection with the preedit. Options "fuzzy_en_eng", "fuzzy_zh_z",
   "fuzzy_ch_c", "fuzzy_sh_s" of zhuin_session_set_option switch fuzzy sounds, "typo_adjacent"
   adjacent-key typos (a symbol typed with the key next to it: ㄎㄧˇ finds 你). */
int32_t zhuin_session_reconvert(ZhuinSession*, const char* text);
/* Clear the session's rolling document history and LM context (e.g., on password fields). Optional. */
void zhuin_session_clear_history(ZhuinSession*);
/* On-demand X-Ray diagnostic JSON snapshot (UTF-8): n-gram vs ZLM1 top-5, flip flag, context,
 * latency_us, tags. Valid until the next call on the session. Optional. */
const char* zhuin_session_xray_json(ZhuinSession*);

#ifdef __cplusplus
}
#endif
#endif
