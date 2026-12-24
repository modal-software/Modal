// scanner.c (v3): source text to tokens. What it recognises comes from defs/token.def: reserved
// words through a hash table and operators through a table of candidates by first byte, both built
// from that file the first time the scanner runs.
#include "v3/base/diag.h"
#include "v3/base/region.h"
#include "v3/syntax/token.h"

#include <string.h>

#define SCAN_MAX_NESTING 256

const TokenInfo token_info[TOK__COUNT] = {
#define TOK(name, spelling, class, binary, prec)                                                   \
    [TOK_##name] = {#name, spelling, sizeof(spelling) - 1, TC_##class, binary, prec},
#include "v3/defs/token.def"
#undef TOK
};

// ---- matchers built from the table
// ---------------------------------------------------------------

#define WORD_SLOTS 128 // a power of two, more than twice the words
#define OP_CANDIDATES 6

static uint8_t word_slot[WORD_SLOTS]; // token kind + 1, 0 empty
static uint32_t word_first[8];        // bit per byte: some reserved word starts with it
static uint8_t word_min = 255, word_max;
static uint8_t op_by_first[256][OP_CANDIDATES]; // token kinds, the longest spelling first
static uint8_t op_alone[256]; // token kind + 1 when no longer spelling starts with it
static uint8_t char_class[256];
static int tables_ready;

enum
{
    C_IDENT_START = 1,
    C_IDENT = 2, // letters, digits, underscore
    C_DIGIT = 4,
};

static uint32_t word_hash(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++)
    {
        h = (h ^ (uint8_t)s[i]) * 16777619u;
    }
    return h;
}

static void tables_init(void)
{
    for (int k = 0; k < TOK__COUNT; k++)
    {
        const TokenInfo *ti = &token_info[k];
        if (ti->class == TC_WORD)
        {
            uint32_t h = word_hash(ti->spelling, ti->len) & (WORD_SLOTS - 1);
            while (word_slot[h])
            {
                h = (h + 1) & (WORD_SLOTS - 1);
            }
            word_slot[h] = (uint8_t)(k + 1);
            word_first[(uint8_t)ti->spelling[0] >> 5] |= 1u << ((uint8_t)ti->spelling[0] & 31);
            word_min = ti->len < word_min ? ti->len : word_min;
            word_max = ti->len > word_max ? ti->len : word_max;
        }
    }
    // Operators: for each first byte, longer spellings before shorter ones.
    for (int len = 3; len >= 1; len--)
    {
        for (int k = 0; k < TOK__COUNT; k++)
        {
            const TokenInfo *ti = &token_info[k];
            if (ti->class != TC_OP || ti->len != len)
            {
                continue;
            }
            uint8_t *c = op_by_first[(uint8_t)ti->spelling[0]];
            int n = 0;
            while (c[n])
            {
                n++;
            }
            c[n] = (uint8_t)k;
        }
    }
    for (int c = 0; c < 256; c++)
    {
        const uint8_t *cand = op_by_first[c];
        if (cand[0] && !cand[1])
        {
            op_alone[c] = (uint8_t)(cand[0] + 1);
        }
        int letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        int digit = c >= '0' && c <= '9';
        char_class[c] =
            (uint8_t)((letter ? C_IDENT_START | C_IDENT : 0) | (digit ? C_IDENT | C_DIGIT : 0));
    }
    tables_ready = 1;
}

static TokenKind word_kind(const char *s, size_t n)
{
    // Most names are no reserved word: the first byte and the length tell before any hashing.
    if (n < word_min || n > word_max ||
        !(word_first[(uint8_t)s[0] >> 5] >> ((uint8_t)s[0] & 31) & 1))
    {
        return TOK_IDENTIFIER;
    }
    uint32_t h = word_hash(s, n) & (WORD_SLOTS - 1);
    while (word_slot[h])
    {
        const TokenInfo *ti = &token_info[word_slot[h] - 1];
        if (ti->len == n && memcmp(ti->spelling, s, n) == 0)
        {
            return (TokenKind)(word_slot[h] - 1);
        }
        h = (h + 1) & (WORD_SLOTS - 1);
    }
    return TOK_IDENTIFIER;
}

// ---- character classes
// ---------------------------------------------------------------------------

static inline int is_ident_start(char c)
{
    return char_class[(uint8_t)c] & C_IDENT_START;
}
static inline int is_digit(char c)
{
    return char_class[(uint8_t)c] & C_DIGIT;
}
static inline int is_ident(char c)
{
    return char_class[(uint8_t)c] & C_IDENT;
}
static int is_hex(char c)
{
    return is_digit(c) || ((c | 0x20) >= 'a' && (c | 0x20) <= 'f');
}

static TokenKind opener_of(TokenKind closer)
{
    return closer == TOK_RPAREN ? TOK_LPAREN : closer == TOK_RBRACKET ? TOK_LBRACKET : TOK_LBRACE;
}

static void closer_text(char *out, TokenKind opener)
{
    out[0] = opener == TOK_LPAREN ? ')' : opener == TOK_LBRACKET ? ']' : '}';
    out[1] = 0;
}

// ---- the scan
// ------------------------------------------------------------------------------------

typedef struct
{
    uint32_t file;
    const char *src;
    int errors;
    uint32_t count;
    int sp, too_deep; // the brackets open
    uint32_t open_stack[SCAN_MAX_NESTING];
} Scan;

static void scan_error(Scan *s, DiagCode code, const char *at, const char *end, const char *a0,
                       const char *a1)
{
    diag_report(&(Diag){.code = code,
                        .at = {s->file, (uint32_t)(at - s->src), (uint32_t)(end - s->src)},
                        .args = {a0, a1}});
    s->errors++;
}

// The bytes of one operator at c, by the table: the longest spelling that matches.
static TokenKind match_op(const char *c, size_t *len)
{
    if (op_alone[(uint8_t)*c])
    {
        *len = 1;
        return (TokenKind)(op_alone[(uint8_t)*c] - 1);
    }
    const uint8_t *cand = op_by_first[(uint8_t)*c];
    for (int i = 0; i < OP_CANDIDATES && cand[i]; i++)
    {
        const TokenInfo *ti = &token_info[cand[i]];
        if (memcmp(c, ti->spelling, ti->len) == 0)
        {
            *len = ti->len;
            return (TokenKind)cand[i];
        }
    }
    return TOK_UNKNOWN;
}

// The tokens that begin in [c, end), a part of the source that begins a line. Returns where the
// last one ends, with the blanks after it: at `end` or past it, or at a NUL, which ends a source.
static const char *scan_range(Scan *s, const char *c, const char *end, Token *toks)
{
    const char *src = s->src;
    uint32_t count = 0, *open_stack = s->open_stack;
    int sp = 0, too_deep = 0;
    uint32_t nl = 1;

    for (;;)
    {
        // Whitespace and comments: `-- line` and `-{ block }-`.
        for (;;)
        {
            if (*c == ' ' || *c == '\t' || *c == '\r')
            {
                c++;
            }
            else if (*c == '\n')
            {
                c++;
                nl = 1;
            }
            else if (c[0] == '-' && c[1] == '-')
            {
                while (*c && *c != '\n')
                {
                    c++;
                }
            }
            else if (c[0] == '-' && c[1] == '{')
            {
                const char *open = c;
                c += 2;
                while (*c && !(c[0] == '}' && c[1] == '-'))
                {
                    nl |= *c == '\n';
                    c++;
                }
                if (!*c)
                {
                    scan_error(s, DIAG_UNTERMINATED_COMMENT, open, open + 2, 0, 0);
                }
                else
                {
                    c += 2;
                }
            }
            else
            {
                break;
            }
        }

        const char *start = c;
        TokenKind kind = TOK_UNKNOWN;
        uint32_t match = 0;

        if (c >= end || !*c)
        {
            break;
        }

        if (is_ident_start(*c))
        {
            do
            {
                c++;
            } while (is_ident(*c));
            kind = word_kind(start, (size_t)(c - start));
        }
        else if (is_digit(*c))
        {
            // 0x hex digits; `_` may separate digits (0x4000_0000, 1_000_000)
            int hex = c[0] == '0' && (c[1] == 'x' || c[1] == 'X') && is_hex(c[2]);
            if (hex)
            {
                c += 2;
            }
            do
            {
                c++;
            } while ((hex ? is_hex(*c) : is_digit(*c)) ||
                     (*c == '_' && (hex ? is_hex(c[1]) : is_digit(c[1]))));
            if (c[0] == '.' && is_digit(c[1]))
            {
                do
                {
                    c++;
                } while (is_digit(*c));
            }
            kind = TOK_NUMBER;
        }
        else if (*c == '"')
        {
            c++;
            while (*c && *c != '"')
            {
                if (*c == '\\' && c[1])
                {
                    c++;
                }
                c++;
            }
            if (*c == '"')
            {
                c++;
            }
            else
            {
                scan_error(s, DIAG_UNTERMINATED_STRING, start, start + 1, 0, 0);
            }
            kind = TOK_STRING;
        }
        else
        {
            size_t n = 1;
            kind = match_op(c, &n);
            c += n;
            if (kind == TOK_UNKNOWN)
            {
                char text[2] = {*start, 0};
                scan_error(s, DIAG_UNEXPECTED_CHAR, start, c, text, 0);
            }
            // Bracket matching happens here, once, so the parser can jump over any group in O(1).
            else if (kind == TOK_LPAREN || kind == TOK_LBRACKET || kind == TOK_LBRACE)
            {
                if (sp < SCAN_MAX_NESTING)
                {
                    open_stack[sp++] = count;
                }
                else if (!too_deep)
                {
                    scan_error(s, DIAG_NESTED_TOO_DEEP, start, c, "256", 0);
                    too_deep = 1; // said once; the unmatched closers would only repeat it
                }
            }
            else if (kind == TOK_RPAREN || kind == TOK_RBRACKET || kind == TOK_RBRACE)
            {
                if (sp > 0 && toks[open_stack[sp - 1]].kind == opener_of(kind))
                {
                    match = open_stack[--sp];
                    toks[match].match = count;
                }
                else if (!too_deep)
                {
                    char open[2] = {*start == ')' ? '(' : *start == ']' ? '[' : '{', 0};
                    char close[2] = {*start, 0};
                    scan_error(s, DIAG_UNBALANCED, start, c, close, open);
                }
            }
        }

        toks[count++] = (Token){
            .start = (uint32_t)(start - src),
            .len = (uint32_t)(c - start),
            .kind = (uint8_t)kind,
            .nl = nl,
            .match = match,
        };
        nl = 0;
    }
    s->count = count, s->sp = sp, s->too_deep = too_deep;
    return c;
}

int scan(uint32_t file, const char *src, size_t len, TokenList *out)
{
    if (!tables_ready)
    {
        tables_init();
    }
    // Every token but the EOF takes at least one byte: len + 1 slots can never overflow.
    Token *toks = REGION_NEW(&regions[REGION_PARSE], Token, len + 2);
    Scan s;
    s.file = file, s.src = src, s.errors = 0;
    const char *end = scan_range(&s, src, src + len, toks);
    toks[s.count++] = (Token){.start = (uint32_t)(end - src), .kind = TOK_EOF, .nl = 1};

    while (s.sp > 0 && !s.too_deep)
    {
        const Token *open = &toks[s.open_stack[--s.sp]];
        char o[2] = {src[open->start], 0}, close[2];
        closer_text(close, (TokenKind)open->kind);
        scan_error(&s, DIAG_NEVER_CLOSED, src + open->start, src + open->start + 1, o, close);
    }

    out->data = toks;
    out->len = s.count;
    return s.errors;
}

uint32_t scan_cuts(const char *src, uint32_t len, uint32_t step, uint32_t *at, uint32_t max)
{
    if (!tables_ready) // (before any piece is scanned: they are, by many at once)
    {
        tables_init();
    }
    uint32_t n = 0;
    at[n++] = 0;
    for (uint32_t c = step; n < max && c < len; c++)
    {
        if (src[c - 1] == '\n' && is_ident_start(src[c]))
        {
            at[n++] = c;
            c += step - 1;
        }
    }
    at[n] = len;
    return n;
}

int scan_piece(const char *src, uint32_t from, uint32_t to, Token *toks, uint32_t *n)
{
    Scan s;
    s.file = 0, s.src = src, s.errors = 0;
    const char *end = scan_range(&s, src + from, src + to, toks);
    *n = s.count;
    return end == src + to && !s.sp && !s.errors;
}

void scan_place(const Token *toks, uint32_t n, Token *at, uint32_t before)
{
    for (uint32_t i = 0; i < n; i++)
    {
        Token t = toks[i];
        TokenKind k = (TokenKind)t.kind;
        if (k == TOK_LPAREN || k == TOK_LBRACKET || k == TOK_LBRACE || k == TOK_RPAREN ||
            k == TOK_RBRACKET || k == TOK_RBRACE)
        {
            t.match += before;
        }
        at[i] = t;
    }
}
