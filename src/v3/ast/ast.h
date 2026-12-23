// ast.h (v3): the syntax tree. The kinds, the node struct's named children, the constructors and
// the table the walk and the printer read are all generated from defs/ast.def.
#ifndef MODAL_V3_AST_H
#define MODAL_V3_AST_H

#include "v3/syntax/token.h"

#include <stddef.h>

typedef enum
{
#define NODE(name, printed, style, shown, k0, n0, k1, n1) AST_##name,
#include "v3/defs/ast.def"
#undef NODE
    AST__COUNT,
} AstKind;

enum
{
#define FLAG(name, printed) AST_F_##name##_BIT_,
#include "v3/defs/ast.def"
#undef FLAG
    AST_F__COUNT,
};

enum
{
#define FLAG(name, printed) AST_F_##name = 1u << AST_F_##name##_BIT_,
#include "v3/defs/ast.def"
#undef FLAG
};
_Static_assert(AST_F__COUNT <= 8, "Node.flags is 8 bits");

// What --ast may descend into (the `shown` column).
enum
{
    S0 = 1,
    S1 = 2,
};

// What `aux` holds, by kind (the numbers are the same as v2's, so the trees compare).
enum
{
    // Param with AST_F_PATTERN, and Pattern: how the literal reads
    PAT_NEG = 1u << 0,    // the literal (or the range's low end) is negative
    PAT_RANGE = 1u << 1,  // `lo..hi`, both ends included
    PAT_NEG_HI = 1u << 2, // the high end is negative
    PAT_OPEN = 1u << 3,   // `lo..`: no high end
    PAT_TEXT = 1u << 4,   // a string literal
    PAT_ANY = 1u << 5,    // `_`: every value
    PAT_NAME = 1u << 6,   // an existing name: equal to its value
    PAT_ENDS = 1u << 7,   // a range with a name at an end: lo, hi are expressions
    PAT_COND = 1u << 8,   // a condition: the arm is taken when it is true
};
// StructDecl: a union (`a: A, B, nil`); the low byte is where nil is, plus 1
#define DECL_UNION 0x8000u
#define MAX_SIDES 60
#define SIG_FAILS 1  // Sig: the result is `T, error`
#define SIG_NIL 2    // Sig: the result is `T, nil`
#define INDEX_FROM 2 // Index: `xs[a..]`
#define INDEX_TO 4   // Index: `xs[..b]`
#define FIELD_BODY 1 // FieldDecl: a struct's nameless field
// Match.aux: how it was made
#define MATCH_STATEMENT 2
#define MATCH_STAGE 4
#define MATCH_PARTIAL 8
#define MATCH_OPEN(aux) (((aux) >> 8) & 0xff)
#define MATCH_OPEN_AUX(count) ((uint16_t)(((count) > 1 ? 2 : (count)) << 8))

typedef struct Node Node;

// A child slot is `C, name` (one node), `L, name` (a list: the first element, chained by next) or
// `N, _` (none). KID_FIELD_* and KID_PARAM_*/KID_ARG_* make the struct and the constructors.
#define KID_FIELD_C(f) Node *f;
#define KID_FIELD_L(f) Node *f;
#define KID_FIELD_N(f)
#define KID_PARAM_C(f) , Node *f
#define KID_PARAM_L(f) , Node *f
#define KID_PARAM_N(f)
#define KID_ARG_C(f) f,
#define KID_ARG_L(f) f,
#define KID_ARG_N(f)
#define KID_COUNT_C 1
#define KID_COUNT_L 1
#define KID_COUNT_N 0
#define KID_LIST_C 0
#define KID_LIST_L 1
#define KID_LIST_N 0

struct Node
{
    uint8_t kind; // AstKind
    uint8_t flags;
    uint16_t aux;
    uint32_t tok; // the token the node is named by (an index in the unit's tokens)
    Node *next;   // the next element, when the node is in a list
    // The children. A node is allocated with room for the children its kind has (ast_kinds), no
    // more: a leaf is 16 bytes, a node with one child 24, with two 32.
    union
    {
        Node *kid[2];
#define NODE(name, printed, style, shown, k0, n0, k1, n1)                                          \
    struct                                                                                         \
    {                                                                                              \
        KID_FIELD_##k0(n0) KID_FIELD_##k1(n1)                                                      \
    } name;
#include "v3/defs/ast.def"
#undef NODE
    };
};

// Nodes are cut from chunks taken from the parse region: a node costs a pointer bump.
extern _Thread_local char *node_chunk_at, *node_chunk_end;
void node_chunk_refill(size_t size);

// What the table says about a kind.
typedef struct
{
    const char *name;    // "Define"
    const char *printed; // "define"
    uint8_t style;
    uint8_t shown; // S0 | S1
    uint8_t nkids;
    uint8_t is_list; // bit i: slot i is a list
} AstKindInfo;
extern const AstKindInfo ast_kinds[AST__COUNT];

// A node with room for the children its kind has, no more: a leaf is 16 bytes, a node with one
// child 24, with two 32.
static inline Node *node_make(AstKind kind, uint32_t tok, Node *kid0, Node *kid1)
{
    unsigned nkids = ast_kinds[kind].nkids;
    size_t size = offsetof(Node, kid) + nkids * sizeof(Node *);
    if ((size_t)(node_chunk_end - node_chunk_at) < size)
    {
        node_chunk_refill(size);
    }
    Node *n = (Node *)node_chunk_at;
    node_chunk_at += size;
    n->kind = (uint8_t)kind;
    n->flags = 0;
    n->aux = 0;
    n->tok = tok;
    n->next = NULL;
    if (nkids > 0)
    {
        n->kid[0] = kid0;
    }
    if (nkids > 1)
    {
        n->kid[1] = kid1;
    }
    return n;
}

enum
{
    AST_STYLE_NONE,
    AST_STYLE_TOK,
    AST_STYLE_DOT,
    AST_STYLE_TYPE,
    AST_STYLE_MODULE,
    AST_STYLE_FIELD,
    AST_STYLE_METHOD,
    AST_STYLE_FN,
    AST_STYLE_ITEM,
};

// new_Name(tok, children...): one constructor per kind, with the children the table gives it.
#define NODE(name, printed, style, shown, k0, n0, k1, n1)                                          \
    static inline Node *new_##name(uint32_t tok KID_PARAM_##k0(n0) KID_PARAM_##k1(n1))             \
    {                                                                                              \
        Node *kids[4] = {KID_ARG_##k0(n0) KID_ARG_##k1(n1) 0, 0};                                  \
        return node_make(AST_##name, tok, kids[0], kids[1]);                                       \
    }
#include "v3/defs/ast.def"
#undef NODE

extern const char *const ast_flag_printed[AST_F__COUNT]; // by bit

// If `expr` is an import chain (import(x), import(x).a.b, import(x).*, import(x).(a, b)), its
// Import node; otherwise NULL.
Node *ast_import_root(Node *expr);

// The generic walk: calls visit on the node, then on its children in order, each list element
// after the other. visit returns the child slots to leave out (bit i for slot i).
typedef unsigned (*AstVisit)(const Node *n, unsigned depth, void *ctx);
void ast_walk(const Node *root, AstVisit visit, void *ctx);

typedef struct
{
    uint32_t from, to;
} TokenSpan;

// One file: its text, its tokens and the tree of them.
typedef struct
{
    const char *path;
    const char *name; // the module's name: the file's, or its folder's for mod.modal
    uint32_t name_len;
    const char *src;
    const Token *toks;
    uint32_t ntoks; // with the EOF at the end
    Node *root;
    const TokenSpan *live; // of an edited file (edit.h): the tokens that are in it, in its order (NULL: all)
    uint32_t nlive;
} Unit;

// Prints the tree as `modal --ast` does for one file (the `== ast:` header, the tree, a blank
// line).
void ast_print_unit(const Unit *u);

#endif
