// emit_c.c (v3): the C emission of MIR. Each instruction of defs/mir.def becomes a `static
// inline` function whose body is the table's expression; a MIR function becomes a C function
// that calls them, one per instruction. The C compiler inlines and allocates the registers.
#include "v3/mir/mir.h"

#include <stdlib.h>

// The text of the semantics: here A, B and K are the parameters of the generated function, so
// they are not macros and the expression is printed as the table wrote it.
void mir_emit_c_prelude(FILE *out)
{
    fprintf(out, "#include <stdint.h>\n\n");
#define MIR_EMIT_RET_VAL(...) "return (" #__VA_ARGS__ ");"
#define MIR_EMIT_RET_CTL(...) "return (" #__VA_ARGS__ ") != 0;"
#define MIR_EMIT_RET_EFF(...) #__VA_ARGS__ ";"
#define MIR_EMIT_TYPE_VAL "int64_t"
#define MIR_EMIT_TYPE_CTL "int"
#define MIR_EMIT_TYPE_EFF "void"
#define MIR_INST(name, kind, d, a, b, k, fx, fold, ...)                                            \
    fprintf(out,                                                                                   \
            "static inline " MIR_EMIT_TYPE_##kind " mir_op_" #name                                 \
            "(int64_t A, int64_t B, int64_t K)\n{\n    (void)A; (void)B; (void)K;\n    "           \
            MIR_EMIT_RET_##kind(__VA_ARGS__) "\n}\n\n");
#include "v3/defs/mir.def"
#undef MIR_INST
}

void mir_emit_c(FILE *out, const MirFunc *f, const char *name)
{
    uint8_t *is_target = calloc((size_t)f->len + 1, 1);
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        if (mir_info[f->code[pc].op].role[3] == MIR_ROLE_T)
        {
            is_target[f->code[pc].k] = 1;
        }
    }
    fprintf(out, "int64_t %s(const int64_t *args)\n{\n", name);
    for (uint32_t r = 0; r < f->nregs; r++)
    {
        if (r >= 1 && r <= f->nargs)
        {
            fprintf(out, "    int64_t r%u = args[%u];\n", r, r - 1);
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
}
