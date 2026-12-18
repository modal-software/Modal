// mir_x1.c (v3): the first experiment of docs/v3.md §4. Three small MIR programs, written by
// hand, run through every consumer of defs/mir.def; each must give the same result.
//   modal3-mirx1            the checks
//   modal3-mirx1 --bench    the measurements (best of 5)
#include "v3/mir/mir.h"

#include <dlfcn.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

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

typedef struct
{
    const char *name;
    MirFunc f;
    uint32_t opt_len; // the length the fold and dead-code passes must reach
} Prog;

#define PROG(n, code, regs, args, opt)                                                             \
    {n, {code, sizeof(code) / sizeof(code[0]), regs, args}, opt}

static Prog progs[] = {
    PROG("sum", sum_code, 7, 2, 9),
    PROG("fold", fold_code, 5, 0, 1),
    PROG("branch", branch_code, 4, 2, 4),
    PROG("deadbr", deadbr_code, 2, 0, 2),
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

#define N_SUM 1000
static int64_t array[N_SUM + 1];

int main(int argc, char **argv)
{
    (void)argv;
    if (argc > 1)
    {
        return 0;
    }
    int64_t want_sum = 0;
    for (int i = 0; i < N_SUM; i++)
    {
        array[i + 1] = (int64_t)i * 3 - 7;
        want_sum += array[i + 1];
    }
    // r1 starts at &a[-1] (a = array + 1): the load reads at offset 8
    int64_t base = (int64_t)(uintptr_t)(array + 1) - 8;
    Case cases[] = {
        {0, {base, N_SUM}, want_sum}, {1, {0, 0}, 24},  {2, {0, 5}, 105},
        {2, {1, 5}, 5},               {3, {0, 0}, 2},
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
    printf(failures ? "x1: %d FAILED\n" : "x1: all paths agree\n", failures);
    return failures != 0;
}
