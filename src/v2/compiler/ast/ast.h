// ast.h (v2): compact, index-linked AST.
//
// A node is 24 bytes and lives in one flat array per file. Children are referenced by index
// (NodeId), never by pointer, so the array can sit in the arena and the tree stays valid no
// matter where it is stored. Lists (statements, members, params, args) are chained through
// `next`. Source text is reached through `tok`, an index into the unit's token stream.
#ifndef MODAL_V2_AST_H
#define MODAL_V2_AST_H

#include <stddef.h>
#include <stdint.h>

typedef struct Unit Unit;
typedef uint32_t NodeId; // 0 = no node

typedef enum
{
    AST_NONE,
    //                  tok          a            b            c
    AST_MODULE,      // -            decls
    AST_STRUCT_DECL, // name         members
    AST_FIELD_DECL,  // name         type         init
    AST_METHOD_DECL, // name         params       signature (AST_SIG: return type, body)
    AST_PARAM,       // name         type
    AST_DEFINE,      // name         value                               name := value
    AST_VAL_DECL,    // 'val'        items        source                 val (a as b): import(x)
    AST_TYPE_NAME,   // first ident  (aux = number of extra `.segment`s)
    AST_TYPE_SLICE,  // '['          element
    AST_TYPE_ARRAY,  // '['          element, length (an expression: a literal or a constant's name)
                     // (AST_TYPE_SLICE with aux 1 is `[..]T`, a length only the run knows)
    AST_TYPE_PTR,    // '*'          pointee
    AST_TYPE_STRUCT, // 'struct'     members
    AST_FN_LIT,      // '('          params       signature (AST_SIG: return type, body)
    AST_BLOCK,       // '{'          statements
    AST_RETURN,      // 'return'     value
    AST_ASSIGN,      // '='          target       value
    AST_BIN_OP,      // operator     left         right
    AST_UNARY_OP,    // operator     operand
    AST_CALL,        // '(' / string callee       args
    AST_INDEX,       // '['          target       index
    AST_SELECTOR,    // member name  target
    AST_PAREN_GROUP, // '('          expr
    AST_IDENT,       // name
    AST_NUMBER_LIT,  // literal
    AST_STRING_LIT,  // literal
    AST_IMPORT,      // module arg   (aux = target unit id + 1, 0 = external; set by the linker)
    AST_IMPORT_ALL,  // '*'          chain                               import(x).*
    AST_IMPORT_PICK, // '('          chain        items                  import(x).(a, b as c)
    AST_IMPORT_ITEM, // name                                   alias TOKEN index (0 = none)
    AST_SIG, // return type, body (a node, or the TOK_BODY token of a body not parsed yet)
    AST_SITE, // the callee's name: a `site` the compiler filled, `file:line:col: <the call>`
    // Arms (docs/std.md §8): `value { pattern: result ... }`, or a function body made of arms,
    // which match its parameters (a = 0). Tried in order; the first that matches gives the result.
    AST_MATCH,   // '{'          subject (0: the parameters)   arms
    AST_ARM,     // first token  patterns     result (an expression, a statement or a block)
    AST_PATTERN, // literal      (aux: PAT_*, as a pattern parameter's; PAT_ANY: `_`)
    AST_IF,      // 'if'         condition    branches (an AST_ARM: a = then, b = else or 0)
    // A struct literal `point{ x, y: e }`, and at module level alone on its line, the struct's
    // face: the members visible outside it (`point{ x, y, len: length }`).
    AST_STRUCT_LIT, // type name   inits   (aux 1, 2: a fork; aux 3: `{}`, the zero value of the type it is given; tok its `{`)
    AST_FIELD_INIT, // member name value (`x` alone: an AST_IDENT of the same token; aux = 1 when written `x: v`, 2 for a value without a name: the nameless field)
    // An arm binds no name: inside it the subject keeps its own, known to be in the arm's values.
    // In an expression, an AST_IDENT's aux may hold IDENT_NONZERO: inside an arm, it names the
    // subject, whose values there exclude 0 (no divisor guard).
    AST_TYPE_EXPR,   // first token  expression   a type written as a value known while compiling
    AST_TYPE_FUNC,   // 'function'   param types  result type (0: none)   `function(T): T` (context.md §61)
    // `for x: xs { }`, `for i, x: xs { }`, `for i: lo..hi { }` (study, I1). aux: how many names,
    // the tokens after `for` (the first, and the one two after it). The head is an AST_ARM: a = what
    // is walked (a range is an AST_BIN_OP whose token is `..`), b = `x := xs[i]`, which the checker
    // makes for a collection (its index: the name written, else the `for` token's, which no
    // program can write).
    AST_FOR,         // 'for'        head         body
    // `vec(T: type): struct { ... }`: a function that gives a type (the owner, after R47). Each
    // `vec(u8)` is a struct of its own, made from the struct's text with T the type given.
    AST_TYPEFN_DECL, // name         params       the struct (AST_TYPE_STRUCT)
    AST_TYPE_APPLY,  // name         arg types    `vec(u8)`: the struct a type function makes
    AST_TYPE_UNION,  // first type   sides        `: A, B, nil`, a result: the union of these types, with no name (U2)
    // `text: []u8` at module level: a name for a type (the owner, 2026-12-15). Type last is
    // immutable and it has no value, so it could only be a constant nobody gave one. `name: error`
    // (an error, whose value is its number) and `T: type` (a type variable) are not this.
    AST_TYPE_ALIAS,  // name         type
    // A union's side word (U2): as a type, the word's (a u64); as a value (aux), one side's number.
    AST_SIDE,
    // A match's value bound to a name no program can write (held_tok), then what is matched of it:
    // `f(x).(u64: double, nil: 0)`, where double is given a side of the value (U2).
    AST_HELD,        // the name     the value    an expression that reads the name
    AST__COUNT,
} AstNodeKind;

enum
{
    AST_F_MUT = 1u << 0,     // type-first declaration: mutable field / overloadable method
    AST_F_ONELINE = 1u << 1, // method body is `: expression`
    AST_F_SELF = 1u << 2,    // callable whose first parameter is `self`
    AST_F_STAGED = 1u << 2,  // on an AST_CALL: made of a stage, `xs.(pop)` (check.c, stage_by_address)
    // The body has not been parsed yet: `c` holds the TOKEN index of its '{', not a node.
    // It is parsed, checked, emitted and discarded one function at a time (see check.c).
    AST_F_LAZY = 1u << 3,
    // A parameter named exactly like its struct type (`arena: arena`): a context parameter,
    // a reference that calls fill in by themselves from the caller's value of that name.
    AST_F_CONTEXT = 1u << 4,
    // A type-first parameter with a literal where its name would be (`u8 fact(u8 0): 1`): a
    // pattern. Its token is the literal (the first one of a range); aux: PAT_* below.
    AST_F_PATTERN = 1u << 5,
    // The last element of the list it belongs to. A list's elements are consecutive nodes, so
    // the next sibling of `id` is `id + 1` unless this is set: no link is stored (16-byte nodes).
    AST_F_LAST = 1u << 6,
    // A print or write call whose bytes go to the program's `out` (sema/check.c,
    // route_output): its first argument is that `out`, and its ref is the `put` method.
    AST_F_SINK = 1u << 7,
    // On an AST_FIELD_DECL: `b` is where it is placed (`@ n`), not an initializer. In a struct,
    // its offset; at module level, the address of a device (memory-mapped registers).
    AST_F_PLACED = 1u << 7,
};

// A pattern parameter's aux (AST_F_PATTERN). A range `lo..hi` is tokens lo, `..`, hi (each with
// its `-` before it when negative); `lo..` has no hi and takes every value from lo up.
enum
{
    PAT_NEG = 1u << 0,    // the literal (or the range's low end) is negative
    PAT_RANGE = 1u << 1,  // `lo..hi`, both ends included
    PAT_NEG_HI = 1u << 2, // the high end is negative
    PAT_OPEN = 1u << 3,   // `lo..`: no high end
    PAT_TEXT = 1u << 4,   // a string literal (`[]u8 "help"`)
    PAT_ANY = 1u << 5,    // `_`: every value (in an arm)
    PAT_NAME = 1u << 6,   // an existing name (a = its AST_IDENT): equal to its value (in an arm)
    PAT_ENDS = 1u << 7,   // a range with a name at an end (with PAT_RANGE): a = low end, b = high (0: open)
    PAT_SIDE = 1u << 9,   // a side of a union (the checker): its number, PAT_SIDE_OF
    PAT_COND = 1u << 8,   // a condition (a = a bool expression, `k > a.len`): the arm is taken when it is true
};

#define PAT_SIDE_SHIFT 10
#define PAT_SIDE_OF(aux) ((aux) >> PAT_SIDE_SHIFT)
#define MAX_SIDES 60 // what PAT_SIDE_OF holds, with some to spare
// A union, `valor: u64, text, nil` (study, U2; the owner, 2026-12-15): an AST_STRUCT_DECL with a
// field per side, named by its type and in the order written, and last the side word (a field named
// by the declaration's `:`, which no program can write), 0 for the first side. The sides do not
// overlap, so reading one never reads another's bytes as its own. `nil` has no field: aux holds
// where it is, plus one (0: no nil).
#define DECL_UNION 0x8000u
#define UNION_NIL(aux) ((int)((aux) & 0xff) - 1)

#define IDENT_NONZERO 1
// An AST_IDENT naming an immutable parameter of its function (not a local that hides it): its
// value is the caller's, so an array or a reference in it points outside this frame.
#define IDENT_PARAM 2
// An AST_INDEX whose index the checker proved in range (an arm took it): no bounds check.
#define INDEX_SAFE 1
// Slices (the owner, after R43 and R45): `xs[a..]` is the elements from a to the end, and
// `xs[..b]` those from 0 to b, b included, as `..` takes its end everywhere in Modal; `xs[a..b]`
// is parsed as `xs[..b][a..]`. A [..]T over xs's. b is a, or b.
#define INDEX_FROM 2
#define INDEX_TO 4
// A struct's nameless field, `vec: struct { *[..]u8, u64 cap }` (the owner, after R46, as Go's
// embedding): the struct's body. `xs[i]`, `xs.len`, `xs[a..]` and `for x: xs` of the struct are
// of it. On its AST_FIELD_DECL (tok: its type's first token); on the AST_SELECTOR the checker
// puts in between (`xs` becomes `xs.<body>`), with the field in refs. C names it m_body.
#define FIELD_BODY 1
// On a local's AST_FIELD_DECL: `[n]T buf`, n known when it runs (R58). buf is a `*[..]T` over
// n zeroed elements std/local.modal's local_take gives; local_give takes them back when the
// function returns or the block ends. Its type node's b is n.
#define FIELD_RUNTIME 4
#define SELECTOR_BODY 0x40

typedef struct AstNode
{
    uint8_t kind;
    uint8_t flags;
    uint16_t aux;
    uint32_t tok;
    NodeId a, b; // children; a list child is the id of its first element
} AstNode;

_Static_assert(sizeof(AstNode) == 16, "AstNode must stay 16 bytes");

typedef struct
{
    AstNode *data;
    size_t size;
    size_t cap;
} NodeVec;

#define NODE(u, id) (&(u)->nodes.data[(id)])
#define TOK(u, i) (&(u)->tokens.data[(i)])
// The next element of the list `id` is in, or 0 after the last.
#define NEXT(u, id) ((NODE(u, (id))->flags & AST_F_LAST) ? (NodeId)0 : (NodeId)((id) + 1))

// Which of a/b/c hold child nodes, per kind (bit 0 = a, bit 1 = b, bit 2 = c).
extern const uint8_t ast_child_mask[AST__COUNT];

typedef struct
{
    NodeId (*node)(Unit *u, AstNodeKind kind, uint32_t tok, NodeId a, NodeId b);
} AstConstructor;

typedef struct
{
    AstConstructor new;
    void (*print)(Unit *u);
    const char *(*kind_name)(AstNodeKind kind);
    // Renders a type node as source-like text into buf; returns buf.
    char *(*type_str)(const Unit *u, NodeId type, char *buf, size_t cap);
    // Renders the signature of a method declaration or function binding; returns buf.
    char *(*sig_str)(const Unit *u, NodeId decl, char *buf, size_t cap);
} AstImpl;

extern const AstImpl ast;

// If `expr` is an import chain (import(x), import(x).a.b, import(x).*, import(x).(a, b)),
// returns its AST_IMPORT node; otherwise 0.
NodeId ast_import_root(const Unit *u, NodeId expr);

static inline int is_self_token(const char *s, int len)
{
    return len == 4 && s[0] == 's' && s[1] == 'e' && s[2] == 'l' && s[3] == 'f';
}

#endif // MODAL_V2_AST_H
