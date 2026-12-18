// ast.c (v3): node construction and the generic walk, over the tables from defs/ast.def.
#include "v3/ast/ast.h"
#include "v3/base/region.h"

const AstKindInfo ast_kinds[AST__COUNT] = {
#define NODE(name, printed, style, shown, k0, n0, k1, n1)                                          \
    [AST_##name] = {#name,                                                                         \
                    printed,                                                                       \
                    AST_STYLE_##style,                                                             \
                    (shown),                                                                       \
                    KID_COUNT_##k0 + KID_COUNT_##k1,                                               \
                    KID_LIST_##k0 | (KID_LIST_##k1 << 1)},
#include "v3/defs/ast.def"
#undef NODE
};

const char *const ast_flag_printed[AST_F__COUNT] = {
#define FLAG(name, printed) [AST_F_##name##_BIT_] = printed,
#include "v3/defs/ast.def"
#undef FLAG
};

Node *node_make(AstKind kind, uint32_t tok, Node *kid0, Node *kid1)
{
    Node *n = REGION_ZNEW(&regions[REGION_PARSE], Node, 1);
    n->kind = (uint8_t)kind;
    n->tok = tok;
    n->kid[0] = kid0;
    n->kid[1] = kid1;
    return n;
}

static void walk(const Node *n, unsigned depth, AstVisit visit, void *ctx)
{
    unsigned skip = visit(n, depth, ctx);
    const AstKindInfo *k = &ast_kinds[n->kind];
    for (unsigned slot = 0; slot < k->nkids; slot++)
    {
        if (skip & (1u << slot))
        {
            continue;
        }
        int list = (k->is_list >> slot) & 1;
        for (const Node *c = n->kid[slot]; c; c = list ? c->next : NULL)
        {
            walk(c, depth + 1, visit, ctx);
        }
    }
}

void ast_walk(const Node *root, AstVisit visit, void *ctx)
{
    if (root)
    {
        walk(root, 0, visit, ctx);
    }
}

Node *ast_import_root(Node *expr)
{
    while (expr)
    {
        switch (expr->kind)
        {
        case AST_Import:
            return expr;
        case AST_Selector:
        case AST_ImportAll:
        case AST_ImportPick:
            expr = expr->kid[0]; // target, chain, chain
            break;
        default:
            return NULL;
        }
    }
    return NULL;
}
