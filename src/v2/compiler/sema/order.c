// order.c (v2): the order an expression runs in, and when it shows (study §1.3, R89).
#include "v2/compiler/sema/order.h"
#include "v2/compiler/sema/types.h"

int order_boxes = 1;

// A module-level name nothing writes to (a variable's declaration says its type first).
static int never_written(SymId s)
{
    const AstNode *decl = NODE(&cx.units[SYM(s)->unit], SYM(s)->decl);
    return SYM(s)->kind == SYM_CONST && !(decl->kind == AST_FIELD_DECL && (decl->flags & AST_F_MUT));
}

int order_place_effects(const Unit *u, NodeId id)
{
    const AstNode *n = NODE(u, id);
    switch (n->kind)
    {
    case AST_IDENT:
        return 0;
    case AST_PAREN_GROUP:
        return order_place_effects(u, n->a);
    case AST_SELECTOR:
        return type_kind(u->types[n->a]) == T_PTR ? order_effects(u, n->a) : order_place_effects(u, n->a);
    case AST_INDEX:
        return (n->aux & INDEX_SAFE ? 0 : ORDER_STOPS) | order_effects(u, n->b) |
               (type_kind(u->types[n->a]) == T_ARRAY ? order_place_effects(u, n->a) : order_effects(u, n->a));
    case AST_UNARY_OP:
        return TOK(u, n->tok)->kind == TOK_STAR ? order_effects(u, n->a) : order_effects(u, id);
    default:
        return order_effects(u, id);
    }
}

int order_shows(int l, int r)
{
    return ((l & ORDER_CALLS) && r) || ((r & ORDER_CALLS) && l) || ((l & ORDER_STOPS) && (r & ORDER_STOPS));
}

int order_effects(const Unit *u, NodeId id)
{
    if (!id)
    {
        return 0;
    }
    const AstNode *n = NODE(u, id);
    switch (n->kind)
    {
    case AST_IDENT: // (a struct local's fields are read through its address)
        return (u->refs[id] ? !never_written(u->refs[id]) : order_boxes || type_kind(u->types[id]) == T_STRUCT) ? ORDER_READS : 0;
    case AST_NUMBER_LIT:
    case AST_STRING_LIT:
    case AST_SITE:
    case AST_SIDE:
    case AST_TYPE_EXPR:
    case AST_FN_LIT:
        return 0;
    case AST_CALL:
        if (sema_primitive(u, id) == PRIM_CONVERT) // u64(x): x's own
        {
            return order_effects(u, n->b);
        }
        return ORDER_CALLS | ORDER_STOPS;
    case AST_BIN_OP:
    {
        int stops = TOK(u, n->tok)->kind == TOK_SLASH && NODE(u, n->b)->kind != AST_NUMBER_LIT ? ORDER_STOPS : 0;
        return stops | order_effects(u, n->a) | order_effects(u, n->b);
    }
    case AST_INDEX:
        return ORDER_READS | (n->aux & INDEX_SAFE ? 0 : ORDER_STOPS) | order_effects(u, n->a) | order_effects(u, n->b);
    case AST_SELECTOR:
        return ORDER_READS | order_effects(u, n->a);
    case AST_UNARY_OP:
        if (TOK(u, n->tok)->kind == TOK_AMP) // an address: the place is not read
        {
            return order_place_effects(u, n->a);
        }
        return (TOK(u, n->tok)->kind == TOK_STAR ? ORDER_READS : 0) | order_effects(u, n->a);
    case AST_PAREN_GROUP:
    case AST_FIELD_INIT:
        return order_effects(u, n->a);
    case AST_STRUCT_LIT:
    {
        int all = 0;
        for (NodeId f = n->a; f; f = NEXT(u, f))
        {
            all |= order_effects(u, f);
        }
        return all;
    }
    default:
        return ORDER_CALLS | ORDER_STOPS;
    }
}

// Adds a part of the place that is computed once.
static uint32_t hold(NodeId id, NodeId out[ORDER_HELD], uint32_t n)
{
    if (n < ORDER_HELD)
    {
        out[n] = id;
    }
    return n + 1;
}

static uint32_t held_in(const Unit *u, NodeId id, NodeId out[ORDER_HELD], int *moves);

// `xs[i]`: what xs holds, then i. *moves: the array is found through memory a call can write (an
// address and a length that are not a local's).
static uint32_t held_index(const Unit *u, const AstNode *n, NodeId out[ORDER_HELD], int *moves)
{
    uint32_t held = held_in(u, n->a, out, moves);
    NodeId base = n->a;
    while (NODE(u, base)->kind == AST_PAREN_GROUP)
    {
        base = NODE(u, base)->a;
    }
    int kind = NODE(u, base)->kind;
    *moves |= type_is_slice(u->types[base]) && (kind == AST_SELECTOR || kind == AST_INDEX || kind == AST_UNARY_OP ||
                                                (kind == AST_IDENT && u->refs[base]));
    return hold(n->b, out, held);
}

// The parts of `id`, where a place starts, that are computed once, from the left.
static uint32_t held_in(const Unit *u, NodeId id, NodeId out[ORDER_HELD], int *moves)
{
    const AstNode *n = NODE(u, id);
    if (type_kind(u->types[id]) == T_PTR) // the place is what it refers to, whatever is done to it after
    {
        return hold(id, out, 0);
    }
    switch (n->kind)
    {
    case AST_IDENT:
        return 0;
    case AST_PAREN_GROUP:
    case AST_SELECTOR:
        return held_in(u, n->a, out, moves);
    case AST_UNARY_OP:
        return hold(TOK(u, n->tok)->kind == TOK_STAR ? n->a : id, out, 0);
    case AST_INDEX:
        return held_index(u, n, out, moves);
    default:
        return hold(id, out, 0); // a call, a match: its value
    }
}

uint32_t order_held(const Unit *u, NodeId place, NodeId value, NodeId out[ORDER_HELD])
{
    if (!(order_effects(u, value) & ORDER_CALLS))
    {
        return 0;
    }
    int moves = 0;
    const AstNode *n = NODE(u, place);
    uint32_t held = 0;
    switch (n->kind)
    {
    case AST_SELECTOR:
        held = held_in(u, n->a, out, &moves);
        break;
    case AST_INDEX:
        held = held_index(u, n, out, &moves);
        break;
    default: // a name, or `*p`: nothing in it moves
        break;
    }
    return moves ? held : 0;
}
