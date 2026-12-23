// parser.h (v3): recursive descent for declarations and statements, precedence climbing for
// expressions (the levels come from defs/token.def). One token of the file is `current`; the
// parser never copies tokens.
#ifndef MODAL_V3_PARSER_H
#define MODAL_V3_PARSER_H

#include "v3/ast/ast.h"
#include "v3/base/diag.h"

#define PARSE_MAX_DEPTH 200
// How deep an expression tree may be: the checker and the backends walk it with the C stack.
#define PARSE_MAX_CHAIN 2000
// How many `else if` may follow one another down a path of the tree.
#define PARSE_MAX_ELSE_IF 500

typedef struct
{
    uint32_t file;
    const char *src;
    const Token *toks;
    const Token *current;
    const Token *previous;
    const Token *err_tok;   // where the last error was reported
    int panic;              // set by an error, cleared by synchronising: one report per mistake
    int depth;              // recursion guard
    int else_if;            // how many `else if` are open on this path
    int chain_max;          // the deepest expression tree parsed so far inside the one being parsed
    int paren_depth;        // > 0 inside ( ) or [ ]: newlines do not end the expression there
    const Token *cond_open; // the `(` that starts an `if`'s value: a grouping, never a literal
    int if_then;            // > 0 while parsing an `if`'s branch: an `else` after arms is that if's
    int no_literal;         // parsing an `if`'s values: `name {` there is the value then its block
    int untyped_params; // a function literal's parameters: one with no type is typed by the callee
} Parser;

// A list being built: its elements are chained by `next` as they are pushed.
typedef struct
{
    Node *head, *tail;
    uint32_t count;
} List;

typedef enum
{
    DECL_TOP,
    DECL_STRUCT,
} DeclContext;

// Parses the file's tokens into a tree (the root is a Module). Errors are reported as they are
// found; the tree is what parsed.
Node *parse(uint32_t file, const char *src, const TokenList *toks);
// The declarations of a piece of the file (token.h), the tokens [from, to) of all its tokens, onto
// `decls`. The parser holds nothing from one declaration to the next, so this is what `parse` makes
// of them if one begins at `from`, which it does if the piece before returns 1: its last one ends
// exactly at its `to`.
int parse_piece(const char *src, const Token *toks, uint32_t from, uint32_t to, List *decls);

// ---- parser.c
static inline uint32_t tok_idx(const Parser *p, const Token *t)
{
    return (uint32_t)(t - p->toks);
}
// The text being parsed: the lookahead helpers look at tokens alone and need it to read a name.
extern _Thread_local const char *parse_src;
static inline const char *text_of(const Token *t)
{
    return parse_src + t->start;
}
int token_is(const Token *t, const char *word); // an identifier spelled `word`
const char *tok_str(const Token *t);            // the token's text, NUL-terminated (a copy)
static inline void parser_advance(Parser *p)
{
    p->previous = p->current;
    if (p->current->kind != TOK_EOF)
    {
        p->current++;
    }
}
static inline int parser_match(Parser *p, TokenKind kind)
{
    if (p->current->kind == kind)
    {
        parser_advance(p);
        return 1;
    }
    return 0;
}
void parser_error(Parser *p, const Token *tok, DiagCode code, const char *a0, const char *a1);
int parser_consume_failed(Parser *p, DiagCode code);
static inline int parser_consume(Parser *p, TokenKind kind, DiagCode code)
{
    if (p->current->kind == kind)
    {
        parser_advance(p);
        return 1;
    }
    return parser_consume_failed(p, code);
}
void parser_synchronize(Parser *p);
void parser_skip_one(Parser *p); // one token, or a whole ( ) [ ] { } group
int parser_enter(Parser *p);     // 0 (and an error) when nesting is too deep
void parser_leave(Parser *p);
void list_push(List *list, Node *n); // a NULL is not an element
Node *list_nth(const List *list, uint32_t i);
void list_truncate(List *list, uint32_t count);
static inline int is_self(const Token *t)
{
    return token_is(t, "self");
}

// ---- decl.c
int parse_declaration(Parser *p, DeclContext ctx, List *into);
Node *parse_define(Parser *p);
int local_decl_at(const Token *t);      // a statement here declares a local
int parse_local(Parser *p, List *into); // `name: T = v`, `T name [= v]`, onto `into`
Node *parse_type(Parser *p);
Node *parse_params(Parser *p, int *has_self);
Node *parse_import_items(Parser *p, const Token *open); // after a '(': the items, up to the ')'
int type_starts_at(const Token *t);

// ---- stmt.c
Node *parse_statement(Parser *p);
Node *parse_block(Parser *p);
int arm_at(const Token *t); // a pattern then `:` starts an arm
Node *parse_stage_arms(Parser *p, int *count);
Node *parse_if(Parser *p, int value);

// ---- expr.c
Node *parse_expression(Parser *p);
Node *parse_condition(Parser *p);
Node *parse_precedence(Parser *p, int prec);
Node *parse_struct_literal(Parser *p, const Token *type);

#endif
