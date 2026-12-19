// EXP-13, GCC path: the same selector as settle.modal.in, in C with a table of function
// addresses made read-only by mprotect. The program is written ijk and settles into ikj.
//   cc -O3 -o settle_c settle.c && ./settle_c MODE CLASS      MODE 0 selector, 1 ijk, 2 ikj
//   CLASS 0 = power of 2 of n, 2 = n.   Lines: n version cpu-ns checksum (as the Modal one).
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>

typedef void (*mm_fn)(const uint64_t *, const uint64_t *, uint64_t *, uint64_t);

static void ijk(const uint64_t *a, const uint64_t *b, uint64_t *c, uint64_t n)
{
    for (uint64_t i = 0; i < n; i++)
        for (uint64_t j = 0; j < n; j++)
        {
            uint64_t s = 0;
            for (uint64_t k = 0; k < n; k++)
                s += a[i * n + k] * b[k * n + j];
            c[i * n + j] = s;
        }
}

static void ikj(const uint64_t *a, const uint64_t *b, uint64_t *c, uint64_t n)
{
    for (uint64_t i = 0; i < n; i++)
    {
        for (uint64_t j = 0; j < n; j++)
            c[i * n + j] = 0;
        for (uint64_t k = 0; k < n; k++)
        {
            uint64_t x = a[i * n + k];
            for (uint64_t j = 0; j < n; j++)
                c[i * n + j] += x * b[k * n + j];
        }
    }
}

static uint64_t now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

int main(int argc, char **argv)
{
    int mode = argc > 1 ? atoi(argv[1]) : 0, kind = argc > 2 ? atoi(argv[2]) : 0;
    static const uint64_t sizes[] = {256, 384, 448, 496, 500, 504, 508, 512, 516, 520, 528, 576, 640, 768};
    mm_fn versions[2] = {ijk, ikj};
    // one page per class holds the chosen function's address; made read-only when it settles
    char *tbl = mmap(NULL, 1024 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint64_t calls[1024] = {0}, first[1024] = {0};
    for (unsigned ix = 0; ix < sizeof sizes / sizeof *sizes; ix++)
    {
        uint64_t n = sizes[ix], nn = n * n;
        uint64_t *a = malloc(nn * 8), *b = malloc(nn * 8), *c = malloc(nn * 8);
        for (uint64_t i = 0; i < nn; i++)
            a[i] = i % 7 + 1, b[i] = i % 5 + 1, c[i] = 1;
        unsigned cl = kind ? (unsigned)n : 63 - (unsigned)__builtin_clzll(n);
        mm_fn *slot = (mm_fn *)(tbl + (size_t)cl * 4096);
        int v = 0, explore = 0;
        mm_fn f;
        if (mode == 1) f = ijk;
        else if (mode == 2) f = ikj, v = 1;
        else if (*slot) f = *slot, v = *slot == ikj;
        else explore = 1, v = (int)(calls[cl] & 1), f = versions[v];
        uint64_t t0 = now();
        f(a, b, c, n);
        uint64_t dt = now() - t0;
        if (explore)
        {
            uint64_t per = dt * 1000000 / (n * n * n);
            if (++calls[cl] == 1) first[cl] = per;
            else
            {
                *slot = per < first[cl] ? versions[1] : versions[0];
                mprotect(slot, 4096, PROT_READ);
            }
        }
        uint64_t sum = 0;
        for (uint64_t i = 0; i < nn; i++) sum += c[i];
        printf("%llu %d %llu %llu\n", (unsigned long long)n, v, (unsigned long long)dt, (unsigned long long)sum);
        free(a); free(b); free(c);
    }
    return 0;
}
