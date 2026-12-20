// emit_c.c (v3): the C emission of MIR. Each instruction of defs/mir.def becomes a `static
// inline` function whose body is the table's expression; a MIR function becomes a C function
// that calls them, one per instruction. The C compiler inlines and allocates the registers.
//
// The instructions that need their program (effects *_RT) name things only a whole program
// has: m_data and m_bss (its data and its variables), m_msgs and m_trap (a stop), m_write_*
// (its output). mir_emit_c_program writes those before the functions. A call is not one of
// them: `arg` and `call` become a direct C call, f7(r3, r4), to a function whose parameters
// are its registers 1..nargs (emit_fn writes them itself).
#include "v3/mir/mir.h"

#include <stdlib.h>
#include <string.h>

#define MIR_FX_(e) MIR_FX_##e

// The text of the semantics: here A, B and K are the parameters of the generated function, so
// they are not macros and the expression is printed as the table wrote it.
static void emit_ops(FILE *out, int rt)
{
#define MIR_EMIT_RET_VAL(...) "return (uint64_t)(" #__VA_ARGS__ ");"
#define MIR_EMIT_RET_CTL(...) "return (" #__VA_ARGS__ ") != 0;"
#define MIR_EMIT_RET_EFF(...) #__VA_ARGS__ ";"
#define MIR_EMIT_TYPE_VAL "uint64_t"
#define MIR_EMIT_TYPE_CTL "int"
#define MIR_EMIT_TYPE_EFF "void"
#define MIR_INST(name, kind, d, a, b, k, fx, fold, ...)                                            \
    if (((MIR_FX_(fx) & MIR_FX_RT) != 0) == rt && strcmp(#name, "arg") != 0 &&                     \
        strcmp(#name, "call") != 0 && strcmp(#name, "callg") != 0 &&                               \
        strcmp(#name, "phi") != 0)                                                                 \
    {                                                                                              \
        fprintf(out, "static inline " MIR_EMIT_TYPE_##kind                                         \
                " mir_op_" #name "(uint64_t a_, uint64_t b_, uint64_t k_)\n{\n"            \
                "    int64_t A = (int64_t)a_, B = (int64_t)b_, K = (int64_t)k_;\n"                \
                "    (void)A; (void)B; (void)K;\n    " MIR_EMIT_RET_##kind(__VA_ARGS__) "\n}\n\n"); \
    }
#include "v3/defs/mir.def"
#undef MIR_INST
}

void mir_emit_c_prelude(FILE *out)
{
    fprintf(out, "#include <stdint.h>\n\n");
    emit_ops(out, 0);
}

// `self` is the function's index in its program (UINT32_MAX: none); `callee_self` is the name
// its calls to itself use: a recursion is written as a pair, f and m2_f, each inline and each
// calling the other, so the C compiler unrolls it one level (as v2 does).
static void emit_params(FILE *out, const MirFunc *f, int names)
{
    for (uint32_t r = 1; r <= f->nargs; r++)
    {
        if (names)
        {
            fprintf(out, "%suint64_t r%u", r > 1 ? ", " : "", r);
        }
        else
        {
            fprintf(out, "%suint64_t", r > 1 ? ", " : "");
        }
    }
    fprintf(out, "%s)", f->nargs ? "" : "void");
}

// What the stack plan decides for one function (see stack_plan_of): whether it checks the stack
// (a call cycle that is not cut by a tail call), and how far down its entry touches the stack
// when it has no check but a frame of some size (M_PROBE; 0: it does not).
typedef struct
{
    int check;
    uint32_t probe;
} FnPlan;

// Is the call at `pc` a tail call (written M_TAIL, which does not grow the stack)? A tail call
// returns the result straight to r0 and ends the function; it needs the same prototype and no
// argument that may point into this function's frame (the lowering says so: b is 1 on the call).
// `*end` is where the emitter goes on after it.
static int call_is_tail(const MirFunc *f, const uint8_t *is_target, uint32_t pc, int by_pointer,
                        uint32_t *end)
{
    const MirInst *i = &f->code[pc];
    uint32_t nargs = 0;
    while (nargs < pc && f->code[pc - 1 - nargs].op == MIR_arg)
    {
        nargs++;
    }
    uint32_t j = pc + 1;
    if (i->op != MIR_call || by_pointer || i->b != 1 || nargs != f->nargs || j >= f->len ||
        f->code[j].op != MIR_move || f->code[j].d != 0 || f->code[j].a != i->d || is_target[j])
    {
        return 0;
    }
    j++;
    *end = j;
    return j == f->len ||
           (f->code[j].op == MIR_jump && (uint32_t)f->code[j].k == f->len && !is_target[j]);
}

// The same rule from outside (--audit): the call at `pc` is a tail call that does not grow the stack.
int mir_call_is_tail(const MirFunc *f, uint32_t pc)
{
    uint8_t *is_target = calloc((size_t)f->len + 1, 1);
    for (uint32_t i = 0; i < f->len; i++)
    {
        if (mir_info[f->code[i].op].role[3] == MIR_ROLE_T)
        {
            is_target[f->code[i].k] = 1;
        }
    }
    uint32_t end;
    int tail = call_is_tail(f, is_target, pc, 0, &end);
    free(is_target);
    return tail;
}

static void emit_fn(FILE *out, const MirFunc *f, const char *name, const char *storage,
                    uint32_t self, const char *callee_self, int by_pointer, FnPlan plan)
{
    const int cur_grows = plan.check;
    uint8_t *is_target = calloc((size_t)f->len + 1, 1);
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        if (mir_info[f->code[pc].op].role[3] == MIR_ROLE_T)
        {
            is_target[f->code[pc].k] = 1;
        }
    }
    fprintf(out, "%suint64_t %s(", storage, name);
    if (by_pointer) // the stand-alone function of X1 takes its arguments as an array
    {
        fputs("const uint64_t *args)", out);
    }
    else
    {
        emit_params(out, f, 1);
    }
    fputs("\n{\n", out);
    if (plan.probe && !by_pointer)
    {
        fprintf(out, "    M_PROBE(%u);\n", plan.probe);
    }
    const MirInst *pend[64]; // the `arg`s since the last call: the lowering emits them in a row
    uint32_t npend = 0;
    // A big frame in a function that checks the stack is taken after the check (as v2 declares
    // its arrays inside the body): reserved at the entry, its pages would be touched (stack clash
    // probes) before the check could say the stack is full.
    int late = 0;
    if (f->nframe > 4096 && cur_grows && !by_pointer)
    {
        for (uint32_t pc = 0; pc < f->len && !late; pc++)
        {
            late = f->code[pc].op == MIR_stack;
        }
    }
    // Where the stack check goes (as v2: where the recursion calls, past the early returns, so the
    // leaves of a recursion do not pay for it). It moves from the `stack` instruction down to the
    // first call when every branch before that call goes forward within that stretch or returns,
    // and nothing after the call branches back into it: then every path to a call meets it. A big
    // frame taken after the check (late) keeps it at the entry, since the stretch may use it.
    uint32_t check_at = UINT32_MAX;
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        if (f->code[pc].op == MIR_stack)
        {
            check_at = pc;
            break;
        }
    }
    if (check_at != UINT32_MAX && !late)
    {
        // (a tail call does not grow the stack: the check goes to the first call that does)
        uint32_t call = check_at + 1, ignored = 0;
        while (call < f->len &&
               ((f->code[call].op != MIR_call && f->code[call].op != MIR_callg) ||
                call_is_tail(f, is_target, call, by_pointer, &ignored)))
        {
            call++;
        }
        int ok = call < f->len;
        for (uint32_t pc = 0; ok && pc < f->len; pc++)
        {
            if (mir_info[f->code[pc].op].role[3] != MIR_ROLE_T)
            {
                continue;
            }
            uint32_t to = (uint32_t)f->code[pc].k;
            if (pc > check_at && pc < call) // in the stretch: forward within it, or a return
            {
                ok = to == f->len || (to > pc && to <= call);
            }
            else if (pc >= call) // past it: never back into the stretch
            {
                ok = !(to > check_at && to <= call);
            }
        }
        if (ok)
        {
            check_at = call;
        }
    }
    if (f->nframe && !late)
    {
        fprintf(out, "    uint8_t fr[%u] __attribute__((aligned(16)));\n", f->nframe);
    }
    for (uint32_t r = 0; r < f->nregs; r++)
    {
        if (r >= 1 && r <= f->nargs)
        {
            if (by_pointer)
            {
                fprintf(out, "    uint64_t r%u = args[%u];\n", r, r - 1);
            }
            continue;
        }
        if (f->nframe && r == f->fp && !late)
        {
            fprintf(out, "    uint64_t r%u = (uint64_t)(uintptr_t)fr;\n", r);
        }
        else
        {
            fprintf(out, "    uint64_t r%u = 0;\n", r);
        }
    }
    // `br_ifz c, T; ...; jump E; T:` with nothing else entering the middle is written as the
    // structured `if (!c) { ...; goto E; }` (as v2 writes its ifs): the C compiler lays the two
    // arms out better than it does a goto over a goto.
    uint32_t close_at = UINT32_MAX;
    for (uint32_t pc = 0; pc <= f->len; pc++)
    {
        if (is_target[pc])
        {
            fprintf(out, "L%u:;\n", pc);
        }
        if (pc == f->len)
        {
            break;
        }
        const MirInst *i = &f->code[pc];
        const MirInfo *info = &mir_info[i->op];
        if (i->op == MIR_arg)
        {
            if (npend < 64)
            {
                pend[npend++] = i;
            }
            continue;
        }
        if (pc == check_at && i->op != MIR_stack && cur_grows && !by_pointer)
        {
            const MirInst *st = f->code;
            while (st->op != MIR_stack)
            {
                st++;
            }
            fprintf(out, "    M_STACK(%u, %lld);\n", f->nframe, (long long)st->k);
        }
        if (i->op == MIR_stack)
        {
            if (cur_grows && !by_pointer && pc == check_at)
            {
                fprintf(out, "    M_STACK(%u, %lld);\n", f->nframe, (long long)i->k);
                if (late)
                {
                    fprintf(out, "    r%u = (uint64_t)(uintptr_t)__builtin_alloca(%u);\n", f->fp,
                            f->nframe);
                }
            }
            continue;
        }
        if (i->op == MIR_sys) // std.sys.call: the output so far first, then the call
        {
            fprintf(out, "    if (mrt_len) mrt_flush();\n    r%d = m_sys(", i->d);
            for (uint32_t n = 0; n < 7; n++)
            {
                fprintf(out, "%sr%d", n ? ", " : "", n < npend ? pend[n]->a : 0);
            }
            fputs(");\n", out);
            npend = 0;
            continue;
        }
        if (i->op == MIR_trap_str) // the pairs before it are the parts only the run knows
        {
            uint32_t nd = npend / 2;
            fprintf(out, "    { const uint8_t *tp[] = {");
            for (uint32_t n = 0; n < nd; n++)
            {
                fprintf(out, "(const uint8_t *)(uintptr_t)r%d,", pend[2 * n]->a);
            }
            fprintf(out, "0}; uint64_t tn[] = {");
            for (uint32_t n = 0; n < nd; n++)
            {
                fprintf(out, "r%d,", pend[2 * n + 1]->a);
            }
            fprintf(out, "0}; m_trap_str(m_kinds[%lld], &m_msgs[%lld], tp, tn, %u); }\n",
                    (long long)i->k, (long long)i->k, nd);
            npend = 0;
            continue;
        }
        if (i->op == MIR_callg) // a boundary: a stop below comes back here with its kind
        {
            fprintf(out,
                    "    { jmp_buf jb; jmp_buf *outer = m_jb; m_jb = &jb;\n      if (!setjmp(jb)) "
                    "r%d = f%u(",
                    i->d, (unsigned)i->k);
            for (uint32_t n = 0; n < npend; n++)
            {
                fprintf(out, "%sr%d", n ? ", " : "", pend[n]->a);
            }
            fprintf(out,
                    ");\n      else { r%d = 0; *(int64_t *)(uintptr_t)r%d = (int64_t)m_panic; }\n"
                    "      m_jb = outer; }\n",
                    i->d, i->a);
            npend = 0;
            continue;
        }
        if (i->op == MIR_call)
        {
            // A tail call: the result goes straight to r0 and the function ends. Modal's loops
            // are recursion, so it must not grow the stack (M_TAIL is musttail). Only with the
            // same prototype, and no argument that may point into this function's frame (the
            // lowering says so: b is 1 on the call).
            uint32_t j = 0;
            int tail = call_is_tail(f, is_target, pc, by_pointer, &j);
            const char *callee = (uint32_t)i->k == self ? callee_self : NULL;
            char nm[24];
            if (!callee)
            {
                snprintf(nm, sizeof(nm), "f%u", (unsigned)i->k);
                callee = nm;
            }
            if (tail)
            {
                fprintf(out, "    M_TAIL %s(", callee);
            }
            else
            {
                fprintf(out, "    r%d = %s(", i->d, callee);
            }
            for (uint32_t n = 0; n < npend; n++)
            {
                fprintf(out, "%sr%d", n ? ", " : "", pend[n]->a);
            }
            fprintf(out, ");\n");
            npend = 0;
            if (tail)
            {
                pc = j < f->len ? j : j - 1; // (what follows is only the end)
                if (close_at != UINT32_MAX && close_at <= pc)
                {
                    fputs("    }\n", out);
                    close_at = UINT32_MAX;
                }
            }
            continue;
        }
        char a[24] = "0", b[24] = "0", k[40] = "0";
        if (info->role[1] == MIR_ROLE_R)
        {
            snprintf(a, sizeof(a), "r%d", i->a);
        }
        if (info->role[2] == MIR_ROLE_R)
        {
            snprintf(b, sizeof(b), "r%d", i->b);
        }
        if (info->role[3] == MIR_ROLE_I || info->role[3] == MIR_ROLE_Q)
        {
            snprintf(k, sizeof(k), "(int64_t)0x%llxULL", (unsigned long long)i->k);
        }
        if (info->kind == MIR_KIND_VAL)
        {
            fprintf(out, "    r%d = mir_op_%s(%s, %s, %s);\n", i->d, info->name, a, b, k);
        }
        else if (info->kind == MIR_KIND_EFF)
        {
            fprintf(out, "    mir_op_%s(%s, %s, %s);\n", info->name, a, b, k);
        }
        else if (pc == close_at)
        {
            fprintf(out, "        goto L%lld;\n    }\n", (long long)i->k);
            close_at = UINT32_MAX;
        }
        else
        {
            uint32_t arm_end = UINT32_MAX;
            if (close_at == UINT32_MAX && npend == 0 && i->op == MIR_br_ifz && (uint32_t)i->k > pc)
            {
                for (uint32_t q = pc + 1; q < (uint32_t)i->k && !is_target[q]; q++)
                {
                    if (f->code[q].op == MIR_jump && is_target[q + 1] && (uint32_t)i->k == q + 1)
                    {
                        arm_end = q;
                        break;
                    }
                }
            }
            if (arm_end != UINT32_MAX)
            {
                fprintf(out, "    if (!mir_op_%s(%s, %s, 0)) {\n", info->name, a, b);
                close_at = arm_end;
            }
            else
            {
                fprintf(out, "    if (mir_op_%s(%s, %s, 0)) goto L%lld;\n", info->name, a, b,
                        (long long)i->k);
            }
        }
    }
    fprintf(out, "    return r0;\n}\n");
    free(is_target);
}

void mir_emit_c(FILE *out, const MirFunc *f, const char *name)
{
    emit_fn(out, f, name, "", UINT32_MAX, "", 1, (FnPlan){0, 0});
}

// What a program needs around its functions: the output (buffered, as v2's runtime does it,
// flushed before a stop), and the stop.
static const char runtime_text[] =
    "#if defined(__has_attribute)\n#if __has_attribute(musttail)\n"
    "#define M_TAIL __attribute__((musttail)) return\n#endif\n#endif\n"
    "#ifndef M_TAIL\n#define M_TAIL return\n#endif\n"
    "#include <stdint.h>\n#include <stdlib.h>\n#include <string.h>\n#include <unistd.h>\n\n"
    "static uint8_t mrt_buf[4096];\nstatic size_t mrt_len;\n"
    "static void mrt_out(int fd, const uint8_t *p, size_t n)\n{\n"
    "    while (n) { ssize_t k = write(fd, p, n); if (k <= 0) return; p += k; n -= (size_t)k; "
    "}\n}\n"
    "static void mrt_flush(void) { mrt_out(1, mrt_buf, mrt_len); mrt_len = 0; }\n"
    "static void m_write_str(const uint8_t *p, uint64_t n)\n{\n"
    "    if (n > sizeof(mrt_buf) - mrt_len)\n    {\n        mrt_flush();\n"
    "        if (n > sizeof(mrt_buf)) { mrt_out(1, p, n); return; }\n    }\n"
    "    memcpy(mrt_buf + mrt_len, p, n);\n    mrt_len += n;\n}\n"
    "static void m_write_ch(uint8_t c) { m_write_str(&c, 1); }\n"
    "static void m_write_uint(uint64_t n)\n{\n    uint8_t b[24];\n    int i = 24;\n"
    "    do { b[--i] = (uint8_t)('0' + n % 10); n /= 10; } while (n);\n"
    "    m_write_str(b + i, (uint64_t)(24 - i));\n}\n"
    "static void m_write_int(int64_t n)\n{\n"
    "    if (n < 0) { m_write_ch('-'); m_write_uint(0 - (uint64_t)n); }\n"
    "    else m_write_uint((uint64_t)n);\n}\n"
    "static void m_write_bool(int b) { b ? m_write_str((const uint8_t *)\"true\", 4) : "
    "m_write_str((const uint8_t *)\"false\", 5); }\n"
    "typedef void (*m_sink)(int64_t, uint8_t);\n"
    "static void m_sink_str(int64_t o, m_sink p, const uint8_t *s, uint64_t n)\n{\n"
    "    for (uint64_t i = 0; i < n; i++) p(o, s[i]);\n}\n"
    "static void m_sink_uint(int64_t o, m_sink p, uint64_t n)\n{\n    uint8_t b[24];\n"
    "    int i = 24;\n    do { b[--i] = (uint8_t)('0' + n % 10); n /= 10; } while (n);\n"
    "    while (i < 24) p(o, b[i++]);\n}\n"
    "static void m_sink_int(int64_t o, m_sink p, int64_t n)\n{\n"
    "    if (n < 0) { p(o, '-'); m_sink_uint(o, p, 0 - (uint64_t)n); }\n"
    "    else m_sink_uint(o, p, (uint64_t)n);\n}\n"
    "static void m_sink_bool(int64_t o, m_sink p, int b)\n{\n"
    "    if (b) m_sink_str(o, p, (const uint8_t *)\"true\", 4);\n"
    "    else m_sink_str(o, p, (const uint8_t *)\"false\", 5);\n}\n"
    "";

// A stop ends the program with its message, unless a call that is a boundary (`n, e := f()`) is
// open: then the stop comes back to it, as the kind of the stop (m_panic).
// std.sys.call: a Linux system call, made here (no C library function is called for it).
static const char sys_text[] =
    "#if defined(__linux__) && defined(__x86_64__)\n"
    "__attribute__((unused)) static int64_t m_sys(uint64_t n, uint64_t a, uint64_t b, uint64_t c,\n"
    "                                            uint64_t d, uint64_t e, uint64_t f)\n{\n"
    "    register uint64_t r10 __asm__(\"r10\") = d, r8 __asm__(\"r8\") = e, r9 __asm__(\"r9\") = f;\n"
    "    uint64_t r;\n"
    "    __asm__ volatile(\"syscall\" : \"=a\"(r) : \"a\"(n), \"D\"(a), \"S\"(b), \"d\"(c), \"r\"(r10), "
    "\"r\"(r8), \"r\"(r9)\n"
    "                     : \"rcx\", \"r11\", \"memory\");\n"
    "    return (int64_t)r;\n}\n"
    "#elif defined(__linux__) && defined(__aarch64__)\n"
    "__attribute__((unused)) static int64_t m_sys(uint64_t n, uint64_t a, uint64_t b, uint64_t c,\n"
    "                                            uint64_t d, uint64_t e, uint64_t f)\n{\n"
    "    register uint64_t x8 __asm__(\"x8\") = n, x0 __asm__(\"x0\") = a, x1 __asm__(\"x1\") = b, "
    "x2 __asm__(\"x2\") = c;\n"
    "    register uint64_t x3 __asm__(\"x3\") = d, x4 __asm__(\"x4\") = e, x5 __asm__(\"x5\") = f;\n"
    "    __asm__ volatile(\"svc #0\" : \"+r\"(x0) : \"r\"(x8), \"r\"(x1), \"r\"(x2), \"r\"(x3), \"r\"(x4), "
    "\"r\"(x5) : \"memory\");\n"
    "    return (int64_t)x0;\n}\n"
    "#else\n"
    "#define m_sys(...) m_sys_is_a_linux_system_call_and_this_is_not_linux\n"
    "#endif\n";

static const char trap_text[] =
    "static void m_trap(uint64_t k, const char *m) __attribute__((noreturn));\n"
    "static void m_trap(uint64_t k, const char *m)\n{\n    (void)k;\n    mrt_flush();\n"
    "    mrt_out(2, (const uint8_t *)m, strlen(m));\n    exit(1);\n}\n"
    "__attribute__((unused, noreturn)) static void m_trap_str(uint64_t k, const char *const *m,\n"
    "                                                         const uint8_t *const *p, const uint64_t *n, int nd)\n{\n"
    "    (void)k;\n    mrt_flush();\n"
    "    for (int i = 0; i <= nd; i++)\n    {\n"
    "        mrt_out(2, (const uint8_t *)m[i], strlen(m[i]));\n"
    "        if (i < nd) mrt_out(2, p[i], n[i]);\n    }\n    exit(1);\n}\n\n";
static const char trap_guard_text[] =
    "#include <setjmp.h>\n"
    "static jmp_buf *m_jb;\nstatic uint64_t m_panic;\n"
    "static void m_trap(uint64_t k, const char *m) __attribute__((noreturn));\n"
    "static void m_trap(uint64_t k, const char *m)\n{\n"
    "    if (m_jb) { m_panic = k; longjmp(*m_jb, 1); }\n    mrt_flush();\n"
    "    mrt_out(2, (const uint8_t *)m, strlen(m));\n    exit(1);\n}\n"
    "__attribute__((unused, noreturn)) static void m_trap_str(uint64_t k, const char *const *m,\n"
    "                                                         const uint8_t *const *p, const uint64_t *n, int nd)\n{\n"
    "    if (m_jb) { m_panic = k; longjmp(*m_jb, 1); }\n"
    "    mrt_flush();\n"
    "    for (int i = 0; i <= nd; i++)\n    {\n"
    "        mrt_out(2, (const uint8_t *)m[i], strlen(m[i]));\n"
    "        if (i < nd) mrt_out(2, p[i], n[i]);\n    }\n    exit(1);\n}\n\n";
// The guard of a recursion that grows the stack (as v2's: the end of the stack is found at the
// first check; a frame needs its size and a margin).
static const char stack_text[] =
    "#include <sys/resource.h>\n"
    "extern char **environ;\n"
    // the program's functions in a section of their own, where the linker names its ends: a code
    // position outside it (the runtime's) is not a function of the program
    "#if defined(__linux__) && defined(__GNUC__) && !defined(__TINYC__)\n"
    "#define M_FN __attribute__((section(\"m_fn\")))\n"
    "#define M_FN_ENDS 1\n"
    "extern char __start_m_fn[], __stop_m_fn[];\n"
    "#else\n"
    "#define M_FN\n"
    "#endif\n"
    "static uintptr_t m_stack_end = UINTPTR_MAX;\n"
    "static void m_stack_find(uintptr_t at)\n{\n"
    "    if (m_stack_end == UINTPTR_MAX)\n    {\n"
    "        struct rlimit r; uintptr_t top = at, size = (uintptr_t)1 << 30;\n"
    "        if (getrlimit(RLIMIT_STACK, &r) == 0 && r.rlim_cur < size) size = "
    "(uintptr_t)r.rlim_cur;\n"
    "        for (char **p = environ; p && *p; p++) if ((uintptr_t)*p > top) top = (uintptr_t)*p;\n"
    "        m_stack_end = top - size + 65536 + 131072u;\n    }\n}\n"
    "__attribute__((cold, noinline)) static void m_stack_low(uintptr_t at, uint64_t k)\n{\n"
    "    m_stack_find(at);\n"
    "    if (at < m_stack_end) m_trap(m_kinds[k], m_msgs[k]);\n}\n"
    // The stack pointer is read from its register, as v2 does: __builtin_frame_address would make
    // every checked function set up a frame pointer (fib(38): 10% slower).
    "#if defined(__GNUC__) && defined(__x86_64__)\n"
    "#define M_SP register uintptr_t sp __asm__(\"rsp\");\n"
    "#elif defined(__GNUC__) && defined(__aarch64__)\n"
    "#define M_SP register uintptr_t sp __asm__(\"sp\");\n"
    "#else\n"
    "#define M_SP volatile char m_here; uintptr_t sp = (uintptr_t)&m_here;\n"
    "#endif\n"
    // a frame of some size in a function with no check: its entry touches the stack where the
    // frame would end, so the end of the stack is met in this function, not in what it calls
    "#define M_PROBE(n) do { M_SP (void)*(volatile char *)(sp - (n)); } while (0)\n"
    "#define M_STACK(need, k) do { M_SP \\\n"
    "    if (__builtin_expect(sp - (need) < m_stack_end, 0)) m_stack_low(sp - (need), (k)); } "
    "while (0)\n";

// The handler of the guard (see emit_stack_handler): what m_stack_low writes, with the place of the
// function the fault was in; nothing that was left on the stack is read.
static const char stack_handler_text[] =
    "};\n"
    "#define M_NFNS (sizeof(m_fns) / sizeof(m_fns[0]))\n"
    "#if defined(__linux__) && defined(__x86_64__)\n"
    "#define M_CTX(uc, pc) ((pc) = (uintptr_t)(uc)->uc_mcontext.gregs[16])\n"
    "#elif defined(__linux__) && defined(__aarch64__)\n"
    "#define M_CTX(uc, pc) ((pc) = (uintptr_t)(uc)->uc_mcontext.pc)\n"
    "#elif defined(__APPLE__) && defined(__x86_64__)\n"
    "#define M_CTX(uc, pc) ((pc) = (uintptr_t)(uc)->uc_mcontext->__ss.__rip)\n"
    "#elif defined(__APPLE__) && defined(__aarch64__)\n"
    "#define M_CTX(uc, pc) ((pc) = (uintptr_t)(uc)->uc_mcontext->__ss.__pc)\n"
    "#else\n"
    "#define M_CTX(uc, pc) ((pc) = 0)\n"
    "#endif\n"
    "static long m_fn_at(uintptr_t pc, uintptr_t lo, uintptr_t hi) {\n"
    "    long best = -1;\n"
    "    if (pc < lo || pc >= hi) return -1;\n"
    "    for (size_t i = 0; i < M_NFNS; i++) if (m_fns[i].at <= pc && (best < 0 || m_fns[i].at > m_fns[best].at)) best = (long)i;\n"
    "    return best;\n"
    "}\n"
    "static void m_stack_fault(int sig, siginfo_t *si, void *uc) {\n"
    "    uintptr_t a = (uintptr_t)si->si_addr, pc;\n"
    "    uintptr_t end = m_stack_end - 65536 - 131072u; /* the end of the stack, as m_stack_find has it */\n"
    "    if (!(a < m_stack_end && a + ((uintptr_t)64 << 20) > end)) { signal(sig, SIG_DFL); return; }\n"
    "    M_CTX((ucontext_t *)uc, pc);\n"
    "#ifdef M_FN_ENDS\n"
    "    uintptr_t lo = (uintptr_t)__start_m_fn, hi = (uintptr_t)__stop_m_fn;\n"
    "#else\n"
    "    uintptr_t lo = UINTPTR_MAX, hi = 0;\n"
    "    for (size_t i = 0; i < M_NFNS; i++) { lo = m_fns[i].at < lo ? m_fns[i].at : lo; hi = m_fns[i].at > hi ? m_fns[i].at : hi; }\n"
    "    hi += 65536;\n"
    "#endif\n"
    "    long f = m_fn_at(pc, lo, hi);\n"
    "    m_trap(7, f < 0 ? \"the stack is full\\n\" : m_fns[f].text);\n"
    "}\n"
    "#ifdef __GNUC__\n"
    "__attribute__((constructor)) static void m_stack_guard(void) {\n"
    "    static char alt[16384];\n" // (a signal for the end of a stack runs on its own)
    "    char here; stack_t ss = {.ss_sp = alt, .ss_size = sizeof(alt)};\n"
    "    m_stack_find((uintptr_t)&here); /* the stack's end, found while it is near its top */\n"
    "    if (sigaltstack(&ss, NULL) != 0) return;\n"
    "    struct sigaction sa = {0};\n"
    "    sa.sa_sigaction = m_stack_fault; sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;\n"
    "    sigemptyset(&sa.sa_mask);\n"
    "    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGBUS, &sa, NULL);\n"
    "}\n"
    "#endif\n";

static void emit_c_string(FILE *out, const char *s)
{
    fputc('"', out);
    for (; *s; s++)
    {
        unsigned char c = (unsigned char)*s;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == ' ' || c == ':' || c == '.' || c == '/' || c == '(' || c == ')' || c == '_' ||
            c == '-' || c == '\'' || c == ',')
        {
            fputc(c, out);
        }
        else
        {
            fprintf(out, "\\%03o", c);
        }
    }
    fputc('"', out);
}

// ---- which functions grow the stack: those with a call that is not a tail call into their own
// cycle of the call graph (Tarjan's components).
typedef struct
{
    const MirProgram *p;
    uint32_t *index, *low, *comp, *stack, next, nstack, ncomp;
    uint8_t *on;
} Scc;

static void scc_visit(Scc *s, uint32_t v)
{
    s->index[v] = s->low[v] = ++s->next;
    s->stack[s->nstack++] = v;
    s->on[v] = 1;
    const MirFunc *f = &s->p->funcs[v];
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        uint16_t op = f->code[pc].op;
        if (op != MIR_call && op != MIR_callg)
        {
            continue;
        }
        uint32_t t = (uint32_t)f->code[pc].k;
        if (!s->index[t])
        {
            scc_visit(s, t);
            s->low[v] = s->low[t] < s->low[v] ? s->low[t] : s->low[v];
        }
        else if (s->on[t])
        {
            s->low[v] = s->index[t] < s->low[v] ? s->index[t] : s->low[v];
        }
    }
    if (s->low[v] == s->index[v])
    {
        uint32_t t;
        do
        {
            t = s->stack[--s->nstack];
            s->on[t] = 0;
            s->comp[t] = s->ncomp;
        } while (t != v);
        s->ncomp++;
    }
}

typedef struct
{
    uint32_t from, to;
    uint8_t tail;
    uint8_t cycle; // the callee is in the caller's call cycle
} CallEdge;

// The functions that check the stack, and how the others are told apart: `grows[v]` is 1 for a
// function with a call (not a tail call) into its own cycle of the call graph; `*edges` are all its
// calls (the caller frees them).
static uint8_t *stack_growers(const MirProgram *p, CallEdge **edges, uint32_t *nedges)
{
    uint32_t n = p->nfuncs ? p->nfuncs : 1;
    Scc s = {p, calloc(n, 4), calloc(n, 4), calloc(n, 4), calloc(n, 4), 0, 0, 0, calloc(n, 1)};
    uint8_t *grows = calloc(n, 1);
    uint32_t ecap = 16;
    *edges = malloc(ecap * sizeof(CallEdge));
    *nedges = 0;
    for (uint32_t v = 0; v < p->nfuncs; v++)
    {
        if (!s.index[v])
        {
            scc_visit(&s, v);
        }
    }
    for (uint32_t v = 0; v < p->nfuncs; v++)
    {
        const MirFunc *f = &p->funcs[v];
        uint32_t npend = 0;
        for (uint32_t pc = 0; pc < f->len; pc++)
        {
            const MirInst *i = &f->code[pc];
            if (i->op == MIR_arg)
            {
                npend++;
                continue;
            }
            if (i->op == MIR_sys || i->op == MIR_trap_str)
            {
                npend = 0;
                continue;
            }
            if (i->op != MIR_call && i->op != MIR_callg)
            {
                continue;
            }
            int tail = 0; // (as emit_fn decides it)
            uint32_t j = pc + 1;
            if (i->op == MIR_call && i->b == 1 && npend == f->nargs && j < f->len &&
                f->code[j].op == MIR_move && f->code[j].d == 0 && f->code[j].a == i->d)
            {
                j++;
                tail =
                    j == f->len || (f->code[j].op == MIR_jump && (uint32_t)f->code[j].k == f->len);
            }
            npend = 0;
            grows[v] |= !tail && s.comp[v] == s.comp[(uint32_t)i->k];
            if (*nedges == ecap)
            {
                ecap *= 2;
                *edges = realloc(*edges, ecap * sizeof(CallEdge));
            }
            (*edges)[(*nedges)++] = (CallEdge){v, (uint32_t)i->k, (uint8_t)tail,
                                           (uint8_t)(s.comp[v] == s.comp[(uint32_t)i->k])};
        }
    }
    free(s.index);
    free(s.low);
    free(s.comp);
    free(s.stack);
    free(s.on);
    return grows;
}

// ---- which of those drop the check (PERF-13, as v2's C: backend/c/emit.c stack_guards). The end of
// the stack is a guard page then; a handler on its own stack (sigaltstack) names the function by the
// code position of the fault. A function that grows the stack needs no check when what it uses
// until the next check (its frame, and the callees that do not check) fits in STACK_HW_MAX. What
// the C compiler makes of a frame is not known here: `own` is an estimate from above (the text's
// instructions, the frame's bytes twice, a jump buffer for each boundary); an overestimate only
// keeps a check.
#define STACK_HW_MAX (256u << 10)   // a function needing no more than this until the next check has none
#define STACK_NEED_CAP (3u << 20)   // (a wrong estimate never takes all of the stack)
#define STACK_PROBE_MIN 256u        // from this frame, a function with no check probes the stack
#define STACK_PROBE_MAX 32768u      // (never further down than a kernel lets a read go)

typedef struct
{
    uint8_t *check; // per function: it writes the check (a call cycle, and what it needs is large)
    uint32_t *probe;
    int hardware;   // some function has none: the guard and the handler are written
} StackPlan;

static StackPlan stack_plan_of(const MirProgram *p, const uint8_t *grows, const CallEdge *edges,
                               uint32_t nedges)
{
    uint32_t n = p->nfuncs ? p->nfuncs : 1;
    StackPlan sp = {calloc(n, 1), calloc(n, sizeof(uint32_t)), 0};
    uint64_t *own = calloc(n, sizeof(uint64_t)), *need = calloc(n, sizeof(uint64_t));
    for (uint32_t v = 0; v < p->nfuncs; v++)
    {
        const MirFunc *f = &p->funcs[v];
        uint64_t jb = 0;
        for (uint32_t pc = 0; pc < f->len; pc++)
        {
            jb += f->code[pc].op == MIR_callg ? 512 : 0;
        }
        own[v] = 512 + 8 * (uint64_t)f->len + 2 * (uint64_t)f->nframe + jb;
        need[v] = own[v];
    }
    // callees first as far as the order allows; a loop of tail calls shares the largest among them
    for (uint32_t round = 0, changed = 1; changed && round < 2 * n + 4; round++)
    {
        changed = 0;
        for (uint32_t e = 0; e < nedges; e++)
        {
            const CallEdge *c = &edges[e];
            uint64_t below = grows[c->to] ? own[c->to] : need[c->to];
            uint64_t w = c->tail ? below : own[c->from] + below;
            w = w > STACK_NEED_CAP ? STACK_NEED_CAP : w;
            if (w > need[c->from])
            {
                need[c->from] = w;
                changed = 1;
            }
        }
    }
    for (uint32_t v = 0; v < p->nfuncs; v++)
    {
        int drop = grows[v] && need[v] <= STACK_HW_MAX;
        sp.check[v] = grows[v] && !drop;
        sp.hardware |= drop;
    }
    for (uint32_t v = 0; v < p->nfuncs && sp.hardware; v++)
    {
        uint32_t fr = p->funcs[v].nframe;
        sp.probe[v] = !sp.check[v] && fr >= STACK_PROBE_MIN ? (fr < STACK_PROBE_MAX ? fr : STACK_PROBE_MAX) : 0;
    }
    free(own);
    free(need);
    return sp;
}

// The naming rule of panic.stack, the same in every backend (docs/issues.md PERF-13): the message
// names the function that checks the stack in the plan of the machine-code backend (the callee of
// a call that is not a tail call inside a cycle of the call graph), not the leaf the stack ended in.
// A function that does not check takes the name of the first one (in index order) that reaches it
// through calls that do not check; if none does, its own. (`edges` are grouped by caller.)
static uint32_t *stack_owners(const MirProgram *p, const CallEdge *edges, uint32_t nedges)
{
    uint32_t n = p->nfuncs ? p->nfuncs : 1;
    uint32_t *owner = malloc(n * sizeof(uint32_t)), *queue = malloc(n * sizeof(uint32_t));
    uint32_t *first = calloc(n + 2, sizeof(uint32_t));
    uint8_t *check = calloc(n, 1), *seen = calloc(n, 1);
    for (uint32_t e = 0; e < nedges; e++)
    {
        first[edges[e].from + 1]++;
        check[edges[e].to] |= !edges[e].tail && edges[e].cycle;
    }
    for (uint32_t v = 0; v < n; v++)
    {
        first[v + 1] += first[v];
        owner[v] = v;
    }
    for (uint32_t g = 0; g < p->nfuncs; g++)
    {
        if (!check[g])
        {
            continue;
        }
        uint32_t head = 0, tail = 0;
        seen[g] = 1;
        queue[tail++] = g;
        while (head < tail)
        {
            uint32_t f = queue[head++];
            for (uint32_t e = first[f]; e < first[f + 1]; e++)
            {
                uint32_t to = edges[e].to;
                if (!seen[to] && !check[to])
                {
                    seen[to] = 1;
                    owner[to] = g;
                    queue[tail++] = to;
                }
            }
        }
    }
    free(queue);
    free(first);
    free(check);
    free(seen);
    return owner;
}

// The functions' addresses and what each says when the stack ends in it, then the handler: a
// signal on the end of the stack, on its own stack, finds the function by the code position (the
// nearest address below it, in the section m_fn that holds the program's functions) and stops the
// program as m_stack_low does. A position outside them (the runtime's) has no name.
static void emit_stack_handler(FILE *out, const MirProgram *p, const char *const *texts,
                               const uint8_t *twin)
{
    fputs("\n#include <signal.h>\n#include <ucontext.h>\n"
          "static const struct { uintptr_t at; const char *text; } m_fns[] = {\n",
          out);
    for (uint32_t v = 0; v < p->nfuncs; v++)
    {
        if (texts[v])
        {
            fprintf(out, "    {(uintptr_t)&f%u, ", v);
            emit_c_string(out, texts[v]);
            fputs("},\n", out);
            if (twin[v])
            {
                fprintf(out, "    {(uintptr_t)&m2_f%u, ", v);
                emit_c_string(out, texts[v]);
                fputs("},\n", out);
            }
        }
    }
    fputs(stack_handler_text, out);
}

void mir_emit_c_program(FILE *out, const MirProgram *p)
{
    fputs("// Generated by modal3 from MIR. Do not edit.\n", out);
    fputs(runtime_text, out);
    int guarded = 0;
    for (uint32_t i = 0; i < p->nfuncs && !guarded; i++)
    {
        for (uint32_t pc = 0; pc < p->funcs[i].len; pc++)
        {
            guarded |= p->funcs[i].code[pc].op == MIR_callg;
        }
    }
    fputs(sys_text, out);
    fputs(guarded ? trap_guard_text : trap_text, out);
    fprintf(out, "static uint8_t m_data[%u] = {", p->data_len ? p->data_len : 1);
    for (uint32_t i = 0; i < p->data_init; i++)
    {
        fprintf(out, "%s%u,", i % 24 ? "" : "\n", p->data[i]);
    }
    fputs("};\n", out);
    fprintf(out, "static uint8_t m_bss[%u];\n", p->bss_len ? p->bss_len : 1);
    fputs("static const char *const m_msgs[] = {", out);
    for (uint32_t i = 0; i < p->nmsgs; i++)
    {
        emit_c_string(out, p->msgs[i]);
        fputs(",", out);
    }
    fputs("0};\nstatic const uint8_t m_kinds[] = {", out);
    for (uint32_t i = 0; i < p->nmsgs; i++)
    {
        fprintf(out, "%u,", p->kinds ? p->kinds[i] : 0);
    }
    fputs("0};\n", out);
    fputs(stack_text, out);
    for (uint32_t i = 0; i < p->nfuncs; i++)
    {
        fprintf(out, "static uint64_t f%u(", i);
        emit_params(out, &p->funcs[i], 0);
        fputs(";\n", out);
    }
    fputc('\n', out);
    // the put methods the program's `out` is written through (m_put[k] is function k)
    {
        uint8_t *sunk = calloc(p->nfuncs ? p->nfuncs : 1, 1);
        int any = 0;
        for (uint32_t i = 0; i < p->nfuncs; i++)
        {
            for (uint32_t pc = 0; pc < p->funcs[i].len; pc++)
            {
                uint16_t op = p->funcs[i].code[pc].op;
                if (op == MIR_sk_ch || op == MIR_sk_uint || op == MIR_sk_int || op == MIR_sk_bool ||
                    op == MIR_sk_str)
                {
                    sunk[p->funcs[i].code[pc].k] = 1;
                    any = 1;
                }
            }
        }
        for (uint32_t i = 0; i < p->nfuncs; i++) // (an adapter: bytes, not words)
        {
            if (sunk[i])
            {
                fprintf(out, "static void m_put%u(int64_t o, uint8_t b) { f%u(o, b); }\n", i, i);
            }
        }
        fputs("static const m_sink m_put[] = {", out);
        for (uint32_t i = 0; i < p->nfuncs; i++)
        {
            if (sunk[i])
            {
                fprintf(out, "[%u] = m_put%u,", i, i);
            }
        }
        fputs(any ? "};\n" : "0};\n", out);
        free(sunk);
    }
    emit_ops(out, 0);
    emit_ops(out, 1);
    CallEdge *edges;
    uint32_t nedges;
    uint8_t *grows = stack_growers(p, &edges, &nedges);
    StackPlan sp = stack_plan_of(p, grows, edges, nedges);
    uint32_t *owner = sp.hardware ? stack_owners(p, edges, nedges) : NULL;
    free(edges);
    const char *fn_attr = sp.hardware ? "M_FN " : "";
    uint8_t *twin = calloc(p->nfuncs ? p->nfuncs : 1, 1);
    for (uint32_t i = 0; i < p->nfuncs; i++)
    {
        const MirFunc *f = &p->funcs[i];
        FnPlan plan = {sp.check[i], sp.probe[i]};
        char name[24], twin_name[28];
        snprintf(name, sizeof(name), "f%u", i);
        snprintf(twin_name, sizeof(twin_name), "m2_f%u", i);
        int recursive = 0;
        for (uint32_t pc = 0; pc < f->len; pc++)
        {
            recursive |= f->code[pc].op == MIR_call && (uint32_t)f->code[pc].k == i;
        }
        // (a function the C compiler may inline; the entry and the init stay out of line)
        char storage[96];
        int inl = !(i == p->entry || i == p->init);
        if (recursive && inl)
        {
            // A recursion is entered at the same place again and again: its entry sits on a
            // 32-byte boundary, so how fast it runs does not depend on where the linker put it
            // (a 3-4% swing on perf_fib_loop at -O1, where gcc does not align functions).
            snprintf(storage, sizeof(storage), "static inline __attribute__((aligned(32))) %s",
                     fn_attr);
        }
        else
        {
            snprintf(storage, sizeof(storage), "%s%s", inl ? "static inline " : "static ", fn_attr);
        }
        twin[i] = (uint8_t)recursive;
        if (recursive)
        {
            fprintf(out, "%suint64_t %s(", storage, twin_name);
            emit_params(out, f, 0);
            fputs(";\n", out);
            emit_fn(out, f, name, storage, i, twin_name, 0, plan);
            fputc('\n', out);
            // (the twin is entered from f: one check serves both)
            FnPlan tplan = {plan.check && f->nframe > 4096, plan.probe};
            emit_fn(out, f, twin_name, storage, i, name, 0, tplan);
        }
        else
        {
            emit_fn(out, f, name, storage, UINT32_MAX, "", 0, plan);
        }
        fputc('\n', out);
    }
    if (sp.hardware)
    {
        const char **texts = calloc(p->nfuncs ? p->nfuncs : 1, sizeof(char *));
        for (uint32_t i = 0; i < p->nfuncs; i++)
        {
            const MirFunc *f = &p->funcs[owner[i]];
            for (uint32_t pc = 0; pc < f->len; pc++)
            {
                if (f->code[pc].op == MIR_stack)
                {
                    texts[i] = p->msgs[f->code[pc].k];
                    break;
                }
            }
        }
        emit_stack_handler(out, p, texts, twin);
        free(texts);
    }
    free(twin);
    free(owner);
    free(grows);
    free(sp.check);
    free(sp.probe);
    fputs("\nint main(void)\n{\n", out);
    if (p->init != UINT32_MAX)
    {
        fprintf(out, "    f%u();\n", p->init);
    }
    fprintf(out, "    int status = (int)f%u();\n    mrt_flush();\n    return status;\n}\n",
            p->entry);
}
