// ast.c (v3): node construction and the generic walk, over the tables from defs/ast.def.
#include "v3/ast/ast.h"
#include "v3/base/region.h"

#include <stddef.h>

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

#define NODE_CHUNK ((size_t)1 << 20)
_Thread_local char *node_chunk_at, *node_chunk_end;

void node_chunk_refill(size_t size)
{
    (void)size; // (a node is a few dozen bytes: a chunk always holds it)
    node_chunk_at = region_alloc(&regions[REGION_PARSE], NODE_CHUNK, _Alignof(Node));
    node_chunk_end = node_chunk_at + NODE_CHUNK;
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
