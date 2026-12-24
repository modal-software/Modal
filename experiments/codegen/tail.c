// tail.c: how fast is each way to run the same MIR (src/v3/defs/mir.def), on two loops with no call.
//   switch      interp.c, as it is: one loop, one switch
//   tail        each instruction is a function made of its line in mir.def, that ends in a jump to the
//               next one's (musttail, preserve_none): no memory that is written and then run
//   stencils    stencil.c: the bytes of each instruction, one after the other
//   registers   x64.c: the code --run makes
//   C           the same loop, by the C compiler, for the scale
#include "v3/mir/mir.h"
#include "v3/mir/x64.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#define I(op, d, a, b, k) ((MirInst){MIR_##op, d, a, b, k})
#define NONE_ __attribute__((preserve_none))
typedef NONE_ void (*Step)(const MirInst *i, int64_t *r, const MirInst *code, const void *const *table);
#define NEXT(n) do { const MirInst *to = (n); __attribute__((musttail)) return ((Step)(uintptr_t)table[to->op])(to, r, code, table); } while (0)
#define A (r[i->a])
#define B (r[i->b])
#define K (i->k)
#define T_VAL(...) r[i->d] = (__VA_ARGS__); NEXT(i + 1);
#define T_EFF(...) __VA_ARGS__; NEXT(i + 1);
#define T_CTL(...) if (__VA_ARGS__) NEXT(code + i->k); NEXT(i + 1);
#define T_FN(name, kind, ...) static NONE_ void t_##name(const MirInst *i, int64_t *r, const MirInst *code, const void *const *table) { T_##kind(__VA_ARGS__) }
#define T_NONE(...) T_FN(__VA_ARGS__)
#define T_MEMR(...) T_FN(__VA_ARGS__)
#define T_MEMW(...) T_FN(__VA_ARGS__)
#define T_CTRL(...) T_FN(__VA_ARGS__)
#define T_NONE_RT(...)
#define T_MEMW_RT(...)
#define T_CTRL_RT(...)
#define MIR_INST(name, kind, d, a, b, k, fx, fold, ...) T_##fx(name, kind, __VA_ARGS__)
#include "v3/defs/mir.def"
#undef MIR_INST
#undef A
#undef B
#undef K
static NONE_ void t_end(const MirInst *i, int64_t *r, const MirInst *code, const void *const *table) { (void)i, (void)r, (void)code, (void)table; }
static const void *const steps[MIR__COUNT + 1] = {
#define P_NONE(n) [MIR_##n] = (const void *)t_##n,
#define P_MEMR(n) P_NONE(n)
#define P_MEMW(n) P_NONE(n)
#define P_CTRL(n) P_NONE(n)
#define P_NONE_RT(n)
#define P_MEMW_RT(n)
#define P_CTRL_RT(n)
#define MIR_INST(name, kind, d, a, b, k, fx, fold, ...) P_##fx(name)
#include "v3/defs/mir.def"
#undef MIR_INST
    [MIR__COUNT] = (const void *)t_end};
static __attribute__((noinline)) int64_t tail(const MirInst *code, int64_t *r) { ((Step)(uintptr_t)steps[code->op])(code, r, code, steps); return r[0]; }

// r1: how many starts. The longest way to 1 among them.
static MirInst collatz[] = {
    I(const, 0, 0, 0, 0), I(const, 2, 0, 0, 1),
    I(move, 3, 2, 0, 0), I(const, 4, 0, 0, 0),            // 2: n = i, c = 0
    I(const, 5, 0, 0, 1), I(eq, 6, 3, 5, 0), I(br_if, 0, 6, 0, 18), // 4: n == 1?
    I(const, 7, 0, 0, 2), I(divu, 8, 3, 7, 0), I(mul, 9, 8, 7, 0), I(ne, 10, 9, 3, 0), I(br_if, 0, 10, 0, 14),
    I(move, 3, 8, 0, 0), I(jump, 0, 0, 0, 16),
    I(const, 11, 0, 0, 3), I(mul, 3, 3, 11, 0),           // 14: n = n * 3 (+ 1 below, when it was odd)
    I(add, 3, 3, 10, 0), I(addi, 4, 4, 0, 1),             // 16
    I(br_ifz, 0, 6, 0, 22),                               // 18
    I(ltu, 12, 0, 4, 0), I(br_ifz, 0, 12, 0, 24), I(move, 0, 4, 0, 0), // 19
    I(br_ifz, 0, 6, 0, 4), I(jump, 0, 0, 0, 24),          // 22
    I(addi, 2, 2, 0, 1), I(ltu, 13, 2, 1, 0), I(br_if, 0, 13, 0, 2), // 24
    I(move, 0, 0, 0, 0), {.op = MIR__COUNT}};
// r1: the address of a u32 array, r2: how many, r3: how many times.
static MirInst sum[] = {
    I(const, 0, 0, 0, 0), I(const, 4, 0, 0, 0),
    I(const, 5, 0, 0, 0), I(const, 6, 0, 0, 4), I(mul, 7, 5, 6, 0), I(add, 8, 1, 7, 0), I(ld32u, 9, 8, 0, 0), I(add, 0, 0, 9, 0),
    I(addi, 5, 5, 0, 1), I(ltu, 10, 5, 2, 0), I(br_if, 0, 10, 0, 3),
    I(addi, 4, 4, 0, 1), I(ltu, 11, 4, 3, 0), I(br_if, 0, 11, 0, 2), {.op = MIR__COUNT}};
#ifndef OPT
#define OPT "O2"
#endif
static __attribute__((noinline)) uint64_t c_collatz(uint64_t m)
{
    uint64_t best = 0;
    for (uint64_t i = 1; i < m; i++) { uint64_t n = i, c = 0; while (n != 1) { uint64_t h = n / 2; if (h * 2 == n) n = h; else n = n * 3 + 1; c++; } if (best < c) best = c; }
    return best;
}
static __attribute__((noinline)) uint64_t c_sum(const uint32_t *a, uint64_t n, uint64_t t)
{
    uint64_t s = 0;
    for (uint64_t k = 0; k < t; k++) { for (uint64_t i = 0; i < n; i++) s += a[i]; __asm__("" : "+r"(s)); }
    return s;
}
static double now(void) { struct timespec t; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }
void cut_enter(void *code, int64_t *f, void *stack);
static int64_t regs[1 << 12];
static void row(const char *of, MirInst *code, uint32_t len, uint32_t nregs, uint32_t nargs, const int64_t *in, uint64_t want, int64_t (*c)(const int64_t *))
{
    MirFunc f = {.code = code, .len = len, .nregs = nregs, .nargs = nargs};
    double best[5] = {1e9, 1e9, 1e9, 1e9, 1e9};
    MirCode *st = mir_stencil_compile(&f);
    static X64 m; // (the code of --run)
    static void *help[MIR__COUNT];
    uint8_t *text = mmap(NULL, 1 << 16, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    char *stack = malloc(1 << 20);
    X64Program with = {.help = (void *)help, .limit = UINT64_MAX};
    int made = x64_make(&m, &with, &f, 0);
    if (made) { memcpy(text, m.code, m.len); mprotect(text, 1 << 16, PROT_READ | PROT_EXEC); }
    for (int k = 0; k < 5; k++)
        for (int way = 0; way < 5; way++)
        {
            if (way == 3 && !made) continue;
            memset(regs, 0, sizeof regs);
            memcpy(regs + 1, in, nargs * 8);
            double a = now();
            int64_t got = way == 0 ? mir_interp(&f, regs) : way == 1 ? tail(code, regs) : way == 2 ? mir_stencil_run(st, regs) : way == 3 ? (cut_enter(text, regs, stack + (1 << 20) - 64), regs[0]) : c(in);
            double d = now() - a;
            if ((uint64_t)got != want) { printf("%s, way %d: %lld and not %llu\n", of, way, (long long)got, (unsigned long long)want); exit(1); }
            best[way] = d < best[way] ? d : best[way];
        }
    printf("%-8s switch %7.1f  tail %7.1f  stencils %7.1f  registers %7.1f  C %7.1f ms\n", of, best[0], best[1], best[2], made ? best[3] : -1, best[4]);
}
static int64_t cc(const int64_t *in) { return (int64_t)c_collatz((uint64_t)in[0]); }
static int64_t cs(const int64_t *in) { return (int64_t)c_sum((const uint32_t *)(uintptr_t)in[0], (uint64_t)in[1], (uint64_t)in[2]); }
int main(void)
{
    int64_t a[] = {100000};
    row("collatz", collatz, sizeof collatz / sizeof *collatz - 1, 14, 1, a, c_collatz(100000), cc);
    uint32_t *x = malloc(400000);
    for (uint32_t i = 0; i < 100000; i++) x[i] = i * 7;
    int64_t b[] = {(int64_t)(uintptr_t)x, 100000, 200};
    row("array", sum, sizeof sum / sizeof *sum - 1, 12, 3, b, c_sum(x, 100000, 200), cs);
    return 0;
}
