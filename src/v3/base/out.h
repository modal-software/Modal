// out.h (v3): text written to memory. The emission writes millions of short pieces: each worker has
// an Out of its own, so nothing is locked, and the formats are the few the emission uses.
#ifndef MODAL_V3_OUT_H
#define MODAL_V3_OUT_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct
{
    char *data;
    size_t len, cap;
    char *map; // what to give back (NULL: the memory is the caller's)
} Out;

void out_grow(Out *o, size_t more);
void out_free(Out *o);

// At least n bytes at the end, to be written. One more is always left, so that there is memory even
// to write nothing to: the first write asks for it, whatever its size.
static inline char *out_room(Out *o, size_t n)
{
    if (__builtin_expect(o->cap - o->len <= n, 0)) // the first write, or no room at all
    {
        out_grow(o, n);
    }
    return o->data + o->len;
}

static inline void out_bytes(Out *o, const char *s, size_t n)
{
    memcpy(out_room(o, n), s, n);
    o->len += n;
}

static inline void out_str(Out *o, const char *s)
{
    out_bytes(o, s, strlen(s));
}

static inline void out_ch(Out *o, char c)
{
    *out_room(o, 1) = c;
    o->len++;
}

// printf's %s %c %d %u %lld %llx %03o %% and no other: an unknown one stops the compiler (abort).
void out_fmt(Out *o, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
// The same into a buffer of n bytes, ended with a 0 (one it does not fit in stops the compiler).
size_t fmt_text(char *buf, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

#endif
