// token.h (v3): tokens, from defs/token.def.
#ifndef MODAL_V3_TOKEN_H
#define MODAL_V3_TOKEN_H

#include <stddef.h>
#include <stdint.h>

typedef enum
{
#define TOK(name, spelling, class, binary, prec) TOK_##name,
#include "v3/defs/token.def"
#undef TOK
    TOK__COUNT,
} TokenKind;

// How tightly an infix binds (the `prec` column of token.def).
enum
{
    P_NONE,
    P_ASSIGN, // =
    P_OR,     // or
    P_AND,    // and
    P_CMP,    // == != < > <= >=
    P_TERM,   // + -
    P_FACTOR, // * /
    P_UNARY,  // prefix - ! & *
    P_CALL,   // . () [] "string"
};

typedef enum
{
    TC_NONE,
    TC_WORD,
    TC_OP,
} TokenClass;

typedef struct
{
    const char *name;     // "IDENTIFIER", for --tokens
    const char *spelling; // "" when it has none
    uint8_t len;
    uint8_t class;
    uint8_t binary;
    uint8_t prec;
} TokenInfo;

extern const TokenInfo token_info[TOK__COUNT];

// 12 bytes: a slice of the source and what the parser needs to move fast. Line and column are not
// stored: a diagnostic computes them from `start`.
typedef struct
{
    uint32_t start;
    uint32_t len : 24; // a token is at most 16 MB long
    uint32_t kind : 8; // TokenKind
    // For ( [ { and their closers: the index of the partner, 0 if unbalanced.
    uint32_t match : 31;
    uint32_t nl : 1; // first token on its line: how statements end without ';'
} Token;

// The `&` the checker makes for `xs.push(v)` (the call as it reads: push(&xs, v)) is a node of no
// file's text: its token index is this one, and every read of a node's token goes through tok_at.
#define TOK_SYNTH_AMP UINT32_MAX

static inline const Token *tok_at(const Token *toks, uint32_t i)
{
    static const Token amp = {.start = 0, .len = 1, .kind = TOK_AMP, .match = 0, .nl = 0};
    return i == TOK_SYNTH_AMP ? &amp : &toks[i];
}


_Static_assert(sizeof(Token) == 12, "Token must stay 12 bytes");

typedef struct
{
    Token *data;
    uint32_t len; // with the EOF at the end
} TokenList;

// Scans the NUL-terminated source (len bytes) of diagnostics file `file` into REGION_PARSE: the
// tokens end with one TOK_EOF. Lexical errors are reported (see diag.def) and counted.
int scan(uint32_t file, const char *src, size_t len, TokenList *out);

// A file scanned in pieces, by many cores (front.c). A piece begins at a line that begins with a
// name: a guess, for that line may be inside a comment or a bracket. It was right if the piece
// before it is whole.
//
// scan_cuts: where the pieces of about `step` bytes begin (at[0..n), at[n] the end); returns n.
uint32_t scan_cuts(const char *src, uint32_t len, uint32_t step, uint32_t *at, uint32_t max);
// scan_piece: the *n tokens of the bytes [from, to), into `toks` (room for one for each byte).
// Returns 1 if it is whole: it ends exactly at `to`, with nothing open and nothing wrong.
int scan_piece(const char *src, uint32_t from, uint32_t to, Token *toks, uint32_t *n);
// scan_place: the tokens of a whole piece go to their place in the file's, after `before` others.
void scan_place(const Token *toks, uint32_t n, Token *at, uint32_t before);

// The text of a token.
static inline const char *tok_text(const char *src, const Token *t)
{
    return src + t->start;
}

#endif
