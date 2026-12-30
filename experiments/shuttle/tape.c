// tape.c: one line of 16 bytes, or one array for each of its fields? The two readings that a tape has, over tapes of the size of a function.
// gcc -O2 -std=gnu2x experiments/shuttle/tape.c -o tape && ./tape
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
typedef uint8_t u8; typedef uint32_t u32; typedef uint64_t u64;
typedef struct { u8 op, ty, cc, imm; u32 a; u64 b; } Line;
enum { FUNCTIONS = 20000, TIMES = 25 };
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }
static u32 seed = 1; static u32 rnd(u32 n) { seed = seed * 1664525 + 1013904223; return (seed >> 8) % n; }

// Writing: each line is first looked for among the 12 before it. Reading back: who is not asked for is not written, who is asks for its operands.
#define WORK(OP, TY, A, B, IMM, PUT) \
    u32 n = 0, live = 0; \
    for (u32 i = 0; i < size; i++) { \
        Line x = in[i]; u32 k = n, lo = n > 12 ? n - 12 : 0; int found = 0; \
        while (k-- > lo) if (OP(k) == x.op && A(k) == x.a && B(k) == x.b && TY(k) == x.ty) { found = 1; break; } \
        if (!found) { PUT; n++; } \
    } \
    for (u32 i = 0; i < n; i++) asked[i] = 0; \
    for (u32 i = n; i--;) { if (!asked[i] && OP(i) < 12) continue; live += TY(i); asked[A(i) % (i + 1)] = 1; if (!IMM(i)) asked[(u32)B(i) % (i + 1)] = 1; } \
    return live;

static Line together[1024]; static u8 ops[1024], tys[1024], imms[1024], ccs[1024], asked[1024]; static u32 as[1024]; static u64 bs[1024];
__attribute__((noinline)) static u32 lines(const Line *in, u32 size)
{
#define OP(i) together[i].op
#define TY(i) together[i].ty
#define A(i) together[i].a
#define B(i) together[i].b
#define IMM(i) together[i].imm
    WORK(OP, TY, A, B, IMM, together[n] = x)
}
__attribute__((noinline)) static u32 fields(const Line *in, u32 size)
{
#define FOP(i) ops[i]
#define FTY(i) tys[i]
#define FA(i) as[i]
#define FB(i) bs[i]
#define FIMM(i) imms[i]
    WORK(FOP, FTY, FA, FB, FIMM, (ops[n] = x.op, tys[n] = x.ty, ccs[n] = x.cc, imms[n] = x.imm, as[n] = x.a, bs[n] = x.b))
}
int main(void)
{
    u32 sizes[] = {8, 32, 100, 400, 1000};
    printf("lines of a function   16 bytes together   one array a field   ns a line\n");
    for (u32 s = 0; s < sizeof sizes / sizeof *sizes; s++) {
        u32 size = sizes[s], many = FUNCTIONS * 8 / size + 1; Line *in = malloc((size_t)many * size * sizeof *in); double best[2] = {1e9, 1e9}; u32 sum[2] = {0, 0};
        for (u32 i = 0; i < many * size; i++) { u32 at = i % size; in[i] = (Line){.op = (u8)rnd(16), .ty = (u8)rnd(4), .imm = (u8)rnd(2), .a = at ? at - 1 - rnd(at < 8 ? at : 8) : 0, .b = at ? at - 1 - rnd(at < 8 ? at : 8) : 0}; }
        for (int t = 0; t < TIMES; t++) for (int k = 0; k < 2; k++) {
            double t0 = now(); sum[k] = 0; for (u32 f = 0; f < many; f++) sum[k] += (k ? fields : lines)(in + f * size, size);
            double d = (now() - t0) * 1e6 / (many * size); if (d < best[k]) best[k] = d;
        }
        if (sum[0] != sum[1]) { printf("the two do not agree\n"); return 1; }
        printf("%19u %19.2f %19.2f   %+.0f%%\n", size, best[0], best[1], (best[1] / best[0] - 1) * 100); free(in);
    }
    return 0;
}
