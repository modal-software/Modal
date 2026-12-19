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
#define MIR_EMIT_RET_VAL(...) "return (" #__VA_ARGS__ ");"
#define MIR_EMIT_RET_CTL(...) "return (" #__VA_ARGS__ ") != 0;"
#define MIR_EMIT_RET_EFF(...) #__VA_ARGS__ ";"
#define MIR_EMIT_TYPE_VAL "int64_t"
#define MIR_EMIT_TYPE_CTL "int"
#define MIR_EMIT_TYPE_EFF "void"
#define MIR_INST(name, kind, d, a, b, k, fx, fold, ...)                                            \
    if (((MIR_FX_(fx) & MIR_FX_RT) != 0) == rt && strcmp(#name, "arg") != 0 &&                     \
        strcmp(#name, "call") != 0 && strcmp(#name, "callg") != 0)                                                                \
    {                                                                                              \
        fprintf(out, "static inline " MIR_EMIT_TYPE_##kind                                         \
                " mir_op_" #name "(int64_t A, int64_t B, int64_t K)\n{\n    (void)A; (void)B; "    \
                "(void)K;\n    " MIR_EMIT_RET_##kind(__VA_ARGS__) "\n}\n\n");                      \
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
            fprintf(out, "%sint64_t r%u", r > 1 ? ", " : "", r);
        }
        else
        {
            fprintf(out, "%sint64_t", r > 1 ? ", " : "");
        }
    }
    fprintf(out, "%s)", f->nargs ? "" : "void");
}

// Which registers may hold an address into the function's own frame: what is made from `fp`, what
// is read from memory (it may be an address stored there), and what a call gives back when an
// argument was one. Not looking at the order of the code, so it errs to the safe side.
static void frame_taint(const MirFunc *f, uint8_t *t)
{
    if (!f->nframe)
    {
        return;
    }
    t[f->fp] = 1;
    for (int changed = 1; changed;)
    {
        changed = 0;
        int pending = 0; // an argument since the last call is tainted
        for (uint32_t pc = 0; pc < f->len; pc++)
        {
            const MirInst *i = &f->code[pc];
            const MirInfo *info = &mir_info[i->op];
            if (i->op == MIR_arg)
            {
                pending |= t[i->a];
                continue;
            }
            int taint = 0;
            if (i->op == MIR_call || i->op == MIR_callg)
            {
                taint = pending || (i->op == MIR_callg && t[i->a]);
                pending = 0;
            }
            else
            {
                taint = (info->role[1] == MIR_ROLE_R && t[i->a]) ||
                        (info->role[2] == MIR_ROLE_R && t[i->b]) || (info->fx & MIR_FX_MEMR);
            }
            if (info->role[0] == MIR_ROLE_W && taint && !t[i->d])
            {
                t[i->d] = 1;
                changed = 1;
            }
        }
    }
}

static void emit_fn(FILE *out, const MirFunc *f, const char *name, const char *storage,
                    uint32_t self, const char *callee_self, int by_pointer)
{
    uint8_t *is_target = calloc((size_t)f->len + 1, 1);
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        if (mir_info[f->code[pc].op].role[3] == MIR_ROLE_T)
        {
            is_target[f->code[pc].k] = 1;
        }
    }
    fprintf(out, "%sint64_t %s(", storage, name);
    if (by_pointer) // the stand-alone function of X1 takes its arguments as an array
    {
        fputs("const int64_t *args)", out);
    }
    else
    {
        emit_params(out, f, 1);
    }
    fputs("\n{\n", out);
    const MirInst *pend[64]; // the `arg`s since the last call: the lowering emits them in a row
    uint32_t npend = 0;
    uint8_t *taint = calloc((size_t)f->nregs + 1, 1);
    frame_taint(f, taint);
    if (f->nframe)
    {
        fprintf(out, "    uint8_t fr[%u] __attribute__((aligned(16)));\n", f->nframe);
    }
    for (uint32_t r = 0; r < f->nregs; r++)
    {
        if (r >= 1 && r <= f->nargs)
        {
            if (by_pointer)
            {
                fprintf(out, "    int64_t r%u = args[%u];\n", r, r - 1);
            }
            continue;
        }
        if (f->nframe && r == f->fp)
        {
            fprintf(out, "    int64_t r%u = (int64_t)(uintptr_t)fr;\n", r);
        }
        else
        {
            fprintf(out, "    int64_t r%u = 0;\n", r);
        }
    }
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
        if (i->op == MIR_callg) // a boundary: a stop below comes back here with its kind
        {
            fprintf(out, "    { jmp_buf jb; jmp_buf *outer = m_jb; m_jb = &jb;\n      if (!setjmp(jb)) r%d = f%u(", i->d,
                    (unsigned)i->k);
            for (uint32_t n = 0; n < npend; n++)
            {
                fprintf(out, "%sr%d", n ? ", " : "", pend[n]->a);
            }
            fprintf(out, ");\n      else { r%d = 0; *(int64_t *)(uintptr_t)r%d = (int64_t)m_panic; }\n"
                         "      m_jb = outer; }\n",
                    i->d, i->a);
            npend = 0;
            continue;
        }
        if (i->op == MIR_call)
        {
            // A tail call: the result goes straight to r0 and the function ends. Modal's loops
            // are recursion, so it must not grow the stack (M_TAIL is musttail). Only with the
            // same prototype, and no argument that may point into this function's frame (frame_taint).
            uint32_t j = pc + 1;
            int tail = 0;
            int own = 0; // an argument that may point into this function's frame
            for (uint32_t n = 0; n < npend; n++)
            {
                own |= taint[pend[n]->a];
            }
            if (!by_pointer && !own && npend == f->nargs && j < f->len &&
                f->code[j].op == MIR_move && f->code[j].d == 0 && f->code[j].a == i->d &&
                !is_target[j])
            {
                j++;
                tail =
                    j == f->len || (f->code[j].op == MIR_jump && (uint32_t)f->code[j].k == f->len &&
                                    j + 1 == f->len && !is_target[j]);
            }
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
        else
        {
            fprintf(out, "    if (mir_op_%s(%s, %s, 0)) goto L%lld;\n", info->name, a, b,
                    (long long)i->k);
        }
    }
    fprintf(out, "    return r0;\n}\n");
    free(is_target);
    free(taint);
}

void mir_emit_c(FILE *out, const MirFunc *f, const char *name)
{
    emit_fn(out, f, name, "", UINT32_MAX, "", 1);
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
static const char trap_text[] =
    "static void m_trap(uint64_t k, const char *m) __attribute__((noreturn));\n"
    "static void m_trap(uint64_t k, const char *m)\n{\n    (void)k;\n    mrt_flush();\n"
    "    mrt_out(2, (const uint8_t *)m, strlen(m));\n    exit(1);\n}\n\n";
static const char trap_guard_text[] =
    "#include <setjmp.h>\n"
    "static jmp_buf *m_jb;\nstatic uint64_t m_panic;\n"
    "static void m_trap(uint64_t k, const char *m) __attribute__((noreturn));\n"
    "static void m_trap(uint64_t k, const char *m)\n{\n"
    "    if (m_jb) { m_panic = k; longjmp(*m_jb, 1); }\n    mrt_flush();\n"
    "    mrt_out(2, (const uint8_t *)m, strlen(m));\n    exit(1);\n}\n\n";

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
    for (uint32_t i = 0; i < p->nfuncs; i++)
    {
        fprintf(out, "static int64_t f%u(", i);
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
                if (op == MIR_sk_ch || op == MIR_sk_uint || op == MIR_sk_int ||
                    op == MIR_sk_bool || op == MIR_sk_str)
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
    for (uint32_t i = 0; i < p->nfuncs; i++)
    {
        const MirFunc *f = &p->funcs[i];
        char name[24], twin[28];
        snprintf(name, sizeof(name), "f%u", i);
        snprintf(twin, sizeof(twin), "m2_f%u", i);
        int recursive = 0;
        for (uint32_t pc = 0; pc < f->len; pc++)
        {
            recursive |= f->code[pc].op == MIR_call && (uint32_t)f->code[pc].k == i;
        }
        // (a function the C compiler may inline; the entry and the init stay out of line)
        const char *storage = i == p->entry || i == p->init ? "static " : "static inline ";
        if (recursive)
        {
            fprintf(out, "%sint64_t %s(", storage, twin);
            emit_params(out, f, 0);
            fputs(";\n", out);
            emit_fn(out, f, name, storage, i, twin, 0);
            fputc('\n', out);
            emit_fn(out, f, twin, storage, i, name, 0);
        }
        else
        {
            emit_fn(out, f, name, storage, UINT32_MAX, "", 0);
        }
        fputc('\n', out);
    }
    fputs("\nint main(void)\n{\n", out);
    if (p->init != UINT32_MAX)
    {
        fprintf(out, "    f%u();\n", p->init);
    }
    fprintf(out, "    int status = (int)f%u();\n    mrt_flush();\n    return status;\n}\n",
            p->entry);
}
