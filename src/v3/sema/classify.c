// classify.c (v3): which parts of the language a program uses that the checker does not cover yet,
// read from the tree (not from the text). check_diff.sh counts a program that has any as "out".
#include "v3/base/diag.h"
#include "v3/sema/check.h"

#include <stdio.h>
#include <string.h>

typedef struct
{
    const Unit *u;
    uint32_t mask;
    const Node *skip; // the function literal of a top-level `name := (...) T { }`: a declaration
} Classify;

static unsigned visit(const Node *n, unsigned depth, void *ctx)
{
    Classify *c = ctx;
    switch (n->kind)
    {
    case AST_FieldDecl:
    case AST_Define:
    {
        Node *value = n->kind == AST_Define       ? n->Define.value
                      : (n->flags & AST_F_PLACED) ? NULL
                                                  : n->FieldDecl.init;
        if (depth == 1 && value && value->kind == AST_FnLit)
        {
            c->skip = value;
        }
        break;
    }
    case AST_TypeArray:
        break;
    case AST_TypeExpr:
        c->mask |= OUT_TYPEFNS;
        break;
    default:
        break;
    }
    return 0;
}

uint32_t classify_set(const ModuleSet *ms)
{
    uint32_t mask = 0;
    for (uint32_t i = 0; i < ms->mods.len; i++)
    {
        const Mod *m = ms->mods.data[i];
        if (m->in_std || m->broken || !m->unit.root)
        {
            continue;
        }
        Classify c = {.u = &m->unit};
        ast_walk(m->unit.root, visit, &c);
        mask |= c.mask;
    }
    return mask;
}

static void classify_write(FILE *to, uint32_t mask)
{
    static const char *const names[OUT__COUNT] = {
#define X(id, name) [OUT_##id##_BIT_] = name,
        CHECK_OUT(X)
#undef X
    };
    int any = 0;
    for (unsigned b = 0; b < OUT__COUNT; b++)
    {
        if (mask >> b & 1)
        {
            fprintf(to, "%s%s", any++ ? " " : "", names[b]);
        }
    }
    fprintf(to, "%s\n", any ? "" : "-");
}

void classify_print(uint32_t mask)
{
    classify_write(stdout, mask);
}

int classify_left(uint32_t mask)
{
    mask &= ~(uint32_t)OUT_ORACLE;
    if (mask && !diag_count())
    {
        fprintf(stderr, "modal3: checked only in part: the program uses what the check does not cover yet: ");
        classify_write(stderr, mask);
    }
    return mask != 0;
}
