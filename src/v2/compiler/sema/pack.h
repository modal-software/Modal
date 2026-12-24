// pack.h (v2): what the cache writes, with what is said again left out.
#ifndef V2_PACK_H
#define V2_PACK_H
#include <stddef.h>
#include <stdint.h>

// The most bytes pack_bytes writes for n.
size_t pack_bound(size_t n);
// Packs the n bytes of `in` into `out` (room: pack_bound(n)); how many it wrote.
size_t pack_bytes(const uint8_t *in, size_t n, uint8_t *out);
// Gives back the `len` bytes packed in the n bytes of `in`. 0: they are not exactly that many.
int unpack_bytes(const uint8_t *in, size_t n, uint8_t *out, size_t len);

#endif
