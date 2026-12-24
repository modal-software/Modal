// pack.c (v2): what the cache writes, with what is said again left out (study §5.8.10, R101).
//
// The products of a program are alike: the same file in every name, functions with the same first
// instructions, rows of small numbers in wide fields. Each is short, so they are packed together, not
// one by one. The bytes become a list of (bytes as they are, then a copy of some already given):
//
//   1 byte     how many as they are (high 4 bits), how many to copy less 4 (low 4 bits)
//              15 in either: bytes to add follow, up to the first that is not 255
//   the bytes as they are
//   2 bytes    how far back the copy starts: 1 to 65,535 (it may reach into itself)
//
// The last has no copy. One pass, and the copy taken is the last place with the same 4 bytes: on a
// cache this writes 2.5 to 20 times less, in less time than writing all of it took.
#include "v2/compiler/sema/pack.h"
#include <string.h>

#define SEEN_BITS 14
#define FAR 65535u
#define LEAST 4u // the shortest copy worth its 3 bytes

size_t pack_bound(size_t n)
{
    return n + n / 255 + 16;
}

static uint32_t word_at(const uint8_t *p)
{
    uint32_t w;
    memcpy(&w, p, 4);
    return w;
}

static uint8_t *put_rest(uint8_t *out, size_t n) // what a field of 4 bits could not say
{
    for (; n >= 255; n -= 255)
    {
        *out++ = 255;
    }
    *out++ = (uint8_t)n;
    return out;
}

// `n` bytes as they are, then the copy of `len` bytes from `back` before (len 0: none, the end).
static uint8_t *put_step(uint8_t *out, const uint8_t *from, size_t n, size_t back, size_t len)
{
    size_t more = len ? len - LEAST : 0;
    *out++ = (uint8_t)((n < 15 ? n : 15) << 4 | (more < 15 ? more : 15));
    out = n >= 15 ? put_rest(out, n - 15) : out;
    memcpy(out, from, n);
    out += n;
    if (len)
    {
        *out++ = (uint8_t)back;
        *out++ = (uint8_t)(back >> 8);
        out = more >= 15 ? put_rest(out, more - 15) : out;
    }
    return out;
}

size_t pack_bytes(const uint8_t *in, size_t n, uint8_t *out)
{
    static uint32_t seen[1u << SEEN_BITS]; // by 4 bytes: 1 + where they were last
    memset(seen, 0, sizeof(seen));
    uint8_t *start = out;
    size_t at = 0, from = 0; // (from: the first not written yet)
    while (at + 8 <= n && n <= UINT32_MAX)
    {
        uint32_t w = word_at(in + at), *slot = &seen[w * 2654435761u >> (32 - SEEN_BITS)];
        size_t was = *slot;
        *slot = (uint32_t)at + 1;
        if (!was-- || at - was > FAR || word_at(in + was) != w)
        {
            at += 1 + ((at - from) >> 6); // (bytes unlike any: look at fewer of them)
            continue;
        }
        size_t len = LEAST;
        while (at + len + 8 <= n)
        {
            uint64_t x, y;
            memcpy(&x, in + at + len, 8);
            memcpy(&y, in + was + len, 8);
            if (x != y)
            {
                break;
            }
            len += 8;
        }
        while (at + len < n && in[at + len] == in[was + len])
        {
            len++;
        }
        out = put_step(out, in + from, at - from, at - was, len);
        at += len;
        from = at;
    }
    return (size_t)(put_step(out, in + from, n - from, 0, 0) - start);
}

// A count: its 4 bits, and what follows when they are 15. 0 when the bytes end first.
static int take_count(const uint8_t *in, size_t n, size_t *at, size_t *count)
{
    uint8_t b = 255;
    while (*count >= 15 && b == 255)
    {
        if (*at == n)
        {
            return 0;
        }
        b = in[(*at)++];
        *count += b;
    }
    return 1;
}

int unpack_bytes(const uint8_t *in, size_t n, uint8_t *out, size_t len)
{
    size_t at = 0, to = 0;
    while (at < n)
    {
        size_t plain = in[at] >> 4, copy = in[at] & 15;
        at++;
        if (!take_count(in, n, &at, &plain) || plain > n - at || plain > len - to)
        {
            return 0;
        }
        memcpy(out + to, in + at, plain);
        at += plain;
        to += plain;
        if (at == n)
        {
            break; // the last
        }
        if (n - at < 2)
        {
            return 0;
        }
        size_t back = in[at] | (size_t)in[at + 1] << 8;
        at += 2;
        if (!take_count(in, n, &at, &copy) || !back || back > to || copy + LEAST > len - to)
        {
            return 0;
        }
        copy += LEAST;
        const uint8_t *from = out + to - back;
        if (back >= 8 && len - to >= copy + 8)
        {
            for (size_t k = 0; k < copy; k += 8) // (up to 7 bytes past the end: the next step's)
            {
                memcpy(out + to + k, from + k, 8);
            }
        }
        else
        {
            for (size_t k = 0; k < copy; k++)
            {
                out[to + k] = from[k];
            }
        }
        to += copy;
    }
    return to == len;
}
