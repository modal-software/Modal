// calls.c: what a call inside a loop costs under four conventions. The programs are the ones of
// calls.modal, nest.modal and fib.modal; the convention is chosen when this file is compiled:
//   ARGS_MEMORY   the arguments go through a frame in memory (what modal3 does today)
//   otherwise     the arguments go in registers
// and whether a value stays in a register across the call is chosen by calls.sh with gcc's flags.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CALL __attribute__((noinline, noclone))
typedef uint64_t u64;

#ifdef ARGS_MEMORY
#define PARAMS u64 *p
#define GO(f, a, b) (p[0] = (a), p[1] = (b), f(p))
#define A p[0]
#define B p[1]
static u64 frames[1 << 16];
#else
#define PARAMS u64 a_, u64 b_
#define GO(f, a, b) f((a), (b))
#define A a_
#define B b_
#endif

static CALL u64 mix(PARAMS) {
    u64 a = A, b = B;
    if (a > b) return a - b;
    return b * 3 + a;
}

static CALL u64 step(PARAMS) {
    u64 x = A, m = B;
    if (x > m) return x / 2 + 1;
    return x * 3 + m;
}

static CALL u64 fib(PARAMS) {
    u64 n = A;
#ifdef ARGS_MEMORY
    p += 4;
#endif
    if (n < 2) return n;
    u64 x = GO(fib, n - 1, 0);
    return x + GO(fib, n - 2, 0);
}

static CALL u64 work(u64 n, u64 k, u64 q, u64 r) {
#ifdef ARGS_MEMORY
    u64 *p = frames;
#endif
    u64 t = 0, u = k, v = q;
    for (u64 i = 1; i <= n; i++) {
        t = t + GO(mix, u, v) + r;
        u = u + k;
        v = v + q + t / 8;
    }
    return t + u + v;
}

static CALL u64 row(u64 n, u64 a, u64 b, u64 c, u64 d) {
#ifdef ARGS_MEMORY
    u64 *p = frames;
#endif
    u64 s = a;
    for (u64 i = 1; i <= n; i++) {
        s = s + GO(step, i + a, b) * c + d;
        s = s + GO(step, s, c) + i * b;
    }
    return s;
}

int main(int argc, char **argv) {
    u64 seed = strtoull(argv[2], 0, 10);
    if (argc < 3) return 2;
#ifdef ARGS_MEMORY
    u64 *p = frames;
#endif
    if (!strcmp(argv[1], "calls")) printf("%lu\n", work(seed, 7, 11, 16));
    if (!strcmp(argv[1], "nest")) printf("%lu\n", row(seed, 3, 5, 7, 11));
    if (!strcmp(argv[1], "fib")) printf("%lu\n", GO(fib, seed, 0));
}
