// out.c (v3): see out.h.
#include "v3/base/out.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>

#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif

// The text is written into address space reserved at once, so it never moves; past the first 2 MB
// the kernel gives it in huge pages (a 28 MB program: 7,000 page faults less).
#define OUT_RESERVE ((size_t)8 << 30)
#define OUT_HEAD ((size_t)2 << 20)

void out_grow(Out *o, size_t more)
{
    (void)more;
    if (o->cap) // (a name longer than the buffer its caller gave, or 8 GB of text)
    {
        fprintf(stderr, "modal: more output than its %zu bytes\n", o->cap);
        abort();
    }
    char *p = mmap(NULL, OUT_RESERVE + OUT_HEAD, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED)
    {
        fprintf(stderr, "modal: cannot reserve %zu bytes of address space\n", OUT_RESERVE);
        exit(70);
    }
    o->map = p;
    o->data = (char *)(((uintptr_t)p + OUT_HEAD - 1) & ~(uintptr_t)(OUT_HEAD - 1));
    o->cap = OUT_RESERVE;
#ifdef MADV_NOHUGEPAGE
    madvise(o->data, OUT_HEAD, MADV_NOHUGEPAGE);
#endif
}

void out_free(Out *o)
{
    if (o->map)
    {
        munmap(o->map, OUT_RESERVE + OUT_HEAD);
    }
    *o = (Out){0};
}

static void put_uint(Out *o, uint64_t n, int neg)
{
    static const char two[] = "00010203040506070809101112131415161718192021222324252627282930313233343536373839"
                              "40414243444546474849505152535455565758596061626364656667686970717273747576777879"
                              "8081828384858687888990919293949596979899";
    char b[24];
    int i = 24;
    for (; n >= 100; n /= 100)
    {
        i -= 2;
        memcpy(b + i, two + n % 100 * 2, 2);
    }
    if (n >= 10)
    {
        i -= 2;
        memcpy(b + i, two + n * 2, 2);
    }
    else
    {
        b[--i] = (char)('0' + n);
    }
    if (neg)
    {
        b[--i] = '-';
    }
    out_bytes(o, b + i, (size_t)(24 - i));
}

static void put_fmt(Out *o, const char *f, va_list ap)
{
    for (;;)
    {
        const char *s = f;
        while (*f && *f != '%')
        {
            f++;
        }
        out_bytes(o, s, (size_t)(f - s));
        if (!*f)
        {
            return;
        }
        f++;
        int wide = 0;
        while (*f == 'l')
        {
            wide = 1;
            f++;
        }
        switch (*f++)
        {
        case 's':
            out_str(o, va_arg(ap, const char *));
            continue;
        case 'c':
            out_ch(o, (char)va_arg(ap, int));
            continue;
        case 'u':
            put_uint(o, wide ? va_arg(ap, unsigned long long) : va_arg(ap, unsigned), 0);
            continue;
        case 'd':
        {
            int64_t n = wide ? va_arg(ap, long long) : va_arg(ap, int);
            put_uint(o, n < 0 ? 0 - (uint64_t)n : (uint64_t)n, n < 0);
            continue;
        }
        case 'x':
        {
            uint64_t n = wide ? va_arg(ap, unsigned long long) : va_arg(ap, unsigned);
            int digits = n ? (67 - __builtin_clzll(n)) / 4 : 1;
            char *p = out_room(o, 16);
            for (int i = digits; i-- > 0; n >>= 4)
            {
                p[i] = "0123456789abcdef"[n & 15];
            }
            o->len += (size_t)digits;
            continue;
        }
        case '%':
            out_ch(o, '%');
            continue;
        case '0':
            if (f[0] == '3' && f[1] == 'o')
            {
                unsigned n = va_arg(ap, unsigned);
                char b[3] = {(char)('0' + (n >> 6 & 7)), (char)('0' + (n >> 3 & 7)), (char)('0' + (n & 7))};
                out_bytes(o, b, 3);
                f += 2;
                continue;
            }
            abort();
        default:
            abort();
        }
    }
}

void out_fmt(Out *o, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    put_fmt(o, fmt, ap);
    va_end(ap);
}

size_t fmt_text(char *buf, size_t n, const char *fmt, ...)
{
    Out o = {buf, 0, n, NULL}; // (the byte that is always left is the 0's)
    va_list ap;
    va_start(ap, fmt);
    put_fmt(&o, fmt, ap);
    va_end(ap);
    buf[o.len] = 0;
    return o.len;
}
