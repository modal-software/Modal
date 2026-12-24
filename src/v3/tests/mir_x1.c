// mir_x1.c (v3): the first experiment of docs/v3-resultados.md §6. Three small MIR programs,
// written by hand, run through every consumer of defs/mir.def; each must give the same result.
//   modal3-mirx1            the checks
//   modal3-mirx1 --bench    the measurements (best of 5)
#include "v3/mir/mir.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define I(op, d, a, b, k) ((MirInst){MIR_##op, d, a, b, k})

// The programs. Registers: r0 is the result; the arguments come first.

// sum: r0 = sum of the n values a[0..n) (n >= 1). Arguments: r1 = address of a[-1], r2 = n.
// The loop is a do-while: load, add, advance, count down, branch.
static MirInst sum_code[] = {
    I(const, 3, 0, 0, 8),  // 0: r3 = 8 (element size)
    I(const, 4, 0, 0, -1), // 1: r4 = -1
    I(const, 0, 0, 0, 0),  // 2: r0 = 0
    I(move, 6, 2, 0, 0),   // 3: r6 = n (the counter)
    I(load, 5, 1, 0, 8),   // 4: r5 = [r1 + 8]       <- loop
    I(add, 0, 0, 5, 0),    // 5: r0 += r5
    I(add, 1, 1, 3, 0),    // 6: r1 += 8
    I(add, 6, 6, 4, 0),    // 7: r6 -= 1
    I(br_if, 0, 6, 0, 4),  // 8: if r6 goto 4
};

// fold: only constants; the fold turns it into one `const` (24), the rest is dead.
static MirInst fold_code[] = {
    I(const, 1, 0, 0, 5), // r1 = 5
    I(const, 2, 0, 0, 7), // r2 = 7
    I(add, 3, 1, 2, 0),   // r3 = 12
    I(add, 0, 3, 3, 0),   // r0 = 24
    I(move, 4, 0, 0, 0),  // r4 = r0 (dead)
};

// branch: r0 = x if flag else x + 100. Arguments: r1 = flag, r2 = x.
static MirInst branch_code[] = {
    I(move, 0, 2, 0, 0),    // r0 = x
    I(br_if, 0, 1, 0, 4),   // if flag goto 4
    I(const, 3, 0, 0, 100), // r3 = 100
    I(add, 0, 0, 3, 0),     // r0 += r3
};

// deadbr: a branch that is never taken (its flag is the constant 0): the fold deletes it.
static MirInst deadbr_code[] = {
    I(const, 1, 0, 0, 0), // r1 = 0
    I(br_if, 0, 1, 0, 3), // if r1 goto 3 (never)
    I(const, 0, 0, 0, 1), // r0 = 1
    I(add, 0, 0, 0, 0),   // r0 += r0           <- the target
};

// sub: r0 = x - y, and a folded 10 - 3. Arguments: r1 = x, r2 = y. (Added after the other
// four: the line in mir.def is all that `sub` needed anywhere else.)
static MirInst sub_code[] = {
    I(sub, 0, 1, 2, 0),    // r0 = x - y
    I(const, 3, 0, 0, 10), // r3 = 10
    I(const, 4, 0, 0, 3),  // r4 = 3
    I(sub, 5, 3, 4, 0),    // r5 = 7
    I(add, 0, 0, 5, 0),    // r0 += 7
};

// store: write two words and read them back. Arguments: r1 = address of scratch, r2 = x.
// r0 = x + (x + 7) = 2x + 7. The stores must survive the dead-code pass (nobody reads them).
static MirInst store_code[] = {
    I(store, 0, 1, 2, 0), // [r1] = x
    I(const, 3, 0, 0, 7), // r3 = 7
    I(add, 4, 2, 3, 0),   // r4 = x + 7
    I(store, 0, 1, 4, 8), // [r1 + 8] = r4
    I(load, 5, 1, 0, 0),  // r5 = [r1]
    I(load, 6, 1, 0, 8),  // r6 = [r1 + 8]
    I(add, 0, 5, 6, 0),   // r0 = r5 + r6
};

// neg: negative offsets. Arguments: r1 = address of scratch + 16, r2 = x. r0 = x + (-5) + x.
static MirInst neg_code[] = {
    I(const, 3, 0, 0, -5),  // r3 = -5
    I(store, 0, 1, 2, -16), // [r1 - 16] = x
    I(store, 0, 1, 3, -8),  // [r1 - 8] = -5
    I(load, 4, 1, 0, -16),  // r4 = x
    I(load, 5, 1, 0, -8),   // r5 = -5
    I(add, 0, 4, 5, 0),     // r0 = x - 5
    I(add, 0, 0, 4, 0),     // r0 = 2x - 5
};

// constbr: a branch whose condition is the constant 1 is always taken: the fold makes it a jump
// and deletes the two instructions it skips (E9); the dead-code pass then drops the const r1.
static MirInst constbr_code[] = {
    I(const, 1, 0, 0, 1),   // r1 = 1
    I(br_if, 0, 1, 0, 4),   // if r1 goto 4 (always)
    I(const, 0, 0, 0, 111), // unreachable
    I(add, 0, 0, 0, 0),     // unreachable
    I(const, 0, 0, 0, 7),   // r0 = 7      <- the target
};

typedef struct
{
    const char *name;
    MirFunc f;
    uint32_t opt_len; // the length the fold and dead-code passes must reach
} Prog;

#define PROG(n, code, regs, args, opt) {n, {code, sizeof(code) / sizeof(code[0]), regs, args, 0, 0, NULL, 0, 0}, opt}

static Prog progs[] = {
    PROG("sum", sum_code, 7, 2, 9),       PROG("fold", fold_code, 5, 0, 1),
    PROG("branch", branch_code, 4, 2, 4), PROG("deadbr", deadbr_code, 2, 0, 2),
    PROG("sub", sub_code, 6, 2, 3),       PROG("store", store_code, 7, 2, 7),
    PROG("neg", neg_code, 6, 2, 7),       PROG("constbr", constbr_code, 2, 0, 2),
};

typedef struct
{
    int prog;
    int64_t args[2];
    int64_t want;
} Case;

static int failures;

static void check(const char *what, const char *path, int64_t got, int64_t want)
{
    if (got != want)
    {
        printf("FAIL %s via %s: got %lld, want %lld\n", what, path, (long long)got,
               (long long)want);
        failures++;
    }
}

static int64_t interp_run(const MirFunc *f, const int64_t *args)
{
    int64_t regs[32] = {0};
    memcpy(regs + 1, args, f->nargs * sizeof(int64_t));
    return mir_interp(f, regs);
}

static MirFunc optimized(const MirFunc *f)
{
    MirFunc g = *f;
    g.code = malloc(f->len * sizeof(MirInst));
    memcpy(g.code, f->code, f->len * sizeof(MirInst));
    mir_fold(&g);
    mir_dce(&g);
    return g;
}

// The C path: emit, compile with gcc -O2 into a shared object, load it.
typedef int64_t (*CFn)(const int64_t *);

static char tmpdir[256];

static CFn compile_c(const MirFunc *f, const char *name)
{
    if (!tmpdir[0])
    {
        const char *t = getenv("TMPDIR");
        snprintf(tmpdir, sizeof(tmpdir), "%s/mirx1-XXXXXX", t ? t : "/tmp");
        if (!mkdtemp(tmpdir))
        {
            perror("mkdtemp");
            exit(1);
        }
    }
    char src[300], so[300], cmd[800];
    snprintf(src, sizeof(src), "%s/%s.c", tmpdir, name);
    snprintf(so, sizeof(so), "%s/%s.so", tmpdir, name);
    FILE *out = fopen(src, "w");
    mir_emit_c_prelude(out);
    mir_emit_c(out, f, name);
    fclose(out);
    snprintf(cmd, sizeof(cmd), "gcc -O2 -shared -fPIC -o %s %s", so, src);
    if (system(cmd) != 0)
    {
        printf("FAIL: gcc rejected %s\n", src);
        exit(1);
    }
    void *h = dlopen(so, RTLD_NOW);
    CFn fn = h ? (CFn)dlsym(h, name) : NULL;
    if (!fn)
    {
        printf("FAIL: cannot load %s\n", so);
        exit(1);
    }
    return fn;
}

static int64_t scratch[4];
#define N_SUM 1000
static int64_t array[N_SUM + 1];

// ---- measurements: best of 5 ---------------------------------------------------------------

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e9 + (double)t.tv_nsec;
}

static volatile int64_t sink;

#define BEST_OF(var, body)                                                                         \
    double var = 1e30;                                                                             \
    for (int rep_ = 0; rep_ < 5; rep_++)                                                           \
    {                                                                                              \
        double t0_ = now();                                                                        \
        body;                                                                                      \
        double t1_ = now() - t0_;                                                                  \
        if (t1_ < var)                                                                             \
            var = t1_;                                                                             \
    }

static void bench(const int64_t *sum_args, int64_t want, const char *dump)
{
    MirFunc *sum = &progs[0].f;
    const int reps = 20000; // each: 1000 iterations of 5 instructions
    const double insts = (double)reps * (4 + 5.0 * N_SUM);
    int64_t regs[32];

    BEST_OF(t_interp, for (int r = 0; r < reps; r++) sink = interp_run(sum, sum_args));
    printf("interpreter      %8.2f ns/instruction   (%.0f instructions, %.1f ms)\n",
           t_interp / insts, insts, t_interp / 1e6);

    MirCode *code = mir_stencil_compile(sum);
    BEST_OF(
        t_sten, for (int r = 0; r < reps; r++) {
            memset(regs, 0, 8 * 8);
            memcpy(regs + 1, sum_args, 16);
            sink = mir_stencil_run(code, regs);
        });
    printf("stencil code     %8.2f ns/instruction   (%zu bytes for %u instructions)\n",
           t_sten / insts, mir_stencil_size(code), sum->len);
    if (dump)
    {
        FILE *d = fopen(dump, "wb");
        if (!d)
        {
            perror(dump);
            exit(1);
        }
        uint8_t buf[1024];
        size_t n = mir_stencil_emit(sum, buf, sizeof(buf));
        fwrite(buf, 1, n, d);
        fclose(d);
    }
    mir_stencil_free(code);

    CFn cfn = compile_c(sum, "bench_sum");
    BEST_OF(t_c, for (int r = 0; r < reps; r++) sink = cfn(sum_args));
    printf("C, gcc -O2       %8.2f ns/iteration of the loop (stencil %.2f, interpreter %.2f)\n",
           t_c / ((double)reps * N_SUM), t_sten / ((double)reps * N_SUM),
           t_interp / ((double)reps * N_SUM));
    printf("                 stencil is %.1fx the time of gcc -O2; the interpreter %.1fx\n",
           t_sten / t_c, t_interp / t_c);
    check("bench sum", "C", cfn(sum_args), want);

    // emission: copy-and-patch into a buffer, and the whole thing with mmap and mprotect
    uint8_t buf[4096];
    const int emits = 200000;
    BEST_OF(t_emit, for (int r = 0; r < emits; r++) sink =
                        (int64_t)mir_stencil_emit(sum, buf, sizeof(buf)));
    printf("stencil emission %8.2f ns/instruction   (%.0f ns per function of %u instructions)\n",
           t_emit / ((double)emits * sum->len), t_emit / emits, sum->len);
    const int maps = 20000;
    BEST_OF(t_map, for (int r = 0; r < maps; r++) mir_stencil_free(mir_stencil_compile(sum)));
    printf("  with mmap+mprotect+munmap: %.0f ns per function\n", t_map / maps);

    // fold + dce
    const int folds = 100000;
    BEST_OF(
        t_fold, for (int r = 0; r < folds; r++) {
            MirInst copy[16];
            MirFunc g = *sum;
            memcpy(copy, sum->code, sum->len * sizeof(MirInst));
            g.code = copy;
            mir_fold(&g);
            mir_dce(&g);
            sink = g.len;
        });
    printf("fold + dce       %8.2f ns/instruction   (%.0f ns per function, with malloc)\n",
           t_fold / ((double)folds * sum->len), t_fold / folds);

    // the cost of the C path, for scale: emit text, then gcc
    double t0 = now();
    compile_c(sum, "bench_sum2");
    printf("emit C + gcc -O2 %8.2f ms per function (process start included)\n", (now() - t0) / 1e6);
}

// ---- the SSA form (docs/v3-resultados.md 4j): programs written with phis, taken out by
// mir_ssa_exit ------ The result must be the same through the interpreter, the C emission and the
// stencils, and the length is what the pass promises (the copies a def can be renamed into are not
// made, a jump to the next instruction is gone).

static void mir_dump(const MirFunc *f)
{
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *i = &f->code[pc];
        printf("%3u: %-6s d=%d a=%d b=%d k=%lld\n", pc, mir_info[i->op].name, i->d, i->a, i->b,
               (long long)i->k);
    }
}

static void *ssa_alloc(void *ctx, size_t n)
{
    (void)ctx;
    return malloc(n);
}

typedef struct
{
    const char *name;
    MirInst *code;
    uint32_t len, nregs, nargs;
    int32_t *phi_ops;
    uint32_t nphi_ops, out_len;
    int nargv;
    int64_t argv[3];
    int64_t want;
} SsaProg;

// diamond: r0 = flag ? x + 100 : x + 200, joined by a phi. Arguments: r1 = flag, r2 = x. Both
// defs are renamed into r0, so no copy is made; the jump that is left goes to the end.
static MirInst ssa_diamond_code[] = {
    I(br_ifz, 0, 1, 0, 3), // 0: if !flag goto 3
    I(addi, 3, 2, 0, 100), // 1: r3 = x + 100
    I(jump, 0, 0, 0, 5),   // 2: goto 5          (an edge of the phi)
    I(addi, 4, 2, 0, 200), // 3: r4 = x + 200
    I(jump, 0, 0, 0, 5),   // 4: goto 5          (an edge of the phi)
    I(phi, 0, 0, 0, 0),    // 5: r0 = phi(2: r3, 4: r4)
};
static int32_t ssa_diamond_ops[] = {2, 2, 3, 4, 4};

// loop: r0 = 0 + 1 + ... + n. The two phis of the head take their entry values from consts that
// are renamed into them, and their back-edge values from the add and the addi, renamed too; the
// exit leaves a branch, so its copy has a block of its own; the copy into r0 is not made (the
// registers of the sum are r0 itself, result_into_r0).
static MirInst ssa_loop_code[] = {
    I(const, 2, 0, 0, 0),  // 0: i0 = 0
    I(const, 3, 0, 0, 0),  // 1: s0 = 0
    I(jump, 0, 0, 0, 3),   // 2: goto 3          (the entry edge)
    I(phi, 4, 0, 0, 0),    // 3: i = phi(2: i0, 9: i1)
    I(phi, 5, 0, 0, 5),    // 4: s = phi(2: s0, 9: s1)
    I(leu, 8, 4, 1, 0),    // 5: r8 = i <= n
    I(br_ifz, 0, 8, 0, 10), // 6: if !r8 goto 10 (the exit edge)
    I(add, 7, 5, 4, 0),    // 7: s1 = s + i
    I(addi, 6, 4, 0, 1),   // 8: i1 = i + 1
    I(jump, 0, 0, 0, 3),   // 9: goto 3          (the back edge)
    I(phi, 0, 0, 0, 10),   // 10: r0 = phi(6: s)
};
static int32_t ssa_loop_ops[] = {2, 2, 2, 9, 6, 2, 2, 3, 9, 7, 1, 6, 5};

// swap: n times, (a, b) = (b, a); r0 = a. Arguments: r1 = a, r2 = b, r3 = n. The back edge
// swaps two registers at once, so it needs a save: the parallel copy.
static MirInst ssa_swap_code[] = {
    I(jump, 0, 0, 0, 1),    // 0: goto 1
    I(phi, 4, 0, 0, 0),     // 1: a = phi(0: r1, 6: b)
    I(phi, 5, 0, 0, 5),     // 2: b = phi(0: r2, 6: a)
    I(phi, 6, 0, 0, 10),    // 3: n = phi(0: r3, 6: n - 1)
    I(br_ifz, 0, 6, 0, 7),  // 4: if !n goto 7
    I(addi, 7, 6, 0, -1),   // 5: r7 = n - 1
    I(jump, 0, 0, 0, 1),    // 6: goto 1
    I(phi, 0, 0, 0, 15),    // 7: r0 = phi(4: a)
};
static int32_t ssa_swap_ops[] = {2, 0, 1, 6, 5, 2, 0, 2, 6, 4, 2, 0, 3, 6, 7, 1, 4, 4};

#define SSA(n, code, nregs, nargs, ops, out, ...)                                                  \
    {n, code, sizeof(code) / sizeof(code[0]), nregs, nargs, ops, sizeof(ops) / sizeof(ops[0]), out, __VA_ARGS__}

static void ssa_tests(void)
{
    SsaProg progs_[] = {
        SSA("ssa_diamond", ssa_diamond_code, 5, 2, ssa_diamond_ops, 4, 2, {1, 5}, 105),
        SSA("ssa_diamond", ssa_diamond_code, 5, 2, ssa_diamond_ops, 4, 2, {0, 5}, 205),
        SSA("ssa_loop", ssa_loop_code, 9, 1, ssa_loop_ops, 7, 1, {10}, 55),
        SSA("ssa_loop", ssa_loop_code, 9, 1, ssa_loop_ops, 7, 1, {0}, 0),
        SSA("ssa_swap", ssa_swap_code, 8, 3, ssa_swap_ops, 9, 3, {7, 9, 3}, 9),
        SSA("ssa_swap", ssa_swap_code, 8, 3, ssa_swap_ops, 9, 3, {7, 9, 2}, 7),
        SSA("ssa_swap", ssa_swap_code, 8, 3, ssa_swap_ops, 9, 3, {7, 9, 0}, 7),
    };
    for (size_t n = 0; n < sizeof(progs_) / sizeof(progs_[0]); n++)
    {
        SsaProg *p = &progs_[n];
        MirFunc f = {0};
        f.code = malloc(p->len * sizeof(MirInst));
        memcpy(f.code, p->code, p->len * sizeof(MirInst));
        f.len = p->len;
        f.nregs = p->nregs;
        f.nargs = p->nargs;
        f.phi_ops = malloc(p->nphi_ops * sizeof(int32_t));
        memcpy(f.phi_ops, p->phi_ops, p->nphi_ops * sizeof(int32_t));
        f.nphi_ops = p->nphi_ops;
        f.ssa = 1;
        mir_ssa_exit(&f, ssa_alloc, NULL);
        char what[64], name[64];
        snprintf(what, sizeof(what), "%s#%zu", p->name, n);
        check(what, "ssa exit length", f.len, p->out_len);
        if (getenv("X1_DUMP"))
        {
            printf("%s\n", what);
            mir_dump(&f);
        }
        check(what, "ssa exit interp", interp_run(&f, p->argv), p->want);
        snprintf(name, sizeof(name), "%s_%zu", p->name, n);
        check(what, "ssa exit C", compile_c(&f, name)(p->argv), p->want);
        int64_t regs[32] = {0};
        memcpy(regs + 1, p->argv, f.nargs * sizeof(int64_t));
        MirCode *code = mir_stencil_compile(&f);
        if (!code)
        {
            printf("FAIL %s: no stencil code\n", what);
            failures++;
        }
        else
        {
            check(what, "ssa exit stencil", mir_stencil_run(code, regs), p->want);
            mir_stencil_free(code);
        }
        free(f.code);
        free(f.phi_ops);
    }
}

int main(int argc, char **argv)
{
    int64_t want_sum = 0; /* sum of the array */
    for (int i = 0; i < N_SUM; i++)
    {
        array[i + 1] = (int64_t)i * 3 - 7;
        want_sum += array[i + 1];
    }
    // r1 starts at &a[-1] (a = array + 1): the load reads at offset 8
    int64_t base = (int64_t)(uintptr_t)(array + 1) - 8;
    int64_t scratch_addr = (int64_t)(uintptr_t)scratch;
    Case cases[] = {
        {0, {base, N_SUM}, want_sum},
        {1, {0, 0}, 24},
        {2, {0, 5}, 105},
        {2, {1, 5}, 5},
        {3, {0, 0}, 2},
        {4, {100, 58}, 49},
        {4, {-5, 1ll << 62}, -5 - (1ll << 62) + 7},
        {5, {scratch_addr, 10}, 27},
        {5, {scratch_addr, -4}, -1},
        {6, {scratch_addr + 16, 100}, 195},
        {6, {scratch_addr + 16, -1}, -7},
        {7, {0, 0}, 7},
    };
    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
    {
        const Prog *p = &progs[cases[c].prog];
        char what[64];
        snprintf(what, sizeof(what), "%s#%zu", p->name, c);
        check(what, "interp", interp_run(&p->f, cases[c].args), cases[c].want);
        MirFunc o = optimized(&p->f);
        check(what, "interp after fold+dce", interp_run(&o, cases[c].args), cases[c].want);
        check(what, "fold+dce length", o.len, p->opt_len);
        char name[64];
        snprintf(name, sizeof(name), "%s_%zu", p->name, c);
        check(what, "C emitted, gcc -O2", compile_c(&p->f, name)(cases[c].args), cases[c].want);
        snprintf(name, sizeof(name), "%s_%zu_opt", p->name, c);
        check(what, "C emitted after fold+dce", compile_c(&o, name)(cases[c].args), cases[c].want);
        int64_t regs[32];
        for (int which = 0; which < 2; which++)
        {
            const MirFunc *g = which ? &o : &p->f;
            MirCode *code = mir_stencil_compile(g);
            if (!code)
            {
                printf("FAIL %s: no stencil code\n", what);
                failures++;
                continue;
            }
            memset(regs, 0, sizeof(regs));
            memcpy(regs + 1, cases[c].args, g->nargs * sizeof(int64_t));
            check(what, which ? "stencil after fold+dce" : "stencil", mir_stencil_run(code, regs),
                  cases[c].want);
            mir_stencil_free(code);
        }
        free(o.code);
    }
    ssa_tests();
    if (argc > 1 && strncmp(argv[1], "--bench", 7) == 0)
    {
        bench(cases[0].args, want_sum, argv[1][7] == '=' ? argv[1] + 8 : NULL);
    }
    printf(failures ? "x1: %d FAILED\n" : "x1: all paths agree\n", failures);
    return failures != 0;
}
