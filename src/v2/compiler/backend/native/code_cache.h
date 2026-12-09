// code_cache.h (v2): machine code kept between runs, one blob per function (study §6, F2).
//
// A store of blobs by key. It knows nothing of what a blob holds: the native backend makes the
// key from the function's final MIR and the blob from what emitting it left behind (emit.c).
#ifndef MODAL_V2_CODE_CACHE_H
#define MODAL_V2_CODE_CACHE_H

#include <stddef.h>
#include <stdint.h>

// Reads the program's file, if any. Only with opt.code_cache.
void code_cache_open(const char *entry);
// The blob under `key`, or NULL. Marks it used: it is written back.
const uint8_t *code_cache_get(uint64_t key, size_t *len);
// Keeps a copy of a blob made in this run.
void code_cache_put(uint64_t key, const void *blob, size_t len);
// Writes back what this run used or made (blobs of functions it did not meet go), if that is not
// what was read.
void code_cache_save(void);
// For --stats: blobs found and not found by code_cache_get.
void code_cache_counts(uint32_t *hits, uint32_t *misses);

#endif // MODAL_V2_CODE_CACHE_H
