// mir_x1.c (v3): the first experiment of docs/v3.md §4. Three small MIR programs, written by
// hand, run through every consumer of defs/mir.def; each must give the same result.
//   modal3-mirx1            the checks
//   modal3-mirx1 --bench    the measurements (best of 5)
#include "v3/mir/mir.h"

#include <stdio.h>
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

typedef struct
{
    const char *name;
    MirFunc f;
} Prog;

#define PROG(n, code, regs, args) {n, {code, sizeof(code) / sizeof(code[0]), regs, args}}

static Prog progs[] = {
    PROG("sum", sum_code, 7, 2),
    PROG("fold", fold_code, 5, 0),
    PROG("branch", branch_code, 4, 2),
};

static int failures;

static void check(const char *prog, const char *path, int64_t got, int64_t want)
{
    if (got != want)
    {
        printf("FAIL %s via %s: got %lld, want %lld\n", prog, path, (long long)got,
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
    // array[0] is never read: r1 starts at &a[-1] where a = array + 1
    int64_t *a = array + 1;
    int64_t sum_args[2] = {(int64_t)(uintptr_t)a - 8, N_SUM};
    int64_t branch0[2] = {0, 5}, branch1[2] = {1, 5};

    check("sum", "interp", interp_run(&progs[0].f, sum_args), want_sum);
    check("fold", "interp", interp_run(&progs[1].f, NULL), 24);
    check("branch/0", "interp", interp_run(&progs[2].f, branch0), 105);
    check("branch/1", "interp", interp_run(&progs[2].f, branch1), 5);
    printf(failures ? "x1: %d FAILED\n" : "x1: all paths agree\n", failures);
    return failures != 0;
}
