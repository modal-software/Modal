// classify.c (v3): which parts of the language a program uses that the checker does not cover yet,
// read from the tree (not from the text). check_diff.sh counts a program that has any as "out".
#include "v3/sema/check.h"

#include <stdio.h>
#include <string.h>

typedef struct
{
    const Unit *u;
    uint32_t mask;
    const Node *skip; // the function literal of a top-level `name := (...) T { }`: a declaration
} Classify;

static int word_is(const Unit *u, const Node *n, const char *s)
{
    const Token *t = &u->toks[n->tok];
    return t->len == strlen(s) && memcmp(u->src + t->start, s, t->len) == 0;
}

static unsigned visit(const Node *n, unsigned depth, void *ctx)
{
    Classify *c = ctx;
    const Unit *u = c->u;
    if (n->flags & AST_F_PLACED)
    {
        c->mask |= OUT_PLACEMENT;
    }
    if (n->flags & AST_F_PATTERN)
    {
        c->mask |= OUT_CLAUSES;
    }
    switch (n->kind)
    {
    case AST_Match:
    case AST_Arm:
    case AST_Pattern:
        c->mask |= OUT_ARMS;
        break;
    case AST_TypeUnion:
        c->mask |= OUT_UNIONS;
        break;
    case AST_StructDecl:
        if (n->aux & DECL_UNION)
        {
            c->mask |= OUT_UNIONS;
        }
        break;
    case AST_Sig:
        if (n->aux & (SIG_FAILS | SIG_NIL))
        {
            c->mask |= OUT_UNIONS;
        }
        break;
    case AST_Define:
        if (n->Define.second)
        {
            c->mask |= OUT_UNIONS; // `n, e := f()`: the error side of a result
        }
        if (depth == 1 && n->Define.value && n->Define.value->kind == AST_FnLit)
        {
            c->skip = n->Define.value;
        }
        else if (depth == 1 && n->Define.value && !ast_import_root(n->Define.value))
        {
            // a module value computed by a call: the compiler runs the call (comptime)
            struct
            {
                int call;
            } has = {0};
            const Node *stack[64];
            int sp = 0;
            stack[sp++] = n->Define.value;
            while (sp)
            {
                const Node *x = stack[--sp];
                if (x->kind == AST_Call)
                {
                    has.call = 1;
                }
                const AstKindInfo *k = &ast_kinds[x->kind];
                for (unsigned s = 0; s < k->nkids; s++)
                {
                    int list = (k->is_list >> s) & 1;
                    for (const Node *ch = x->kid[s]; ch && sp < 64; ch = list ? ch->next : NULL)
                    {
                        stack[sp++] = ch;
                    }
                }
            }
            if (has.call)
            {
                c->mask |= OUT_COMPTIME_CALL;
            }
        }
        break;
    case AST_FnLit:
        if (n != c->skip)
        {
            c->mask |= OUT_FNLITS;
        }
        break;
    case AST_TypeFunc:
        c->mask |= OUT_FNLITS;
        break;
    case AST_TypeArray:
        if (!n->TypeArray.length)
        {
            c->mask |= OUT_RESULT_ARRAYS;
        }
        else if (n->TypeArray.length->kind != AST_NumberLit)
        {
            c->mask |= OUT_VIEWS; // `[n]T buf`: a length known when it runs may be memory it owns
        }
        break;
    case AST_TypePtr:
        c->mask |= OUT_VIEWS;
        break;
    case AST_Index:
        if (n->aux & (INDEX_FROM | INDEX_TO))
        {
            c->mask |= OUT_VIEWS;
        }
        break;
    case AST_UnaryOp:
        if (u->toks[n->tok].kind == TOK_AMP || u->toks[n->tok].kind == TOK_STAR)
        {
            c->mask |= OUT_VIEWS;
        }
        break;
    case AST_TypefnDecl:
    case AST_TypeApply:
    case AST_TypeExpr:
        c->mask |= OUT_TYPEFNS;
        break;
    case AST_Selector:
        if (n->Selector.target && n->Selector.target->kind == AST_Ident &&
            word_is(u, n->Selector.target, "type"))
        {
            c->mask |= OUT_TYPE_EACH;
        }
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

void classify_print(uint32_t mask)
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
            printf("%s%s", any++ ? " " : "", names[b]);
        }
    }
    printf("%s\n", any ? "" : "-");
}
