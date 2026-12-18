// clause.c (v3): overloads and clauses. Definitions of one name with the same parameter types are
// clauses of one function, tried in order; their patterns must take disjoint values and the last
// must take every value.
#include "v3/sema/resolve.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK (&regions[REGION_CHECK])

// ---- signatures ------------------------------------------------------------------------------

static Node *first_kid(const Node *n)
{
    return ast_kinds[n->kind].nkids ? n->kid[0] : NULL;
}

// The text of a type's name as written, `a.b.c`: from its first token to its last.
static size_t name_span(const Resolver *r, const Node *n, const char **text)
{
    const Token *f = res_tok(r, n->tok), *l = res_tok(r, n->tok + 2u * n->aux);
    *text = r->u->src + f->start;
    return (size_t)(l->start + l->len - f->start);
}

static int type_equal(const Resolver *r, const Node *a, const Node *b)
{
    while (a && b)
    {
        if (a->kind != b->kind)
        {
            return 0;
        }
        if (a->kind == AST_TypeName)
        {
            const char *x, *y;
            size_t nx = name_span(r, a, &x), ny = name_span(r, b, &y);
            return nx == ny && memcmp(x, y, nx) == 0;
        }
        if (a->kind == AST_TypeStruct)
        {
            return a == b;
        }
        a = first_kid(a);
        b = first_kid(b);
    }
    return a == b;
}

static const Node *skip_self(const Resolver *r, const Node *param)
{
    return param && is_self_name(r, param->tok) ? param->next : param;
}

static unsigned pattern_tokens(const Node *p)
{
    return (p->aux & PAT_RANGE) ? ((p->aux & PAT_OPEN) ? 2 : (p->aux & PAT_NEG_HI) ? 4 : 3) : 1;
}

// Two parameters match the same arguments: both bind a name, or both are the same literal.
static int same_pattern(const Resolver *r, const Node *a, const Node *b)
{
    int pat_a = (a->flags & AST_F_PATTERN) != 0, pat_b = (b->flags & AST_F_PATTERN) != 0;
    if (!pat_a || !pat_b)
    {
        return pat_a == pat_b;
    }
    if (a->aux != b->aux)
    {
        return 0;
    }
    for (unsigned k = 0, span = pattern_tokens(a); k < span; k++)
    {
        const Token *ta = res_tok(r, a->tok + k), *tb = res_tok(r, b->tok + k);
        if (ta->len != tb->len ||
            memcmp(r->u->src + ta->start, r->u->src + tb->start, ta->len) != 0)
        {
            return 0;
        }
    }
    return 1;
}

int clause_has_patterns(const Node *params)
{
    for (const Node *p = params; p; p = p->next)
    {
        if (p->flags & AST_F_PATTERN)
        {
            return 1;
        }
    }
    return 0;
}

static int arity(const Resolver *r, const Node *params)
{
    int n = 0;
    for (const Node *p = skip_self(r, params); p; p = p->next)
    {
        n++;
    }
    return n;
}

// Two overloads collide when their parameter types match one by one (self aside).
static int same_signature(const Resolver *r, const Node *pa, const Node *pb)
{
    pa = skip_self(r, pa);
    pb = skip_self(r, pb);
    for (; pa && pb; pa = pa->next, pb = pb->next)
    {
        if (!type_equal(r, pa->Param.type, pb->Param.type) || !same_pattern(r, pa, pb))
        {
            return 0;
        }
    }
    return pa == pb;
}

// The same parameter types in the same order, patterns aside: definitions of one clause group.
// Overloads with other types are other functions (chosen at the call by the argument types).
static int same_types(const Resolver *r, const Node *pa, const Node *pb)
{
    pa = skip_self(r, pa);
    pb = skip_self(r, pb);
    for (; pa && pb; pa = pa->next, pb = pb->next)
    {
        if (!type_equal(r, pa->Param.type, pb->Param.type))
        {
            return 0;
        }
    }
    return pa == pb;
}

// ---- the clause index ------------------------------------------------------------------------
//
// One open-addressing table per file, built while its declarations are read, and only for names
// defined more than once. Each group of definitions (the first one's symbol) has a tail entry
// (where the next definition hangs), one entry per signature (types and patterns) and one per
// catch-all (types, no patterns). A hash match is confirmed with the exact comparison.

enum
{
    ENTRY_TAIL = 1,
    ENTRY_SIG,
    ENTRY_CATCHALL,
};

struct ClauseEntry
{
    Sym *first; // NULL: empty
    uint32_t key;
    Sym *sym;
    uint32_t kind;
};

static uint32_t mix32(uint32_t h, uint32_t v)
{
    return h ^ (v + 0x9e3779b9u + (h << 6) + (h >> 2));
}

// What type_equal calls equal hashes equal.
static uint32_t type_hash(const Resolver *r, const Node *a)
{
    uint32_t h = 0x811c9dc5u;
    while (a)
    {
        h = mix32(h, a->kind);
        if (a->kind == AST_TypeName)
        {
            const char *text;
            size_t n = name_span(r, a, &text);
            return mix32(h, (uint32_t)sym_hash(text, n, 0));
        }
        if (a->kind == AST_TypeStruct)
        {
            return mix32(h, a->tok);
        }
        a = first_kid(a);
    }
    return h;
}

// The parameter types (self aside) and, with `patterns`, what same_pattern compares.
static uint32_t signature_hash(const Resolver *r, const Node *params, int patterns)
{
    uint32_t h = 0;
    for (const Node *p = skip_self(r, params); p; p = p->next)
    {
        h = mix32(h, type_hash(r, p->Param.type));
        if (!patterns)
        {
            continue;
        }
        if (!(p->flags & AST_F_PATTERN))
        {
            h = mix32(h, 1);
            continue;
        }
        h = mix32(h, p->aux);
        for (unsigned k = 0, span = pattern_tokens(p); k < span; k++)
        {
            const Token *t = res_tok(r, p->tok + k);
            h = mix32(h, (uint32_t)sym_hash(r->u->src + t->start, t->len, 0));
        }
    }
    return h;
}

static uint32_t entry_slot(const Resolver *r, const Sym *first, uint32_t key, uint32_t kind)
{
    return mix32(mix32(first->id * 0x9e3779b1u, key), kind) & (r->clauses_cap - 1);
}

static void entry_put(Resolver *r, Sym *first, uint32_t key, uint32_t kind, Sym *sym);

static void entries_grow(Resolver *r)
{
    ClauseEntry *old = r->clauses;
    uint32_t old_cap = r->clauses_cap;
    r->clauses_cap = old_cap ? old_cap * 2 : 256;
    r->clauses = REGION_ZNEW(CHECK, ClauseEntry, r->clauses_cap);
    r->clauses_used = 0;
    for (uint32_t i = 0; i < old_cap; i++)
    {
        if (old[i].first)
        {
            entry_put(r, old[i].first, old[i].key, old[i].kind, old[i].sym);
        }
    }
}

static void entry_put(Resolver *r, Sym *first, uint32_t key, uint32_t kind, Sym *sym)
{
    if ((r->clauses_used + 1) * 2 > r->clauses_cap)
    {
        entries_grow(r);
    }
    uint32_t i = entry_slot(r, first, key, kind);
    while (r->clauses[i].first)
    {
        i = (i + 1) & (r->clauses_cap - 1);
    }
    r->clauses[i] = (ClauseEntry){first, key, sym, kind};
    r->clauses_used++;
}

// The definition of group `first` with this signature (ENTRY_SIG) or this catch-all
// (ENTRY_CATCHALL), or NULL.
static Sym *entry_find(const Resolver *r, uint32_t kind, Sym *first, uint32_t key,
                       const Node *params)
{
    for (uint32_t i = entry_slot(r, first, key, kind); r->clauses[i].first;
         i = (i + 1) & (r->clauses_cap - 1))
    {
        const ClauseEntry *e = &r->clauses[i];
        if (e->first != first || e->key != key || e->kind != kind)
        {
            continue;
        }
        const Node *theirs = callable_params(e->sym->decl);
        if (kind == ENTRY_SIG ? same_signature(r, theirs, params) : same_types(r, theirs, params))
        {
            return e->sym;
        }
    }
    return NULL;
}

static Sym **entry_tail(Resolver *r, Sym *first)
{
    for (uint32_t i = entry_slot(r, first, first->id, ENTRY_TAIL); r->clauses[i].first;
         i = (i + 1) & (r->clauses_cap - 1))
    {
        if (r->clauses[i].first == first && r->clauses[i].kind == ENTRY_TAIL)
        {
            return &r->clauses[i].sym;
        }
    }
    return NULL;
}

static void entry_add(Resolver *r, Sym *first, Sym *sym, const Node *params)
{
    entry_put(r, first, signature_hash(r, params, 1), ENTRY_SIG, sym);
    if (!clause_has_patterns(params))
    {
        entry_put(r, first, signature_hash(r, params, 0), ENTRY_CATCHALL, sym);
    }
}

// A group enters the index when its second definition is read.
static void entry_first(Resolver *r, Sym *first)
{
    if (r->clauses_cap && entry_tail(r, first))
    {
        return;
    }
    entry_put(r, first, first->id, ENTRY_TAIL, first);
    entry_add(r, first, first, callable_params(first->decl));
}

int clause_conflict(Resolver *r, Sym *first, Node *mine, Sym **other)
{
    entry_first(r, first);
    *other = entry_find(r, ENTRY_SIG, first, signature_hash(r, mine, 1), mine);
    if (*other)
    {
        return CLAUSE_SAME;
    }
    *other = entry_find(r, ENTRY_CATCHALL, first, signature_hash(r, mine, 0), mine);
    return *other ? CLAUSE_SHADOWED : CLAUSE_NEW;
}

// Later overloads hang off the first one; only the first sits in the hash bucket.
void clause_link(Resolver *r, Sym *first, Sym *added, Node *mine)
{
    Sym **tail = entry_tail(r, first);
    (*tail)->next_overload = added;
    *tail = added;
    entry_add(r, first, added, mine);
}

// ---- the patterns a parameter takes
// ---------------------------------------------------------------

// The types a pattern can be matched against: v2's resolve_type, reduced to what a pattern reads.
typedef enum
{
    PT_NONE, // not a type a pattern fits (or not known here)
    PT_U8,
    PT_U16,
    PT_U32,
    PT_U64,
    PT_I8,
    PT_I16,
    PT_I32,
    PT_INT,
    PT_I64,
    PT_BOOL,
    PT_STR, // []u8
} PatType;

static int is_signed(PatType t)
{
    return t >= PT_I8 && t <= PT_I64;
}

static uint64_t type_max(PatType t)
{
    switch (t)
    {
    case PT_U8:
        return 0xff;
    case PT_U16:
        return 0xffff;
    case PT_U32:
        return 0xffffffffu;
    case PT_U64:
        return UINT64_MAX;
    case PT_I8:
        return 0x7f;
    case PT_I16:
        return 0x7fff;
    case PT_I32:
    case PT_INT:
        return 0x7fffffff;
    default:
        return 0x7fffffffffffffffull;
    }
}

static int word_is(const char *s, uint32_t len, const char *w)
{
    size_t n = strlen(w);
    return len == n && memcmp(s, w, n) == 0;
}

static PatType prim_type(const char *s, uint32_t len)
{
    static const struct
    {
        const char *name;
        PatType type;
    } prims[] = {{"u8", PT_U8},   {"u16", PT_U16},  {"u32", PT_U32}, {"u64", PT_U64},
                 {"i8", PT_I8},   {"i16", PT_I16},  {"i32", PT_I32}, {"i64", PT_I64},
                 {"int", PT_INT}, {"bool", PT_BOOL}};
    for (size_t i = 0; i < sizeof(prims) / sizeof(prims[0]); i++)
    {
        if (word_is(s, len, prims[i].name))
        {
            return prims[i].type;
        }
    }
    return PT_NONE;
}

static PatType pattern_type(const Resolver *r, const Node *t, const Sym *owner, int depth)
{
    if (!t)
    {
        return PT_NONE;
    }
    if (t->kind == AST_TypeSlice)
    {
        return t->aux != 1 && pattern_type(r, t->TypeSlice.elem, owner, depth) == PT_U8 ? PT_STR
                                                                                        : PT_NONE;
    }
    if (t->kind != AST_TypeName || t->aux)
    {
        return PT_NONE;
    }
    const char *s = res_chars(r, t->tok);
    uint32_t len = res_tok(r, t->tok)->len;
    PatType prim = prim_type(s, len);
    if (prim != PT_NONE)
    {
        return prim;
    }
    if (is_self_name(r, t->tok))
    {
        return PT_NONE;
    }
    const Sym *found = scope_find(owner ? owner->members : r->scope, s, len);
    if (found && found->kind == SYM_FIELD)
    {
        found = scope_find(r->scope, s, len);
    }
    if (found && found->kind == SYM_CONST && !found->owner && found->decl &&
        found->decl->kind == AST_TypeAlias && depth < 32) // `text: []u8`
    {
        return pattern_type(r, found->decl->TypeAlias.type, NULL, depth + 1);
    }
    if (!found && word_is(s, len, "site"))
    {
        return PT_STR;
    }
    return PT_NONE;
}

typedef struct
{
    enum
    {
        PATTERN_VALUE = 1,
        PATTERN_RANGE,
        PATTERN_TEXT,
    } kind;
    uint64_t lo, hi;
    uint32_t tok; // the literal of a string
} Pattern;

// A number's value (decimal or hex, `_` allowed); 0 when it is not one. `*overflow` says it does
// not fit 64 bits.
static int number_value(const char *s, uint32_t len, uint64_t *out, int *overflow)
{
    uint64_t v = 0;
    int over = 0, base = 10, any = 0;
    uint32_t i = 0;
    if (len > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
    {
        base = 16;
        i = 2;
    }
    for (; i < len; i++)
    {
        char ch = s[i];
        if (ch == '_')
        {
            continue;
        }
        int d = ch >= '0' && ch <= '9'                 ? ch - '0'
                : base == 16 && ch >= 'a' && ch <= 'f' ? ch - 'a' + 10
                : base == 16 && ch >= 'A' && ch <= 'F' ? ch - 'A' + 10
                                                       : -1;
        if (d < 0)
        {
            return 0;
        }
        over |= v > (UINT64_MAX - (uint64_t)d) / (uint64_t)base;
        v = v * (uint64_t)base + (uint64_t)d;
        any = 1;
    }
    *out = v;
    *overflow = over;
    return any;
}

// One number of a pattern, at token `tok` (negative: a `-` before it), checked against the
// parameter's type. 0 when it does not fit, or the type is not an integer.
static int pattern_number(const Resolver *r, uint32_t tok, int negative, PatType type,
                          uint64_t *value)
{
    if (type < PT_U8 || type > PT_I64)
    {
        return 0;
    }
    const Token *t = res_tok(r, tok);
    uint64_t v = 0;
    int overflow = 0;
    if (t->kind != TOK_NUMBER || !number_value(r->u->src + t->start, t->len, &v, &overflow))
    {
        overflow = 1;
    }
    uint64_t max = type_max(type);
    uint64_t min = is_signed(type) ? max + 1 : 0; // the largest magnitude a negative may have
    if (overflow || (negative ? v > min : v > max))
    {
        return 0;
    }
    *value = negative ? 0 - v : v;
    return 1;
}

// What a literal parameter takes (the literal token and PAT_* in aux), for a parameter of `type`.
static int pattern_from(const Resolver *r, const Node *n, PatType type, Pattern *out)
{
    const Token *t = res_tok(r, n->tok);
    *out = (Pattern){.kind = PATTERN_VALUE, .tok = n->tok};
    if (n->aux & PAT_TEXT)
    {
        out->kind = PATTERN_TEXT;
        return type == PT_STR;
    }
    if (t->kind == TOK_IDENTIFIER) // true / false
    {
        out->lo = t->len == 4;
        return type == PT_BOOL;
    }
    if (!pattern_number(r, n->tok, (n->aux & PAT_NEG) != 0, type, &out->lo))
    {
        return 0;
    }
    if (!(n->aux & PAT_RANGE))
    {
        return 1;
    }
    out->kind = PATTERN_RANGE;
    out->hi = type_max(type);
    if (!(n->aux & PAT_OPEN))
    {
        uint32_t hi_tok = n->tok + 2 + ((n->aux & PAT_NEG_HI) ? 1 : 0);
        if (!pattern_number(r, hi_tok, (n->aux & PAT_NEG_HI) != 0, type, &out->hi))
        {
            return 0;
        }
    }
    return is_signed(type) ? (int64_t)out->hi >= (int64_t)out->lo : out->hi >= out->lo;
}

// What a pattern parameter takes as an interval of order keys (the value as 64 bits, with the
// sign bit flipped for a signed type, so unsigned order is the value's order). 1: a number or a
// range, 2: a string (its literal in pat->tok), 0: no pattern, or one that does not fit (the
// check of the clause reports it).
static int pattern_span(const Resolver *r, const Node *param, const Sym *owner, Pattern *pat,
                        uint64_t *lo, uint64_t *hi)
{
    PatType t =
        (param->flags & AST_F_PATTERN) ? pattern_type(r, param->Param.type, owner, 0) : PT_NONE;
    if (t == PT_NONE || !pattern_from(r, param, t, pat))
    {
        return 0;
    }
    if (pat->kind == PATTERN_TEXT)
    {
        return 2;
    }
    uint64_t flip = is_signed(t) ? 1ull << 63 : 0;
    *lo = pat->lo ^ flip;
    *hi = (pat->kind == PATTERN_RANGE ? pat->hi : pat->lo) ^ flip;
    return 1;
}

// A string literal's bytes (without its quotes, escapes read); returns their count, of which
// `cap` are written.
static size_t pattern_text(const Resolver *r, uint32_t tok, uint8_t *out, size_t cap)
{
    const Token *t = res_tok(r, tok);
    const char *s = r->u->src + t->start;
    size_t n = 0;
    for (uint32_t i = 1; i + 1 < t->len; i++, n++)
    {
        char ch = s[i];
        if (ch == '\\' && i + 2 < t->len)
        {
            char e = s[++i];
            ch = e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e == '0' ? '\0' : e;
        }
        if (n < cap)
        {
            out[n] = (uint8_t)ch;
        }
    }
    return n;
}

// ---- the clause groups -------------------------------------------------------------------------

typedef struct
{
    uint32_t key; // the parameter types' hash
    uint32_t pos; // order of definition in the chain
} ClauseKey;

typedef struct
{
    uint64_t lo, hi; // order keys; a string: its bytes' hash in lo, length in hi
    uint32_t col;    // the parameter holding the clause's only pattern; strings: | 1u << 31
    uint32_t pos;
    uint32_t tok; // a string's literal
} ClauseSpan;

typedef struct
{
    uint32_t later, earlier; // positions
} ClausePair;

typedef struct
{
    uint32_t first,
        end;      // a group's keys: [first, end) of the sorted array, its definitions in order
    uint32_t pos; // where its first definition is in the chain
} ClauseRun;

static int run_order(const void *x, const void *y)
{
    const ClauseRun *a = x, *b = y;
    return (a->pos > b->pos) - (a->pos < b->pos);
}

typedef struct
{
    Resolver *r;
    VEC(Sym *) syms; // the chain being read
    VEC(ClauseKey) keys;
    VEC(ClauseSpan) spans;
    VEC(ClausePair) pairs;
    VEC(ClauseRun) groups; // the clause groups of the chain
} Chain;

// The last definition of a group: with patterns, no clause after it takes the other values.
static void clause_last(Resolver *r, const Sym *sym)
{
    const Node *params = callable_params(sym->decl);
    if (!clause_has_patterns(params))
    {
        return;
    }
    const Node *ret = callable_ret(sym->decl);
    int nil = !ret || word_is(res_chars(r, ret->tok), res_tok(r, ret->tok)->len, "nil");
    char count[16];
    snprintf(count, sizeof count, "%d", arity(r, params));
    const char *name = resolve_text(r, sym->tok);
    const char *n = strcpy(REGION_NEW(CHECK, char, strlen(count) + 1), count);
    if (nil)
    {
        resolve_warning(r, DIAG_CLAUSES_NO_CATCHALL_WARNING, sym->tok, name, n);
    }
    else
    {
        resolve_error(r, DIAG_CLAUSES_NO_CATCHALL, sym->tok, name, n);
    }
}

static int key_order(const void *x, const void *y)
{
    const ClauseKey *a = x, *b = y;
    return a->key != b->key ? (a->key < b->key ? -1 : 1) : (a->pos > b->pos) - (a->pos < b->pos);
}

static int span_order(const void *x, const void *y)
{
    const ClauseSpan *a = x, *b = y;
    if (a->col != b->col)
    {
        return a->col < b->col ? -1 : 1;
    }
    if (a->lo != b->lo)
    {
        return a->lo < b->lo ? -1 : 1;
    }
    if (a->hi != b->hi && (a->col >> 31))
    {
        return a->hi < b->hi ? -1 : 1;
    }
    return (a->pos > b->pos) - (a->pos < b->pos);
}

static int pair_order(const void *x, const void *y)
{
    const ClausePair *a = x, *b = y;
    return a->later != b->later ? (a->later < b->later ? -1 : 1)
                                : (a->earlier > b->earlier) - (a->earlier < b->earlier);
}

static void pair_add(Chain *c, uint32_t p, uint32_t q)
{
    ClausePair pair = p > q ? (ClausePair){p, q} : (ClausePair){q, p};
    VEC_PUSH(CHECK, &c->pairs, pair);
}

#define TEXT_MAX 4096

static int same_string(const Resolver *r, uint32_t a, uint32_t b)
{
    uint8_t x[TEXT_MAX], y[TEXT_MAX];
    size_t nx = pattern_text(r, a, x, sizeof x), ny = pattern_text(r, b, y, sizeof y);
    return nx == ny && memcmp(x, y, nx < sizeof x ? nx : sizeof x) == 0;
}

// Clauses take disjoint values, as arms do (std.md §8): the order decides nothing but where the
// catch-all goes, so a value two clauses with patterns both take is an error. As for arms, the
// check is on one column: both clauses have their only pattern in the same parameter. With
// patterns in several places the first that matches wins. `group` holds positions in the chain.
static void clause_group(Chain *c, const ClauseKey *group, uint32_t n)
{
    Resolver *r = c->r;
    c->spans.len = 0;
    for (uint32_t i = 0; i < n; i++)
    {
        const Sym *sym = c->syms.data[group[i].pos];
        uint32_t col = 0, k = 0, patterns = 0;
        const Node *only = NULL;
        for (const Node *x = callable_params(sym->decl); x; x = x->next, k++)
        {
            if (x->flags & AST_F_PATTERN)
            {
                patterns++;
                col = k;
                only = x;
            }
        }
        if (patterns != 1)
        {
            continue;
        }
        Pattern pat;
        uint64_t lo, hi;
        int kind = pattern_span(r, only, c->syms.data[group[0].pos]->owner, &pat, &lo, &hi);
        if (!kind)
        {
            continue; // does not fit its type: the check of the clause says so
        }
        if (kind == 2)
        {
            uint8_t text[TEXT_MAX];
            size_t len = pattern_text(r, pat.tok, text, sizeof text);
            lo = sym_hash(text, len < sizeof text ? len : sizeof text, 0);
            hi = len;
            col |= 1u << 31;
        }
        ClauseSpan span = {lo, hi, col, group[i].pos, pat.tok};
        VEC_PUSH(CHECK, &c->spans, span);
    }
    uint32_t spans = c->spans.len;
    if (spans < 2)
    {
        return;
    }
    ClauseSpan *s = c->spans.data;
    qsort(s, spans, sizeof(ClauseSpan), span_order);
    c->pairs.len = 0;
    for (uint32_t i = 0; i < spans;)
    {
        uint32_t j = i + 1;
        if (s[i].col >> 31) // strings: the same bytes, within one run of equal hashes
        {
            while (j < spans && s[j].col == s[i].col && s[j].lo == s[i].lo && s[j].hi == s[i].hi)
            {
                j++;
            }
            for (uint32_t a = i + 1; a < j; a++)
            {
                for (uint32_t b = i; b < a; b++)
                {
                    if (same_string(r, s[a].tok, s[b].tok))
                    {
                        pair_add(c, s[a].pos, s[b].pos);
                        break;
                    }
                }
            }
            i = j;
            continue;
        }
        // numbers: sorted by low end, an interval overlaps one before it when it starts at or
        // before the highest end seen so far
        uint32_t top = i;
        while (j < spans && s[j].col == s[i].col)
        {
            if (s[j].lo <= s[top].hi)
            {
                pair_add(c, s[j].pos, s[top].pos);
            }
            if (s[j].hi > s[top].hi)
            {
                top = j;
            }
            j++;
        }
        i = j;
    }
    if (c->pairs.len) // (none: no array, and qsort is not given NULL)
    {
        qsort(c->pairs.data, c->pairs.len, sizeof(ClausePair), pair_order);
    }
    for (uint32_t i = 0; i < c->pairs.len; i++)
    {
        const Sym *later = c->syms.data[c->pairs.data[i].later];
        const Sym *earlier = c->syms.data[c->pairs.data[i].earlier];
        resolve_error(r, DIAG_CLAUSES_OVERLAP, later->tok, resolve_line(r, earlier->tok), NULL);
    }
}

// One chain of definitions of a name: its groups are the definitions with the same parameter
// types (clauses), found by sorting on the types' hash.
static void clause_chain(Chain *c, Sym *head, uint8_t *seen)
{
    Resolver *r = c->r;
    c->syms.len = 0;
    for (Sym *t = head; t; t = t->next_overload)
    {
        VEC_PUSH(CHECK, &c->syms, t);
        seen[t->id >> 3] |= (uint8_t)(1u << (t->id & 7));
    }
    uint32_t m = c->syms.len;
    c->keys.len = 0;
    c->groups.len = 0;
    for (uint32_t i = 0; i < m; i++)
    {
        ClauseKey k = {signature_hash(r, callable_params(c->syms.data[i]->decl), 0), i};
        VEC_PUSH(CHECK, &c->keys, k);
    }
    ClauseKey *keys = c->keys.data;
    qsort(keys, m, sizeof(ClauseKey), key_order);
    for (uint32_t i = 0; i < m;)
    {
        uint32_t j = i + 1;
        while (j < m && keys[j].key == keys[i].key)
        {
            j++;
        }
        // One run of equal hashes: almost always one group. A collision splits it by comparing.
        while (i < j)
        {
            const Node *rep = callable_params(c->syms.data[keys[i].pos]->decl);
            uint32_t end = i + 1;
            for (uint32_t k = i + 1; k < j; k++)
            {
                if (same_types(r, callable_params(c->syms.data[keys[k].pos]->decl), rep))
                {
                    ClauseKey keep = keys[k];
                    memmove(&keys[end + 1], &keys[end], (k - end) * sizeof(ClauseKey));
                    keys[end++] = keep;
                }
            }
            ClauseRun run = {i, end, keys[i].pos};
            VEC_PUSH(CHECK, &c->groups, run);
            i = end;
        }
    }
    // The groups are found in the order of their types' hash; they are read in the order they are
    // written, so the first error is the first in the file.
    qsort(c->groups.data, c->groups.len, sizeof(ClauseRun), run_order);
    for (uint32_t g = 0; g < c->groups.len; g++)
    {
        const ClauseRun *run = &c->groups.data[g];
        clause_group(c, &keys[run->first], run->end - run->first);
        clause_last(r, c->syms.data[keys[run->end - 1].pos]);
    }
}

void clause_check(Resolver *r)
{
    // Every group of clauses ends with one that takes every value: a call always finds one.
    // Each chain of definitions is read once (its first one has the lowest id), so the check
    // costs what the clauses cost, with n log n sorts in place of pairs.
    Chain c = {.r = r};
    uint8_t *seen = REGION_ZNEW(CHECK, uint8_t, (r->syms.len + 7) / 8 + 1);
    for (uint32_t i = 0; i < r->syms.len; i++)
    {
        Sym *sym = r->syms.data[i];
        if (sym->kind != SYM_METHOD || !(sym->flags & SYM_F_MUT) || (seen[i >> 3] >> (i & 7) & 1))
        {
            continue;
        }
        if (!sym->next_overload)
        {
            clause_last(r, sym); // a definition alone
        }
        else
        {
            clause_chain(&c, sym, seen);
        }
    }
}
