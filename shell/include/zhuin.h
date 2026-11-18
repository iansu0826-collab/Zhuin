/* C ABI of zhuin_ffi.dll (crate `zhuin-ffi`). All strings are UTF-8, NUL-terminated.
 * Every function is safe to call with NULL arguments (it then fails gracefully). */
#ifndef ZHUIN_H
#define ZHUIN_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct ZhuinEngine ZhuinEngine;
typedef struct ZhuinResult ZhuinResult;

#define ZHUIN_ABI_VERSION 1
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

#ifdef __cplusplus
}
#endif
#endif
