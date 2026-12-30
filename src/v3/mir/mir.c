// mir.c (v3): the instruction table as data (names, roles, effects) from defs/mir.def.
#include "v3/mir/mir.h"

#include <stdlib.h>
#include <string.h>

#define MIR_ROLE_(r) MIR_ROLE_##r
#define MIR_FX_(e) MIR_FX_##e
#define MIR_KIND_(k) MIR_KIND_##k
#define MIR_FOLD_YES 1
#define MIR_FOLD_NO 0

const MirInfo mir_info[MIR__COUNT] = {
#define MIR_INST(name, kind, d, a, b, k, fx, fold, ...)                                            \
    [MIR_##name] = {#name,                                                                         \
                    MIR_KIND_(kind),                                                               \
                    {MIR_ROLE_(d), MIR_ROLE_(a), MIR_ROLE_(b), MIR_ROLE_(k)},                      \
                    MIR_FX_(fx),                                                                   \
                    MIR_FOLD_##fold},
#include "v3/defs/mir.def"
#undef MIR_INST
};

void mir_print(FILE *out, const MirFunc *f, uint32_t number)
{
    fprintf(out, "f%u: %u given, %u bytes at r%u\n", number, f->nargs, f->nframe, f->fp);
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *i = &f->code[pc];
        const MirInfo *mi = &mir_info[i->op];
        const int32_t reg[3] = {i->d, i->a, i->b};
        fprintf(out, "%5u  %-9s", pc, mi->name);
        for (int s = 0; s < 3; s++)
        {
            mi->role[s] == MIR_ROLE_N ? fprintf(out, " %5s", "") : fprintf(out, " r%-4d", reg[s]);
        }
        mi->role[3] == MIR_ROLE_N ? fputc('\n', out) : fprintf(out, " %lld\n", (long long)i->k);
    }
}

// (by number: the first that is not below)
const MirError *mir_error(const MirError *all, uint32_t n, uint64_t number)
{
    uint32_t from = 0, to = n - 1;
    while (from < to)
    {
        uint32_t mid = from + (to - from) / 2;
        if (all[mid].number < number)
        {
            from = mid + 1;
        }
        else
        {
            to = mid;
        }
    }
    return &all[all[from].number == number ? from : n - 1];
}

char *mir_msg_text(const MirProgram *p, uint64_t k)
{
    const MirMsg *m = &p->msgs[k];
    uint32_t line = 0, col = 0;
    const char *path = m->file == MIR_NO_PLACE ? NULL : p->where(m->file, m->at, &line, &col);
    size_t n = strlen(m->what) + (path ? strlen(path) : 0) + 32;
    char *s = malloc(n);
    if (!s)
    {
        fprintf(stderr, "modal3: no memory for a message\n");
        exit(70);
    }
    path ? snprintf(s, n, "%s:%u:%u: %s\n", path, line, col, m->what) : snprintf(s, n, "%s", m->what);
    return s;
}
