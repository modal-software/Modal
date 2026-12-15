// backend/c/emit.c (v2): the C backend.
//
// Translates one checked Modal file into one self-contained C99 file.
//
//   name: struct { ... }            typedef struct modal_name { ... } modal_name;
//   f(a: u8): u8 { ... }            static uint8_t modal_f(uint8_t v_a) { ... }
//   m(self: T, a: u8): u8 { ... }   static uint8_t modal_T_m(modal_T *self, uint8_t v_a) { ... }
//   u8 f(a: u8) / u8 f(a, b: u8)    modal_f__1 / modal_f__2      (overloads: one C function each)
//   x := expr                       <type of expr> v_x = expr;
//   value.m(a)                      modal_T_m(&value, a)
//   T.m(a)                          modal_T_m(&(modal_T){0}, a)   (a constructor: fresh zero value)
//   self.field                      self->field
//   main(): u8                      int main(void) { return (int)modal_main(); }
//
// Everything it needs was decided by the front-end: unit->types gives the type of every
// expression and unit->refs the declaration behind every name and call. What the backend
// cannot translate yet is reported as an error at the construct, never silently dropped.
//
// Output is streamed: types, globals and prototypes first (they need only declarations),
// then each function as the checker hands it over, then the entry point.
#include "v2/compiler/backend/backend.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
    Unit *u;
    FILE *out;
    int errors;
    int indent;
    SymId fn;   // the function being written
    size_t len; // bytes waiting in buf
    char buf[1 << 16];
    // The whole program, in memory until the end: only the pieces main reaches are written
    // (keep_reached). A piece is a prototype, a function or a type descriptor, by its C name.
    char *mem;
    size_t mem_len, mem_cap;
    NodeId handled; // `n, e := f()`: the call whose result the binding unpacks
    int tail;       // the statement being written is a void function's last act (a call there: M_TAIL)
    // An array result is written in the caller's place: the function takes it as `m_ret` (sret).
    const char *dest; // emit_call: that place for the call being written, or NULL: a temporary
    int musttail;     // emit_call: the call is written as a tail call (M_TAIL before it)
    NameId result;    // the local the function returns, which lives in m_ret itself (0: none)
    int piece_open; // a piece is being written: started at piece_at
    size_t piece_at;
    char piece_name[96];
} Emit;

typedef struct
{
    size_t from, to; // bytes of Emit.mem
    uint32_t name;   // offset of its name in piece_names
    uint8_t kept;
} Piece;
static Piece *pieces;
static size_t npieces, pieces_cap;
static char *piece_names;
static size_t piece_names_len, piece_names_cap;

static void emit_expr(Emit *e, NodeId id);
static void emit_match(Emit *e, NodeId id);
static void emit_match_as(Emit *e, NodeId id, int returned);


// ---- output helpers --------------------------------------------------------------------------

// Output goes through one 64 KB buffer and is written in large pieces. Almost everything
// emitted is a fixed string or a slice of the source, so it is copied straight in: nothing
// on this path goes through printf.
static void mem_append(Emit *e, const char *text, size_t n)
{
    if (e->mem_len + n > e->mem_cap)
    {
        size_t cap = e->mem_cap ? e->mem_cap : (1u << 20);
        while (cap < e->mem_len + n)
        {
            cap *= 2;
        }
        e->mem = realloc(e->mem, cap);
        if (!e->mem)
        {
            fprintf(stderr, "fatal: out of memory\n");
            exit(2);
        }
        e->mem_cap = cap;
    }
    memcpy(e->mem + e->mem_len, text, n);
    e->mem_len += n;
}

static void flush(Emit *e)
{
    mem_append(e, e->buf, e->len);
    e->len = 0;
}

static inline void put_n(Emit *e, const char *text, size_t n)
{
    if (e->len + n > sizeof(e->buf))
    {
        flush(e);
        if (n > sizeof(e->buf))
        {
            mem_append(e, text, n);
            return;
        }
    }
    char *to = e->buf + e->len;
    e->len += n;
    if (n <= 16) // most pieces are a few bytes: cheaper than a call into memcpy
    {
        while (n--)
        {
            *to++ = *text++;
        }
        return;
    }
    memcpy(to, text, n);
}

static void put(Emit *e, const char *text)
{
    put_n(e, text, strlen(text));
}

// A string literal: its length is known at compile time.
#define PUT(e, literal) put_n((e), literal, sizeof(literal) - 1)

static inline void put_c(Emit *e, char ch)
{
    if (e->len == sizeof(e->buf))
    {
        flush(e);
    }
    e->buf[e->len++] = ch;
}

static void out_indent(Emit *e)
{
    static const char spaces[] = "                                                                ";
    size_t n = (size_t)e->indent * 4;
    put_n(e, spaces, n < sizeof(spaces) - 1 ? n : sizeof(spaces) - 1);
}

static void out_tok(Emit *e, uint32_t tok)
{
    const Token *t = TOK(e->u, tok);
    put_n(e, TSTART(t), t->len);
}

static void unsupported(Emit *e, uint32_t tok, const char *what)
{
    diag_at(e->u, tok, "error", "backend c: %s is not supported yet", what);
    e->errors++;
}

// ---- names and types -------------------------------------------------------------------------

static void out_sym_name(Emit *e, SymId s)
{
    int len;
    const char *name = symbol_name(s, &len);
    put_n(e, name, (size_t)len);
}

// modal_<struct>_<name>, with __<parameter count> for the overloadable (type-first) form.
// A clause's place among the definitions of its name with as many parameters (0: the first,
// which calls go to). A name is mangled at every call, so the places of a whole chain are
// counted once, on its first use: n clauses cost n, not n² (backend_c_begin empties it).
static uint32_t *clause_places; // 1 + the place, by SymId; 0: not counted yet
static size_t clause_places_cap;

static int clause_index(const Unit *home, SymId fn)
{
    if (fn < clause_places_cap && clause_places[fn])
    {
        return (int)clause_places[fn] - 1;
    }
    SymId first = scope_find_token(SYM(fn)->owner ? scope_at(SYM(SYM(fn)->owner)->scope_ref) : home->scope,
                                   TOK(home, SYM(fn)->tok));
    SymId last = first;
    for (SymId s = first; s; s = SYM(s)->next_overload)
    {
        last = s > last ? s : last;
    }
    if (!first || last >= clause_places_cap)
    {
        size_t cap = clause_places_cap ? clause_places_cap : 1024;
        while (cap <= last || cap <= fn)
        {
            cap *= 2;
        }
        uint32_t *grown = (uint32_t *)realloc(clause_places, cap * sizeof(uint32_t));
        if (!grown)
        {
            return sema_clause_index((Unit *)home, fn);
        }
        memset(grown + clause_places_cap, 0, (cap - clause_places_cap) * sizeof(uint32_t));
        clause_places = grown;
        clause_places_cap = cap;
    }
    enum { ARITIES = 64 };
    uint32_t seen[ARITIES] = {0};
    int found = 0;
    for (SymId s = first; s; s = SYM(s)->next_overload)
    {
        if (SYM(s)->kind != SYM_METHOD)
        {
            continue;
        }
        int arity = 0;
        for (NodeId p = sema_fn_params(home, s); p; p = NEXT(home, p))
        {
            arity++;
        }
        if (arity >= ARITIES)
        {
            continue; // counted by sema_clause_index, one by one
        }
        clause_places[s] = 1 + seen[arity]++;
        found |= s == fn;
    }
    return found ? (int)clause_places[fn] - 1 : sema_clause_index((Unit *)home, fn);
}

static void out_fn_name(Emit *e, SymId fn)
{
    if (SYM(fn)->flags & SYM_F_LITERAL) // anonymous: named by its symbol
    {
        char name[32];
        snprintf(name, sizeof(name), "m__lit%u", (unsigned)fn);
        put(e, name);
        return;
    }
    const Unit *home = &cx.units[SYM(fn)->unit];
    PUT(e, "m_");
    if (home->id != 0) // a function of another file: its file's number keeps the names apart
    {
        char prefix[16];
        snprintf(prefix, sizeof(prefix), "u%u_", (unsigned)home->id);
        put(e, prefix);
    }
    if (SYM(fn)->owner)
    {
        out_sym_name(e, SYM(fn)->owner);
        PUT(e, "_");
    }
    out_sym_name(e, fn);
    if (sema_spec_index(fn)) // made for one type: one C function per specialization
    {
        char k[16];
        snprintf(k, sizeof(k), "__s%d", sema_spec_index(fn));
        put(e, k);
    }
    if (SYM(fn)->flags & SYM_F_MUT)
    {
        int arity = 0;
        for (NodeId p = sema_fn_params(home, fn); p; p = NEXT(home, p))
        {
            arity++;
        }
        char digits[12];
        int n = 0;
        do
        {
            digits[n++] = (char)('0' + arity % 10);
            arity /= 10;
        } while (arity);
        PUT(e, "__");
        while (n)
        {
            put_c(e, digits[--n]);
        }
        // a later clause of the same arity: _2, _3, ... (calls go to the first)
        int clause = clause_index(home, fn);
        if (clause > 0)
        {
            put_c(e, '_');
            clause++;
            n = 0;
            do
            {
                digits[n++] = (char)('0' + clause % 10);
                clause /= 10;
            } while (clause);
            while (n)
            {
                put_c(e, digits[--n]);
            }
        }
    }
}

// ---- errors (guards.md §5) ---------------------------------------------------------------------
//
// A function that says `, error` returns `m_res_N` (N: its value's type), `{ v, e }`; one per type,
// so a call returns the very type its caller returns.
static uint8_t *res_emitted;
static size_t res_cap;

static void out_res_name(Emit *e, TypeId t)
{
    char name[32];
    snprintf(name, sizeof(name), "m_res_%u", (unsigned)t);
    put(e, name);
}

static void out_type(Emit *e, TypeId t, uint32_t at);
static void emit_res_type(Emit *e, TypeId t)
{
    if (t >= res_cap)
    {
        size_t cap = res_cap ? res_cap : 64;
        while (cap <= t)
        {
            cap *= 2;
        }
        uint8_t *grown = calloc(cap, 1);
        if (res_emitted)
        {
            memcpy(grown, res_emitted, res_cap);
            free(res_emitted);
        }
        res_emitted = grown;
        res_cap = cap;
    }
    if (res_emitted[t])
    {
        return;
    }
    res_emitted[t] = 1;
    PUT(e, "typedef struct { ");
    if (t != T_VOID)
    {
        out_type(e, t, 0);
        PUT(e, " v; ");
    }
    PUT(e, "uint64_t e; } ");
    out_res_name(e, t);
    PUT(e, ";\n");
}

// C returns no array: a function whose result is `[N]T` returns `m_arr_N { T a[N]; }` (N: the type).
static int is_array_type(TypeId t)
{
    return type_kind(t) == T_ARRAY;
}

// Is fn's result an array written in the caller's place? (Its C result is void; `m_ret` first.)
static int returns_array(SymId fn)
{
    return fn && !sema_fn_two(fn) && is_array_type(sema_fn_ret(&cx.units[SYM(fn)->unit], fn));
}

static uint8_t *arr_emitted;
static size_t arr_cap;

static void out_arr_name(Emit *e, TypeId t)
{
    char name[32];
    snprintf(name, sizeof(name), "m_arr_%u", (unsigned)t);
    put(e, name);
}

static void emit_arr_type(Emit *e, TypeId t)
{
    if (t >= arr_cap)
    {
        size_t cap = arr_cap ? arr_cap : 64;
        while (cap <= t)
        {
            cap *= 2;
        }
        uint8_t *grown = calloc(cap, 1);
        if (arr_emitted)
        {
            memcpy(grown, arr_emitted, arr_cap);
            free(arr_emitted);
        }
        arr_emitted = grown;
        arr_cap = cap;
    }
    if (arr_emitted[t])
    {
        return;
    }
    arr_emitted[t] = 1;
    char len[32];
    PUT(e, "typedef struct { ");
    out_type(e, type_ref(t), 0);
    snprintf(len, sizeof(len), " a[%u]; } ", type_len(t));
    put(e, len);
    out_arr_name(e, t);
    PUT(e, ";\n");
}

// An array value as its struct `m_arr_t` (an array field holds one, emit_struct): a call gives
// one already; an array where it is (a local, a parameter, a field) is read through the struct.
static void emit_expr(Emit *e, NodeId id);
static void emit_call(Emit *e, NodeId id);
static void emit_arr_value(Emit *e, NodeId id, TypeId t)
{
    const AstNode *n = NODE(e->u, id);
    while (n->kind == AST_PAREN_GROUP)
    {
        id = n->a;
        n = NODE(e->u, id);
    }
    if (n->kind == AST_CALL && sema_primitive(e->u, id) == PRIM_NONE)
    {
        emit_call(e, id);
        return;
    }
    PUT(e, "(*(const ");
    out_arr_name(e, t);
    PUT(e, " *)(");
    emit_expr(e, id);
    PUT(e, "))");
}

// `return` of the function being written, when it says `, error`: the value with no error, or an
// error and no value.
static void emit_as(Emit *e, NodeId id, TypeId want);
static void emit_fail_return(Emit *e, NodeId value, TypeId ret)
{
    if (e->fn && sema_fn_nil(e->fn)) // `, nil`: .e is the side, 1 for nil
    {
        if (value && NODE(e->u, value)->kind == AST_CALL && sema_fn_nil(e->u->refs[value]))
        {
            NodeId saved = e->handled;
            e->handled = value;
            PUT(e, "return ");
            emit_expr(e, value); // `return find(k)`: its value and its side, as they are
            e->handled = saved;
            PUT(e, ";\n");
            return;
        }
        PUT(e, "return (");
        out_res_name(e, ret);
        if (value && e->u->types[value] == T_NIL)
        {
            PUT(e, "){ .e = 1 };\n");
            return;
        }
        PUT(e, "){ ");
        if (value)
        {
            PUT(e, ".v = ");
            emit_as(e, value, ret);
            PUT(e, ", ");
        }
        PUT(e, ".e = 0 };\n");
        return;
    }
    PUT(e, "return (");
    out_res_name(e, ret);
    PUT(e, "){ ");
    if (value && e->u->types[value] == T_ERROR && ret != T_ERROR)
    {
        PUT(e, ".e = ");
        emit_as(e, value, T_ERROR);
    }
    else
    {
        if (value && ret != T_VOID)
        {
            PUT(e, ".v = ");
            emit_as(e, value, ret);
            PUT(e, ", ");
        }
        PUT(e, ".e = 0");
    }
    PUT(e, " };\n");
}

// An error not handled here (`err`, a C expression): this function returns it.
static void emit_error_up(Emit *e, const char *err)
{
    TypeId ret = e->fn ? sema_fn_ret(&cx.units[SYM(e->fn)->unit], e->fn) : T_VOID;
    PUT(e, "if (");
    put(e, err);
    PUT(e, ") return ");
    if (e->fn && sema_fn_fails(e->fn))
    {
        PUT(e, "(");
        out_res_name(e, ret);
        PUT(e, "){ .e = ");
        put(e, err);
        PUT(e, " }");
    }
    else
    {
        put(e, err);
    }
    PUT(e, "; ");
}

// ---- pieces: what main does not reach is not written -------------------------------------------

static void piece_begin(Emit *e, const char *name, size_t n)
{
    flush(e);
    e->piece_open = 1;
    e->piece_at = e->mem_len;
    if (n >= sizeof(e->piece_name))
    {
        n = sizeof(e->piece_name) - 1;
    }
    memcpy(e->piece_name, name, n);
    e->piece_name[n] = 0;
}

// A function's piece, by its C name.
static void piece_begin_fn(Emit *e, SymId fn)
{
    flush(e);
    out_fn_name(e, fn);
    char name[96];
    size_t n = e->len < sizeof(name) ? e->len : sizeof(name) - 1;
    memcpy(name, e->buf, n);
    e->len = 0;
    piece_begin(e, name, n);
}

static void piece_end(Emit *e)
{
    if (!e->piece_open)
    {
        return;
    }
    flush(e);
    e->piece_open = 0;
    size_t n = strlen(e->piece_name) + 1;
    if (piece_names_len + n > piece_names_cap)
    {
        piece_names_cap = piece_names_cap ? piece_names_cap * 2 : 4096;
        while (piece_names_cap < piece_names_len + n)
        {
            piece_names_cap *= 2;
        }
        piece_names = realloc(piece_names, piece_names_cap);
    }
    if (npieces == pieces_cap)
    {
        pieces_cap = pieces_cap ? pieces_cap * 2 : 256;
        pieces = realloc(pieces, pieces_cap * sizeof(Piece));
    }
    if (!piece_names || !pieces)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    memcpy(piece_names + piece_names_len, e->piece_name, n);
    pieces[npieces++] = (Piece){e->piece_at, e->mem_len, (uint32_t)piece_names_len, 0};
    piece_names_len += n;
}

static int is_name_byte(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

// Keeps every piece named in kept text, from the text outside any piece (the prelude, the
// types, the module values, the entry point that calls main) on, then writes what is kept.
// A function only the compiler ran (a module-level value's), or that nothing calls, is not in
// the program: the same as the machine-code backends, which link only what main reaches.
// Structs made after the types were written: a type function's, when a body named it
// (`p: pair(u8) = {}`). They are written at the end, then moved to where the types end, and the
// pieces after that place move with them.
static size_t types_end;
static SymId types_syms;
static void emit_struct_after_fields(Emit *e, SymId st, uint8_t *defined);
static int heap_used; // a `[n]T` local was written: m__heap_give is defined at the end
static int c_struct(SymId st);
static void out_struct_name(Emit *e, SymId st);

static void late_structs(Emit *e)
{
    if (types_syms >= cx.syms.size)
    {
        return;
    }
    Unit *saved = e->u;
    size_t from = e->mem_len;
    for (SymId st = types_syms; st < cx.syms.size; st++)
    {
        if (c_struct(st))
        {
            PUT(e, "typedef struct ");
            out_struct_name(e, st);
            put_c(e, ' ');
            out_struct_name(e, st);
            PUT(e, ";\n");
        }
    }
    uint8_t *defined = calloc(cx.syms.size, 1);
    for (SymId st = 1; st < types_syms; st++)
    {
        defined[st] = 1; // written with the others
    }
    for (SymId st = types_syms; st < cx.syms.size; st++)
    {
        emit_struct_after_fields(e, st, defined);
    }
    free(defined);
    flush(e);
    e->u = saved;
    size_t n = e->mem_len - from;
    if (!n)
    {
        return;
    }
    char *moved = malloc(n);
    memcpy(moved, e->mem + from, n);
    memmove(e->mem + types_end + n, e->mem + types_end, from - types_end);
    memcpy(e->mem + types_end, moved, n);
    free(moved);
    for (size_t k = 0; k < npieces; k++)
    {
        pieces[k].from += pieces[k].from >= types_end ? n : 0;
        pieces[k].to += pieces[k].to > types_end ? n : 0;
    }
}

static void keep_reached(Emit *e)
{
    // pieces are in output order and do not overlap; names go into a small open hash
    size_t cap = 16;
    while (cap < npieces * 2 + 2)
    {
        cap *= 2;
    }
    int32_t *table = malloc(cap * sizeof(int32_t)); // first piece of each name, -1: empty
    int32_t *next = malloc((npieces + 1) * sizeof(int32_t)); // the next piece of the same name
    if (!table || !next)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    for (size_t k = 0; k < cap; k++)
    {
        table[k] = -1;
    }
#define NAME_HASH(p, n) (hash_bytes((p), (n), 0) & (cap - 1))
    for (size_t k = npieces; k-- > 0;)
    {
        const char *nm = piece_names + pieces[k].name;
        size_t h = NAME_HASH(nm, strlen(nm));
        while (table[h] >= 0 && strcmp(piece_names + pieces[table[h]].name, nm) != 0)
        {
            h = (h + 1) & (cap - 1);
        }
        next[k] = table[h];
        table[h] = (int32_t)k;
    }
    // (the gaps between pieces, and what follows the last one)
    size_t *gaps = malloc((npieces + 1) * 2 * sizeof(size_t));
    size_t ngaps = 0;
    size_t at = 0;
    for (size_t k = 0; k < npieces; k++)
    {
        gaps[ngaps++] = at;
        gaps[ngaps++] = pieces[k].from;
        at = pieces[k].to;
    }
    gaps[ngaps++] = at;
    gaps[ngaps++] = e->mem_len;
    // a worklist of ranges: the gaps first, then each piece as it is kept
    size_t *work = malloc(((npieces + 1) * 2 + ngaps) * sizeof(size_t));
    size_t nwork = 0;
    for (size_t k = 0; k < ngaps; k++)
    {
        work[nwork++] = gaps[k];
    }
    while (nwork)
    {
        size_t to = work[--nwork], from = work[--nwork];
        for (size_t i = from; i < to;)
        {
            if (!is_name_byte(e->mem[i]) || (i > from && is_name_byte(e->mem[i - 1])))
            {
                i++;
                continue;
            }
            size_t j = i;
            while (j < to && is_name_byte(e->mem[j]))
            {
                j++;
            }
            if (e->mem[i] == 'm' && j - i > 2 && e->mem[i + 1] == '_') // every piece is named m_...
            {
                size_t h = NAME_HASH(e->mem + i, j - i);
                while (table[h] >= 0)
                {
                    const char *nm = piece_names + pieces[table[h]].name;
                    if (strlen(nm) == j - i && memcmp(nm, e->mem + i, j - i) == 0)
                    {
                        for (int32_t k = table[h]; k >= 0; k = next[k])
                        {
                            if (!pieces[k].kept)
                            {
                                pieces[k].kept = 1;
                                work[nwork++] = pieces[k].from;
                                work[nwork++] = pieces[k].to;
                            }
                        }
                        break;
                    }
                    h = (h + 1) & (cap - 1);
                }
            }
            i = j;
        }
    }
#undef NAME_HASH
    at = 0;
    for (size_t k = 0; k < npieces; k++)
    {
        fwrite(e->mem + at, 1, pieces[k].from - at, e->out);
        if (pieces[k].kept)
        {
            fwrite(e->mem + pieces[k].from, 1, pieces[k].to - pieces[k].from, e->out);
        }
        at = pieces[k].to;
    }
    fwrite(e->mem + at, 1, e->mem_len - at, e->out);
    free(table);
    free(next);
    free(gaps);
    free(work);
    free(e->mem);
    e->mem = NULL;
    e->mem_len = e->mem_cap = 0;
    npieces = 0;
    piece_names_len = 0;
}

// A struct's C name: m_<name>, or m_u<file>_<name> for one declared in another file.
static void out_struct_name(Emit *e, SymId st)
{
    PUT(e, "m_");
    if (SYM(st)->unit != 0)
    {
        char prefix[16];
        snprintf(prefix, sizeof(prefix), "u%u_", (unsigned)SYM(st)->unit);
        put(e, prefix);
    }
    out_sym_name(e, st);
}

// A parameter's C name: v_<name>, or v__<index> for a pattern, which has no name.
static void out_param_name(Emit *e, NodeId param, int index)
{
    if (NODE(e->u, param)->flags & AST_F_PATTERN)
    {
        PUT(e, "v__");
        put_c(e, (char)('0' + index / 10 % 10));
        put_c(e, (char)('0' + index % 10));
        return;
    }
    PUT(e, "v_");
    out_tok(e, NODE(e->u, param)->tok);
}

static void out_type(Emit *e, TypeId t, uint32_t at)
{
    static const char *const prims[T__PRIM_COUNT] = {
        [T_VOID] = "void",    [T_BOOL] = "bool",    [T_U8] = "uint8_t", [T_U16] = "uint16_t",
        [T_U32] = "uint32_t", [T_U64] = "uint64_t", [T_I8] = "int8_t",  [T_I16] = "int16_t",
        [T_I32] = "int32_t",  [T_I64] = "int64_t",  [T_INT] = "int",    [T_INT_LIT] = "int",
        [T_STR] = "m_str",     [T_ERROR] = "uint64_t",
    };
    TypeKind k = type_kind(t);

    if (k < T__PRIM_COUNT && prims[k])
    {
        put(e, prims[k]);
    }
    else if (k == T_STRUCT)
    {
        out_struct_name(e, type_ref(t));
    }
    else if (k == T_DYN || k == T_DYN_MUT)
    {
        PUT(e, "m_dyn");
    }
    else if (k == T_PTR && type_kind(type_ref(t)) == T_ARRAY) // *[N]T: a pointer to its first element
    {
        out_type(e, type_ref(type_ref(t)), at);
        PUT(e, " *");
    }
    else if (k == T_PTR)
    {
        out_type(e, type_ref(t), at);
        PUT(e, " *");
    }
    else
    {
        char name[64];
        char what[96];
        snprintf(what, sizeof(what), "a value of type %s", type_str(t, name, sizeof(name)));
        unsupported(e, at, what);
        PUT(e, "int");
    }
}

static int is_self_ident(const Unit *u, NodeId id)
{
    const AstNode *n = NODE(u, id);
    const Token *t = TOK(u, n->tok);
    return n->kind == AST_IDENT && is_self_token(TSTART(t), (int)t->len);
}

// ---- expressions -----------------------------------------------------------------------------

static int literal_above_i64(const Unit *u, NodeId id);

// Emits `id` where a value of type `want` is expected. `self` is a reference, so a struct
// value may stand where *T is wanted: its address is taken.
// ---- type descriptors (std's type and its member table) as C data ----------------------------
//
// C relocates addresses in data itself, so a descriptor is a static object: std's type, and for
// a struct its member table, each `of` the address of its field type's descriptor. Made in
// begin for every type known then; one met only later is given as a value with no members.
static int c_struct(SymId st);
static uint8_t *c_desc;  // per TypeId: 1 when m_desc_<t> exists
static size_t c_desc_cap;

static int c_has_desc(TypeId t)
{
    return t < c_desc_cap && c_desc[t];
}

static void out_desc_value(Emit *e, TypeId t) // std's type for t, as a C value
{
    char num[160];
    if (c_has_desc(t))
    {
        snprintf(num, sizeof(num), "m_desc_%u", (unsigned)t);
        put(e, num);
        return;
    }
    uint64_t d[4];
    sema_type_desc(t, d);
    PUT(e, "((");
    out_struct_name(e, sema_std_type());
    snprintf(num, sizeof(num), "){ %lluull, %lluull, %lluull, %lluull, 0 })", (unsigned long long)d[0],
             (unsigned long long)d[1], (unsigned long long)d[2], (unsigned long long)d[3]);
    put(e, num);
}

static void out_desc_address(Emit *e, TypeId t)
{
    if (c_has_desc(t))
    {
        char num[48];
        snprintf(num, sizeof(num), "(&m_desc_%u)", (unsigned)t);
        put(e, num);
        return;
    }
    PUT(e, "&");
    out_desc_value(e, t);
}

static void c_desc_collect(TypeId t)
{
    if (type_kind(t) == T_TYPE)
    {
        t = type_make(T_STRUCT, type_ref(t));
    }
    if (t >= c_desc_cap)
    {
        size_t cap = c_desc_cap ? c_desc_cap : 256;
        while (cap <= t)
        {
            cap *= 2;
        }
        c_desc = realloc(c_desc, cap);
        memset(c_desc + c_desc_cap, 0, cap - c_desc_cap);
        c_desc_cap = cap;
    }
    if (c_desc[t])
    {
        return;
    }
    c_desc[t] = 1;
    if (type_kind(t) == T_STRUCT)
    {
        SymId st = type_ref(t);
        Unit *home = &cx.units[SYM(st)->unit];
        for (NodeId m = NODE(home, SYM(st)->decl)->a; m; m = NEXT(home, m))
        {
            if (NODE(home, m)->kind == AST_FIELD_DECL)
            {
                c_desc_collect(sema_type_of(home, NODE(home, m)->a, st));
            }
        }
    }
}

static void emit_descriptors(Emit *e)
{
    SymId st = sema_std_type();
    if (!st)
    {
        return;
    }
    SymId member = scope_find(cx.units[SYM(st)->unit].scope, "member", 6);
    for (TypeId t = T_BOOL; t < T__PRIM_COUNT; t++)
    {
        if (t != T_NIL && t != T_INT_LIT && t != T_EXTERN && t != T_MODULE && type_layout(t).size)
        {
            c_desc_collect(t);
        }
    }
    for (SymId s = 1; s < cx.syms.size; s++)
    {
        if (c_struct(s))
        {
            c_desc_collect(type_make(T_STRUCT, s));
        }
    }
    char line[200];
    for (TypeId t = 0; t < c_desc_cap; t++) // declared first: a member table points at any of them
    {
        if (c_desc[t])
        {
            snprintf(line, sizeof(line), "m_desc_%u", (unsigned)t);
            piece_begin(e, line, strlen(line));
            PUT(e, "static __attribute__((unused)) ");
            out_struct_name(e, st);
            snprintf(line, sizeof(line), " m_desc_%u;\n", (unsigned)t);
            put(e, line);
            piece_end(e);
        }
    }
    for (TypeId t = 0; t < c_desc_cap; t++)
    {
        if (!c_desc[t])
        {
            continue;
        }
        uint64_t d[4];
        sema_type_desc(t, d);
        snprintf(line, sizeof(line), "m_desc_%u", (unsigned)t);
        piece_begin(e, line, strlen(line)); // its member table and itself
        if (d[3] && member && type_kind(t) == T_STRUCT)
        {
            SymId s = type_ref(t);
            Unit *home = &cx.units[SYM(s)->unit];
            PUT(e, "static __attribute__((unused)) ");
            out_struct_name(e, member);
            snprintf(line, sizeof(line), " m_desc_%u_m[] = {", (unsigned)t);
            put(e, line);
            for (NodeId m = NODE(home, SYM(s)->decl)->a; m; m = NEXT(home, m))
            {
                if (NODE(home, m)->kind != AST_FIELD_DECL)
                {
                    continue;
                }
                TypeId ft = sema_type_of(home, NODE(home, m)->a, s);
                snprintf(line, sizeof(line), " { %uull, &m_desc_%u },", (unsigned)layout_member_offset(s, m),
                         (unsigned)(type_kind(ft) == T_TYPE ? type_make(T_STRUCT, type_ref(ft)) : ft));
                put(e, line);
            }
            PUT(e, " };\n");
        }
        PUT(e, "static ");
        out_struct_name(e, st);
        snprintf(line, sizeof(line), " m_desc_%u = { %lluull, %lluull, %lluull, %lluull, ", (unsigned)t,
                 (unsigned long long)d[0], (unsigned long long)d[1], (unsigned long long)d[2],
                 (unsigned long long)d[3]);
        put(e, line);
        if (d[3] && member && type_kind(t) == T_STRUCT)
        {
            snprintf(line, sizeof(line), "m_desc_%u_m };\n", (unsigned)t);
        }
        else
        {
            snprintf(line, sizeof(line), "0 };\n");
        }
        put(e, line);
        piece_end(e);
    }
    PUT(e, "\n");
}

static void emit_as(Emit *e, NodeId id, TypeId want)
{
    TypeId have = e->u->types[id];
    TypeId named = sema_named_type(e->u, id);
    if (named != T_NONE && sema_std_type() && want == type_make(T_STRUCT, sema_std_type()))
    {
        out_desc_value(e, named); // `describe(point)`: the type's descriptor
        return;
    }
    if (sema_is_any_ref(want) && type_kind(have) == T_PTR && !sema_is_any_ref(have))
    {
        char tid[48];
        PUT(e, "(&(");
        out_struct_name(e, type_ref(type_ref(want)));
        PUT(e, "){ .at = (uint64_t)(uintptr_t)(");
        emit_expr(e, id);
        PUT(e, "), .of = ");
        out_desc_address(e, type_ref(have));
        PUT(e, " })");
        (void)tid;
        return;
    }
    if (type_is_slice(want) && !type_is_slice(have)) // an array (or a reference to one): its address and length
    {
        TypeId a = type_kind(have) == T_PTR ? type_ref(have) : have;
        char len[40];
        snprintf(len, sizeof(len), "), %lluull})", (unsigned long long)type_len(a));
        PUT(e, "((m_dyn){(const void *)(");
        emit_expr(e, id);
        put(e, len);
        return;
    }
    if (type_kind(want) == T_PTR && type_kind(have) == T_STRUCT)
    {
        if (is_self_ident(e->u, id))
        {
            PUT(e, "self");
            return;
        }
        const AstNode *n = NODE(e->u, id);
        while (n->kind == AST_PAREN_GROUP)
        {
            n = NODE(e->u, n->a);
        }
        if (n->kind == AST_CALL) // a struct a call returned: kept in a one-element array
        {
            PUT(e, "((");
            out_type(e, have, NODE(e->u, id)->tok);
            PUT(e, "[1]){");
            emit_expr(e, id);
            PUT(e, "})");
            return;
        }
        PUT(e, "(&");
        emit_expr(e, id);
        PUT(e, ")");
        return;
    }
    emit_expr(e, id);
}

// An integer literal too large for a long long is C's unsigned long long: printed unsigned.
// An unsized constant (`n := 5`) is written as the literal of its value, so the same holds.
static int literal_above_i64(const Unit *u, NodeId id)
{
    const AstNode *n = NODE(u, id);
    while (n->kind == AST_PAREN_GROUP)
    {
        id = n->a;
        n = NODE(u, n->a);
    }
    uint64_t bits;
    int neg;
    if ((n->kind == AST_IDENT || n->kind == AST_SELECTOR) && sema_unsized_value(u, id, &bits, &neg))
    {
        return !neg && bits > 0x7fffffffffffffffull;
    }
    if (n->kind != AST_NUMBER_LIT)
    {
        return 0;
    }
    const Token *t = TOK(u, n->tok);
    uint64_t v = 0;
    return number_value(TSTART(t), t->len, &v, NULL) && v > 0x7fffffffffffffffull;
}

// The adapter that lets the sink helpers call `put` (one per put method, see backend_c_begin).
static void out_sink_name(Emit *e, SymId method)
{
    char buf[32];
    snprintf(buf, sizeof(buf), "m_sink_%u", (unsigned)method);
    put(e, buf);
}

// print(e) with more names than this calls m__error_text, made once at the end (as the native
// backend's out.error); with fewer, the tests are written in place.
#define ERRORS_INLINE 8
static int error_text_used;

// write(a, b) / print(a, b): one runtime call per argument, chosen by its type. write emits
// its arguments as they are; print puts a space between them and a newline after. With a
// `put` (AST_F_SINK), the first argument is the `out` every byte goes to.
static void put_c_bytes(Emit *e, const uint8_t *b, size_t n);
static void emit_output(Emit *e, NodeId args, int newline, SymId sink)
{
    NodeId out = 0;
    if (sink)
    {
        out = args;
        args = NEXT(e->u, args);
    }
#define OPEN(fn)                                                                                   \
    do                                                                                             \
    {                                                                                              \
        if (sink)                                                                                  \
        {                                                                                          \
            PUT(e, "m_sink_" fn "(");                                                              \
            emit_as(e, out, type_make(T_PTR, type_make(T_STRUCT, SYM(sink)->owner)));             \
            PUT(e, ", ");                                                                          \
            out_sink_name(e, sink);                                                                \
            PUT(e, ", ");                                                                          \
        }                                                                                          \
        else                                                                                       \
        {                                                                                          \
            PUT(e, "m_write_" fn "(");                                                             \
        }                                                                                          \
    } while (0)
    PUT(e, "(");
    for (NodeId a = args; a; a = NEXT(e->u, a))
    {
        TypeId t = e->u->types[a];
        if (newline && a != args)
        {
            OPEN("str"); // print separates its arguments
            PUT(e, "M_STR(\" \")), ");
        }
        if (type_kind(t) == T_FUNC) // a function value: its name and signature (std.md §13)
        {
            char text[512];
            size_t len = sema_fn_text(e->u, type_ref(t), text, sizeof(text));
            OPEN("str");
            PUT(e, "M_STR(");
            put_c_bytes(e, (const uint8_t *)text, len);
            PUT(e, ")), ");
            continue;
        }
        if (t == T_ERROR) // print(e): its name, or `error N`
        {
            uint32_t ne;
            const uint64_t *ids = sema_errors(&ne);
            char line[160], var[32];
            snprintf(var, sizeof(var), "m_e%u", (unsigned)a);
            PUT(e, "({ uint64_t ");
            put(e, var);
            PUT(e, " = ");
            emit_expr(e, a);
            PUT(e, "; ");
            if (ne > ERRORS_INLINE && !sink)
            {
                // past a few names, one routine for the program writes it: a call per print
                error_text_used = 1;
                PUT(e, "m__write_error(");
                put(e, var);
                PUT(e, "); }), ");
                continue;
            }
            if (ne > ERRORS_INLINE)
            {
                // with a `put`: the routine gives the name, the put writes it
                error_text_used = 1;
                PUT(e, "m_str m_t");
                put(e, var + 3);
                PUT(e, "; if (m__error_text(");
                put(e, var);
                PUT(e, ", &m_t");
                put(e, var + 3);
                PUT(e, ")) ");
                OPEN("str");
                PUT(e, "m_t");
                put(e, var + 3);
                PUT(e, "); else ");
            }
            for (uint32_t i = 0; i <= ne && ne <= ERRORS_INLINE; i++)
            {
                uint64_t id = i ? ids[i - 1] : 0;
                char name[80];
                if (id)
                {
                    sema_error_name(id, name, sizeof(name));
                }
                else
                {
                    snprintf(name, sizeof(name), "nil");
                }
                snprintf(line, sizeof(line), "if (%s == %lluull) ", var, (unsigned long long)id);
                put(e, line);
                OPEN("str");
                PUT(e, "M_STR(");
                put_c_bytes(e, (const uint8_t *)name, strlen(name));
                PUT(e, ")); else ");
            }
            PUT(e, "{ ");
            OPEN("str");
            PUT(e, "M_STR(\"error \")); ");
            OPEN("uint");
            put(e, var);
            PUT(e, "); } (void)0; }), ");
            continue;
        }
        if (t == T_STR)
        {
            OPEN("str");
        }
        else if (t == T_BOOL)
        {
            OPEN("bool");
        }
        else if (t == T_U64 || (t == T_INT_LIT && literal_above_i64(e->u, a)))
        {
            OPEN("uint");
        }
        else if (type_is_int(t))
        {
            OPEN("int");
            PUT(e, "(long long)");
        }
        else
        {
            unsupported(e, NODE(e->u, a)->tok, "printing a value of this type");
            OPEN("int");
        }
        emit_expr(e, a);
        PUT(e, "), ");
    }
    if (newline)
    {
        OPEN("str");
        PUT(e, "M_STR(\"\\n\")))");
    }
    else
    {
        PUT(e, "(void)0)");
    }
#undef OPEN
}

// Bytes as a C string literal: anything but letters, digits and spaces as an octal escape.
static void put_c_bytes(Emit *e, const uint8_t *b, size_t n)
{
    char buf[8];
    put_c(e, '"');
    for (size_t i = 0; i < n; i++)
    {
        if ((b[i] >= 'a' && b[i] <= 'z') || (b[i] >= 'A' && b[i] <= 'Z') || (b[i] >= '0' && b[i] <= '9') ||
            b[i] == ' ')
        {
            put_c(e, (char)b[i]);
        }
        else
        {
            snprintf(buf, sizeof(buf), "\\%03o", b[i]);
            put(e, buf);
        }
    }
    put_c(e, '"');
}

// An unsized constant (docs/comptime.md §3.1) where it is used: the literal of its value, so C
// gives it the type it gives that literal.
static int emit_unsized(Emit *e, NodeId id)
{
    uint64_t bits;
    int neg;
    if (!sema_unsized_value(e->u, id, &bits, &neg))
    {
        return 0;
    }
    char num[48];
    if (neg)
    {
        snprintf(num, sizeof(num), "(-%lldll - 1)", (long long)~bits); // -2^63 too
    }
    else
    {
        snprintf(num, sizeof(num), bits > 0x7fffffffffffffffull ? "%lluu" : "%llu", (unsigned long long)bits);
    }
    put(e, num);
    return 1;
}

// Can evaluating `id` call a function (and so run effects another argument could observe)?
// Conservative: a node it does not look into counts as a call.
static int c_may_call(const Unit *u, NodeId id)
{
    if (!id)
    {
        return 0;
    }
    const AstNode *n = NODE(u, id);
    switch (n->kind)
    {
    case AST_IDENT:
    case AST_NUMBER_LIT:
    case AST_STRING_LIT:
    case AST_SITE:
    case AST_TYPE_EXPR:
    case AST_FN_LIT:
        return 0;
    case AST_CALL:
        if (sema_primitive(u, id) == PRIM_CONVERT) // u64(x): x's own calls
        {
            return c_may_call(u, n->b);
        }
        return 1;
    case AST_BIN_OP:
    case AST_INDEX:
        return c_may_call(u, n->a) || c_may_call(u, n->b);
    case AST_UNARY_OP:
    case AST_PAREN_GROUP:
    case AST_SELECTOR:
    case AST_FIELD_INIT:
        return c_may_call(u, n->a);
    case AST_STRUCT_LIT:
        for (NodeId f = n->a; f; f = NEXT(u, f))
        {
            if (c_may_call(u, f))
            {
                return 1;
            }
        }
        return 0;
    default:
        return 1;
    }
}

static int c_signed(TypeId t)
{
    return t == T_I8 || t == T_I16 || t == T_I32 || t == T_I64 || t == T_INT;
}

// Two integers of different types compared by value (study, «Iteração»): both in 64 bits, signed
// unless both are unsigned; a u64 against a signed value tests the sign first, since no C type
// holds both (each side computed once, in order).
static void emit_mixed_compare(Emit *e, NodeId id)
{
    Unit *u = e->u;
    const AstNode *n = NODE(u, id);
    const Token *t = TOK(u, n->tok);
    TypeId ta = u->types[n->a], tb = u->types[n->b];
    int sa = c_signed(ta), sb = c_signed(tb);
    if (sa == sb || (sa ? tb : ta) != T_U64)
    {
        const char *ct = !sa && !sb ? "(uint64_t)(" : "(int64_t)(";
        PUT(e, "(");
        put(e, ct);
        emit_expr(e, n->a);
        PUT(e, ") ");
        put_n(e, TSTART(t), t->len);
        put_c(e, ' ');
        put(e, ct);
        emit_expr(e, n->b);
        PUT(e, "))");
        return;
    }
    // A negative signed side is below every u64: what the operator says of it.
    int lt = t->kind == TOK_LT || t->kind == TOK_LE, gt = t->kind == TOK_GT || t->kind == TOK_GE;
    int ne = t->kind == TOK_NEQ;
    int when_negative = ne || (sa ? lt : gt);
    char names[64];
    snprintf(names, sizeof(names), "m_l%u", (unsigned)id);
    PUT(e, "({ int64_t ");
    put(e, names);
    PUT(e, "_a = (int64_t)(");
    emit_expr(e, n->a);
    PUT(e, "); uint64_t ");
    put(e, names);
    PUT(e, "_b = (uint64_t)(");
    emit_expr(e, n->b);
    PUT(e, "); ");
    if (!sa) // the signed side is the right one: it was read as a uint64_t
    {
        PUT(e, "(int64_t)");
    }
    put(e, names);
    put(e, sa ? "_a" : "_b");
    PUT(e, " < 0 ? ");
    put(e, when_negative ? "1" : "0");
    PUT(e, " : (uint64_t)");
    put(e, names);
    PUT(e, "_a ");
    put_n(e, TSTART(t), t->len);
    PUT(e, " ");
    put(e, names);
    PUT(e, "_b; })");
}

static void emit_call(Emit *e, NodeId id)
{
    Unit *u = e->u;
    const AstNode *n = NODE(u, id);
    const AstNode *callee = NODE(u, n->a);
    SymId fn = u->refs[id];
    const char *dest = e->dest; // (taken here: the arguments' own calls have none)
    e->dest = NULL;
    int musttail = e->musttail;
    e->musttail = 0;
    char tmp_arr[32];
    int into = returns_array(fn) && (sema_primitive(u, id) == PRIM_NONE || sema_primitive(u, id) == PRIM_BOUND);
    if (into && !dest) // a value: a temporary the call writes, then its struct
    {
        snprintf(tmp_arr, sizeof(tmp_arr), "m_a%u", (unsigned)id);
        PUT(e, "({ ");
        out_arr_name(e, sema_fn_ret(&cx.units[SYM(fn)->unit], fn));
        put(e, " ");
        put(e, tmp_arr);
        PUT(e, "; ");
        char addr[40];
        snprintf(addr, sizeof(addr), "&%s", tmp_arr);
        e->dest = addr;
        emit_call(e, id);
        PUT(e, "; ");
        put(e, tmp_arr);
        PUT(e, "; })");
        return;
    }
    uint64_t desc[4];
    if (sema_typeof_desc(u, id, desc)) // typeof(point): its descriptor
    {
        out_desc_value(e, (TypeId)desc[0]);
        return;
    }
    if (sema_primitive(u, id) == PRIM_TYPEID && n->b && sema_is_any_ref(u->types[n->b])) // typeof(a)
    {
        PUT(e, "(*(");
        emit_expr(e, n->b);
        PUT(e, ")->of)");
        return;
    }
    if (sema_primitive(u, id) == PRIM_LOAD && n->b) // load(T, p, offset): `*(T *)((uint8_t *)p + offset)`
    {
        NodeId p = NEXT(u, n->b), off = NEXT(u, p);
        uint64_t k;
        PUT(e, "(*(");
        out_type(e, u->types[id], n->tok);
        PUT(e, " *)((uint8_t *)(");
        emit_expr(e, p);
        PUT(e, ") + (");
        if (sema_known(e->fn, off, &k))
        {
            char num[32];
            snprintf(num, sizeof(num), "%lluull", (unsigned long long)k);
            put(e, num);
        }
        else
        {
            emit_expr(e, off);
        }
        PUT(e, ")))");
        return;
    }
    if (sema_primitive(u, id) == PRIM_UNANY && n->b) // point(a)
    {
        int line, col;
        source_pos(u->src, TSTART(TOK(u, n->tok)), &line, &col);
        char tail[120];
        PUT(e, "((");
        out_type(e, u->types[id], n->tok);
        PUT(e, ")m_unany((const uint64_t *)(");
        emit_expr(e, n->b);
        snprintf(tail, sizeof(tail), "), %lluull, \"", (unsigned long long)type_make(T_STRUCT, u->refs[id]));
        put(e, tail);
        put(e, u->path);
        snprintf(tail, sizeof(tail), ":%d:%d: the *any holds another type\\n\"))", line, col);
        put(e, tail);
        return;
    }
    if (sema_primitive(u, id) == PRIM_CONVERT && n->b)
    {
        PUT(e, "((");
        out_type(e, u->types[id], n->tok);
        PUT(e, ")(");
        emit_expr(e, n->b);
        PUT(e, "))");
        return;
    }
    if (sema_primitive(u, id) == PRIM_TRAP)
    {
        PUT(e, "(");
        for (NodeId a = n->b; a; a = NEXT(u, a))
        {
            PUT(e, "m_trap_part(");
            emit_expr(e, a);
            PUT(e, "), ");
        }
        int al = 0;
        const char *an = e->fn ? symbol_name(e->fn, &al) : "";
        int assert_kind = al == 6 && memcmp(an, "assert", 6) == 0 && strstr(cx.units[SYM(e->fn)->unit].path, "std/");
        put(e, assert_kind ? "m_trap_k(3, \"\"))" : "m_trap_k(6, \"\"))");
        return;
    }
    uint64_t size;
    if (sema_sizeof(u, id, &size))
    {
        char num[32];
        snprintf(num, sizeof(num), "%llu", (unsigned long long)size);
        put(e, num);
        return;
    }

    SymId sink = (n->flags & AST_F_SINK) ? fn : 0;
    if (callee->kind == AST_IDENT && TOK(u, callee->tok)->kind == TOK_WRITE)
    {
        emit_output(e, n->b, 0, sink);
        return;
    }
    if (callee->kind == AST_IDENT && sema_is_std_print(u, u->refs[n->a]))
    {
        emit_output(e, n->b, 1, sink);
        return;
    }
    if (callee->kind == AST_IDENT && sema_std_member(u, u->refs[n->a]) == STD_SYS_PUT)
    {
        PUT(e, "m_write_byte(");
        emit_expr(e, n->b);
        PUT(e, ")");
        return;
    }
    if (callee->kind == AST_IDENT && sema_std_member(u, u->refs[n->a]) == STD_SYS_CALL)
    {
        // `call(n, a, ...)`: each value into a word of its own, left to right (C's arguments have
        // no order), then the output so far, then the call (m_sys, in the prelude). A []u8 gives
        // the address of its bytes.
        char tmp[48];
        int j = 0;
        PUT(e, "({ ");
        for (NodeId a = n->b; a && j < 7; a = NEXT(u, a), j++)
        {
            TypeId t = u->types[a];
            snprintf(tmp, sizeof(tmp), "uint64_t m_sys%u_%d = ", (unsigned)id, j);
            put(e, tmp);
            int sig = t == T_I8 || t == T_I16 || t == T_I32 || t == T_I64 || t == T_INT || t == T_INT_LIT;
            put(e, t == T_STR || type_kind(t) == T_PTR ? "(uint64_t)(uintptr_t)(" : sig ? "(uint64_t)(int64_t)(" : "(uint64_t)(");
            emit_expr(e, a);
            put(e, t == T_STR ? ").ptr; " : "); ");
        }
        PUT(e, "if (mrt_len) mrt_flush(); m_sys("); // (the output so far first: the program's order)
        for (int k = 0; k < 7; k++)
        {
            snprintf(tmp, sizeof(tmp), k < j ? "%sm_sys%u_%d" : "%s0", k ? ", " : "", (unsigned)id, k);
            put(e, tmp);
        }
        PUT(e, "); })");
        return;
    }
    if (!fn)
    {
        unsupported(e, callee->tok, "calling something that is not a Modal function");
        PUT(e, "0");
        return;
    }
    if (sema_primitive(u, id) == PRIM_BOUND) // a(): f with the arguments its binding computed
    {
        out_fn_name(e, fn);
        PUT(e, "(");
        Unit *home = &cx.units[SYM(fn)->unit];
        int i = 0, first = 1;
        char num[24];
        if (dest)
        {
            put(e, dest);
            first = 0;
        }
        if (SYM(fn)->owner)
        {
            put(e, first ? "v_" : ", v_");
            out_tok(e, callee->tok);
            PUT(e, "__b0");
            first = 0;
            i = 1;
        }
        for (NodeId p = sema_fn_params(home, fn); p; p = NEXT(home, p), i++)
        {
            if (type_kind(sema_param_type(home, fn, p)) == T_FUNC ||
                sema_bound_type(fn, token_name(TOK(home, NODE(home, p)->tok))) != T_NONE)
            {
                continue; // known while compiling: not passed
            }
            put(e, first ? "" : ", ");
            PUT(e, "v_");
            out_tok(e, callee->tok);
            snprintf(num, sizeof(num), "__b%d", i);
            put(e, num);
            first = 0;
        }
        PUT(e, ")");
        return;
    }

    // C leaves the order of a call's arguments to its compiler (C11 §6.5.2.2: GCC goes right
    // to left). A Modal call evaluates its receiver, then its arguments, left to right (study
    // §1.3): when two or more are computed and one of them may call something, each goes to a
    // temporary first, in the source's order, and the call takes the temporaries.
    Unit *home = &cx.units[SYM(fn)->unit];
    int receiver = SYM(fn)->owner && callee->kind == AST_SELECTOR &&
                   type_kind(u->types[callee->a]) != T_TYPE;
    int values = receiver, calls = receiver && c_may_call(u, callee->a);
    {
        NodeId param = sema_fn_params(home, fn);
        for (NodeId a = n->b; a && param; a = NEXT(u, a), param = NEXT(home, param))
        {
            if (type_kind(sema_param_type(home, fn, param)) == T_FUNC ||
                sema_bound_type(fn, token_name(TOK(home, NODE(home, param)->tok))) != T_NONE)
            {
                continue;
            }
            values++;
            calls |= c_may_call(u, a);
        }
    }
    int ordered = e->fn && values > 1 && calls; // a statement expression needs a function body
    char argname[48];
    if (ordered)
    {
        put(e, musttail ? "{ " : "({ "); // a tail call: the temporaries are statements before it
        if (receiver)
        {
            snprintf(argname, sizeof(argname), "__auto_type m_o%u_r = ", (unsigned)id);
            put(e, argname);
            emit_as(e, callee->a, type_make(T_PTR, type_make(T_STRUCT, SYM(fn)->owner)));
            PUT(e, "; ");
        }
        int k = 0;
        NodeId param = sema_fn_params(home, fn);
        for (NodeId a = n->b; a && param; a = NEXT(u, a), param = NEXT(home, param))
        {
            if (type_kind(sema_param_type(home, fn, param)) == T_FUNC ||
                sema_bound_type(fn, token_name(TOK(home, NODE(home, param)->tok))) != T_NONE)
            {
                continue;
            }
            snprintf(argname, sizeof(argname), "__auto_type m_o%u_%d = ", (unsigned)id, k++);
            put(e, argname);
            emit_as(e, a, sema_param_type(home, fn, param));
            PUT(e, "; ");
        }
    }

    if (musttail)
    {
        PUT(e, "M_TAIL ");
    }
    int wrap = sema_fn_fails(fn) && e->handled != id; // `n := f()`: its error goes up
    char tmp[32];
    snprintf(tmp, sizeof(tmp), "m_t%u", (unsigned)id);
    if (wrap)
    {
        PUT(e, "({ ");
        out_res_name(e, sema_fn_ret(&cx.units[SYM(fn)->unit], fn));
        put(e, " ");
        put(e, tmp);
        PUT(e, " = ");
    }
    out_fn_name(e, fn);
    PUT(e, "(");
    int first = 1;
    if (dest) // an array result: the place it is written, first
    {
        put(e, dest);
        first = 0;
    }

    if (SYM(fn)->owner) // a method: the receiver is the first C argument
    {
        put(e, first ? "" : ", ");
        if (ordered && receiver)
        {
            snprintf(argname, sizeof(argname), "m_o%u_r", (unsigned)id);
            put(e, argname);
        }
        else if (callee->kind == AST_SELECTOR)
        {
            TypeId base = u->types[callee->a];
            if (type_kind(base) == T_TYPE) // T.m(...): a fresh zero value
            {
                PUT(e, "&(");
                out_struct_name(e, type_ref(base));
                PUT(e, "){0}");
            }
            else
            {
                emit_as(e, callee->a, type_make(T_PTR, type_make(T_STRUCT, SYM(fn)->owner)));
            }
        }
        else
        {
            PUT(e, "self"); // a bare member name, through implicit self
        }
        first = 0;
    }

    NodeId param = sema_fn_params(home, fn);
    int k = 0;
    for (NodeId a = n->b; a && param; a = NEXT(u, a), param = NEXT(home, param))
    {
        if (type_kind(sema_param_type(home, fn, param)) == T_FUNC ||
            sema_bound_type(fn, token_name(TOK(home, NODE(home, param)->tok))) != T_NONE)
        {
            continue; // the function given, or the type a specialization is for: it names them itself
        }
        put(e, first ? "" : ", ");
        if (ordered)
        {
            snprintf(argname, sizeof(argname), "m_o%u_%d", (unsigned)id, k++);
            put(e, argname);
        }
        else
        {
            emit_as(e, a, sema_param_type(home, fn, param));
        }
        first = 0;
    }
    {
        // a literal's captures: the caller's locals of those names (in a specialization made for
        // that literal, its own copies); then those of the literals a specialization is for
        const SymId *mine = NULL;
        uint32_t nm_ = e->fn ? sema_spec_functions(e->fn, &mine) : 0;
        const SymId *given; // fn itself, then the literals it was made for
        uint32_t ng = sema_spec_functions(fn, &given);
        for (uint32_t l = 0; l <= ng; l++)
        {
            SymId lit = l ? given[l - 1] : fn;
            int kept = 0;
            for (uint32_t m = 0; m < nm_ && !kept; m++)
            {
                kept = mine[m] == lit;
            }
            uint32_t nc;
            Capture *caps = sema_captures_all(lit, &nc);
            for (uint32_t i = 0; i < nc; i++)
            {
                const Name *nm = name_at(kept ? sema_capture_name(lit, caps[i].name) : caps[i].name);
                put(e, first ? "v_" : ", v_");
                put_n(e, nm->start, nm->len);
                first = 0;
            }
            free(caps);
        }
    }
    PUT(e, ")");
    if (wrap)
    {
        char err[48];
        snprintf(err, sizeof(err), "%s.e", tmp);
        PUT(e, "; ");
        emit_error_up(e, err);
        if (sema_fn_ret(home, fn) != T_VOID)
        {
            put(e, tmp);
            PUT(e, ".v; })");
        }
        else
        {
            PUT(e, "(void)0; })");
        }
    }
    if (ordered)
    {
        put(e, musttail ? "; }" : "; })");
    }
}

// What a pattern test compares: a parameter (by its C name), or a temporary of a match.
typedef struct
{
    NodeId param;
    int index;
    const char *temp; // "m_s12": a match's value
} Subject;

static void out_subject(Emit *e, Subject s)
{
    if (s.temp)
    {
        put(e, s.temp);
    }
    else
    {
        out_param_name(e, s.param, s.index);
    }
}

static int c_signed(TypeId t);

// `subject == name`, a value known when the program runs. An integer of another type compares by
// value (study, «Iteração»): in 64 bits; a u64 against a signed value tests the sign first.
static void emit_name_equal(Emit *e, Subject s, TypeId st, NodeId name)
{
    TypeId nt = e->u->types[name];
    if (st == T_STR) // a []u8: its length and bytes
    {
        PUT(e, "m_dyn_eq(");
        out_subject(e, s);
        PUT(e, ", ");
        emit_as(e, name, st);
        PUT(e, ", 1u)");
        return;
    }
    if (nt == st || st < T_U8 || st > T_INT || nt < T_U8 || nt > T_INT)
    {
        out_subject(e, s);
        PUT(e, " == (");
        emit_as(e, name, st);
        PUT(e, ")");
        return;
    }
    int ss = c_signed(st), sn = c_signed(nt);
    if (ss == sn || (ss ? nt : st) != T_U64)
    {
        const char *ct = !ss && !sn ? "(uint64_t)(" : "(int64_t)(";
        PUT(e, "(");
        put(e, ct);
        out_subject(e, s);
        PUT(e, ") == ");
        put(e, ct);
        emit_expr(e, name);
        PUT(e, "))");
        return;
    }
    if (ss) // the subject is signed (read twice: it is a name)
    {
        PUT(e, "(");
        out_subject(e, s);
        PUT(e, " >= 0 && (uint64_t)(");
        out_subject(e, s);
        PUT(e, ") == (uint64_t)(");
        emit_expr(e, name);
        PUT(e, "))");
        return;
    }
    char v[40];
    snprintf(v, sizeof(v), "m_n%u", (unsigned)name);
    PUT(e, "({ int64_t ");
    put(e, v);
    PUT(e, " = (int64_t)(");
    emit_expr(e, name);
    PUT(e, "); ");
    put(e, v);
    PUT(e, " >= 0 && (uint64_t)");
    put(e, v);
    PUT(e, " == (uint64_t)(");
    out_subject(e, s);
    PUT(e, "); })");
}

// `subject` is a value the pattern takes, as a C condition. A string: its length, then each
// byte (no libc: no memcmp). A value: ==. A range: both ends, in the subject's own C type.
static void emit_pattern_cond(Emit *e, const Pattern *pat, TypeId type, Subject s)
{
    char num[64];
    if (pat->kind == PATTERN_TEXT)
    {
        static uint8_t text[4096];
        size_t len = sema_pattern_text(e->u, pat->tok, text, sizeof(text));
        out_subject(e, s);
        snprintf(num, sizeof(num), ".len == %zu", len);
        put(e, num);
        for (size_t k = 0; k < len && k < sizeof(text); k++)
        {
            PUT(e, " && ");
            out_subject(e, s);
            snprintf(num, sizeof(num), ".ptr[%zu] == %u", k, (unsigned)text[k]);
            put(e, num);
        }
        return;
    }
    // (only == <= >= joined by &&: no parentheses needed inside any && chain)
    for (int end = 0; end < (pat->kind == PATTERN_RANGE ? 2 : 1); end++)
    {
        put(e, end ? " && " : "");
        out_subject(e, s);
        put(e, pat->kind == PATTERN_VALUE ? " == (" : end ? " <= (" : " >= (");
        out_type(e, type, 0);
        snprintf(num, sizeof(num), ")%lluull", (unsigned long long)(end ? pat->hi : pat->lo));
        put(e, num);
    }
}

// ---- arms (docs/std.md §8) ------------------------------------------------------------------------
//
// A match on a value is a GNU statement expression (clang and GCC): its value in m_s<id>, the arms
// an if / else chain, the result in m_r<id>. A body of arms on the parameters is that chain of
// returns. A name arm declares its name, bound to the value.
// `a := f(x)` that the body calls as `a()`: each argument now, in a local of its own
// (`v_a__b0`, ...), the receiver first; `a()` passes them.
static void emit_bound_args(Emit *e, NodeId define)
{
    Unit *u = e->u;
    const AstNode *n = NODE(u, define);
    const AstNode *call = NODE(u, n->a);
    const AstNode *callee = NODE(u, call->a);
    SymId fn = u->refs[n->a];
    Unit *home = &cx.units[SYM(fn)->unit];
    char num[24];
    int i = 0;
    if (SYM(fn)->owner)
    {
        TypeId rt = type_make(T_PTR, type_make(T_STRUCT, SYM(fn)->owner));
        out_indent(e);
        out_type(e, rt, n->tok);
        PUT(e, " v_");
        out_tok(e, n->tok);
        PUT(e, "__b0 = ");
        if (callee->kind == AST_SELECTOR)
        {
            emit_as(e, callee->a, rt);
        }
        else
        {
            PUT(e, "self");
        }
        PUT(e, ";\n");
        i = 1;
    }
    NodeId param = sema_fn_params(home, fn);
    for (NodeId a = call->b; a && param; a = NEXT(u, a), param = NEXT(home, param), i++)
    {
        TypeId pt = sema_param_type(home, fn, param);
        if (type_kind(pt) == T_FUNC || sema_bound_type(fn, token_name(TOK(home, NODE(home, param)->tok))) != T_NONE)
        {
            continue; // known while compiling: not passed
        }
        out_indent(e);
        out_type(e, pt, n->tok);
        PUT(e, " v_");
        out_tok(e, n->tok);
        snprintf(num, sizeof(num), "__b%d = ", i);
        put(e, num);
        emit_as(e, a, pt);
        PUT(e, ";\n");
    }
}

static void emit_stmt(Emit *e, NodeId id, TypeId ret);
static int tail_call(Emit *e, NodeId id);
static int scalar_type(TypeId t);
static void emit_array_return(Emit *e, NodeId v, TypeId ret);
static NameId result_local(Unit *u, SymId fn, NodeId body);
static void emit_tail(Emit *e, NodeId call);

static int c_statement(const Unit *u, NodeId r)
{
    int k = NODE(u, r)->kind;
    return k == AST_BLOCK || k == AST_RETURN || k == AST_ASSIGN || k == AST_FIELD_DECL || k == AST_IF ||
           k == AST_FOR;
}

// Can the match of values `id`, the function's result, be written with a `return` in each arm
// (emit_match_as returned)? (An error stage keeps its own form; a struct, an array or a result
// with its error returns otherwise.)
static int returned_match(Emit *e, NodeId id, TypeId ret)
{
    const AstNode *m = NODE(e->u, id);
    return m->kind == AST_MATCH && m->a && !(m->aux & MATCH_ERRORS) && ret != T_VOID &&
           type_kind(ret) != T_STRUCT && !is_array_type(ret) && !(e->fn && sema_fn_two(e->fn));
}

// Can the error stage `id`, the function's result, be written with a `return` in each arm
// (emit_error_returned)? A scalar result and value, not bound with `n, e :=`.
static int returned_error(Emit *e, NodeId id, TypeId ret)
{
    const AstNode *m = NODE(e->u, id);
    if (m->kind != AST_MATCH || !(m->aux & MATCH_ERRORS) || (m->aux & MATCH_STATEMENT) || e->handled == id ||
        !e->fn || ret == T_VOID || !scalar_type(ret) || !scalar_type(e->u->types[id]) || sema_fn_two(e->fn))
    {
        return 0;
    }
    for (NodeId arm = m->b; arm; arm = NEXT(e->u, arm))
    {
        if (c_statement(e->u, NODE(e->u, arm)->b))
        {
            return 0; // (an arm that is a block gives a value; it is not returned)
        }
    }
    return 1;
}

static int returned_any(Emit *e, NodeId id, TypeId ret)
{
    return returned_match(e, id, ret) || returned_error(e, id, ret);
}

// Is an arm's value of the match `id` (or of a match in an arm, returned too) a tail call? Then
// the match, the function's result, is written returned: the call is its last act, not a value.
static int arms_tail(Emit *e, NodeId id, TypeId ret, int depth)
{
    Unit *u = e->u;
    NodeId only = e->fn ? sema_taken_arm(e->fn, id) : 0;
    for (NodeId arm = NODE(u, id)->b; arm && depth < 64; arm = NEXT(u, arm))
    {
        NodeId r = NODE(u, arm)->b;
        if ((!only || arm == only) &&
            (tail_call(e, r) || (returned_any(e, r, ret) && arms_tail(e, r, ret, depth + 1))))
        {
            return 1;
        }
    }
    return 0;
}

static void emit_match(Emit *e, NodeId id)
{
    emit_match_as(e, id, 0);
}

// The test of an arm of an error stage, `if (...)`: on the error (se) or the value (sv).
static void emit_error_arm_test(Emit *e, NodeId arm, TypeId vt, int gives_nil, const char *se, const char *sv)
{
    Unit *u = e->u;
    const AstNode *a = NODE(u, arm);
    uint64_t eid;
    int cls = sema_error_arm(u, a->a, vt, &eid);
    if (gives_nil && cls == EARM_NAME)
    {
        cls = EARM_ERROR; // `nil:`: the other side
    }
    char cond[64];
    PUT(e, "if (");
    if (cls == EARM_ANY)
    {
        PUT(e, "1");
    }
    else if (cls == EARM_ERROR)
    {
        put(e, se);
    }
    else if (cls == EARM_NAME)
    {
        snprintf(cond, sizeof(cond), "%s == %lluull", se, (unsigned long long)eid);
        put(e, cond);
    }
    else
    {
        PUT(e, "!");
        put(e, se);
        Pattern pt;
        NodeId name;
        if (cls == EARM_VALUE && sema_arm_pattern(u, a->a, vt, &pt))
        {
            PUT(e, " && ");
            emit_pattern_cond(e, &pt, vt, (Subject){0, 0, sv});
        }
        else if (cls == EARM_VALUE && (name = sema_arm_name(u, a->a, vt)))
        {
            PUT(e, " && ");
            emit_name_equal(e, (Subject){0, 0, sv}, vt, name);
        }
    }
    PUT(e, ")");
}

// returned: `return if n { ... }`, written as a statement whose arms return (a call there is a
// tail call, as in a body of arms).
// A stage on a call that can fail (MATCH_ERRORS), as a statement expression: the call's value and
// error in m_sN, each arm testing one side; what no arm takes goes on (an error up, unless a
// binding `n, e :=` takes it; a value as the stage's value). Bound with `n, e :=`, it gives the
// result and the error together (an m_res).
static void emit_error_match(Emit *e, NodeId id)
{
    Unit *u = e->u;
    const AstNode *m = NODE(u, id);
    NodeId subject = m->a;
    SymId fn = u->refs[subject];
    TypeId vt = u->types[subject], type = u->types[id];
    int handled = e->handled == id;
    int gives_nil = (m->aux & MATCH_NIL) != 0;
    // a scalar value is converted to the stage's type; a string or a struct is assigned as it is
    int scalar = type_kind(type) != T_STRUCT && type != T_STR && type_kind(type) != T_ARRAY;
    int value = !(m->aux & MATCH_STATEMENT) && type != T_VOID && type != T_NONE;
    char s[32], r[32], sv[40], se[40];
    snprintf(s, sizeof(s), "m_s%u", (unsigned)id);
    snprintf(r, sizeof(r), "m_r%u", (unsigned)id);
    snprintf(sv, sizeof(sv), "%s.v", s);
    snprintf(se, sizeof(se), "%s.e", s);
    PUT(e, "({ ");
    out_res_name(e, sema_fn_ret(&cx.units[SYM(fn)->unit], fn));
    put(e, " ");
    put(e, s);
    PUT(e, " = ");
    NodeId saved = e->handled;
    e->handled = subject;
    emit_expr(e, subject);
    e->handled = saved;
    PUT(e, "; ");
    if (value)
    {
        out_type(e, type, m->tok);
        put(e, " ");
        put(e, r);
        PUT(e, " = {0}; "); // (a string or a struct too)
    }
    for (NodeId arm = m->b; arm; arm = NEXT(u, arm))
    {
        const AstNode *a = NODE(u, arm);
        emit_error_arm_test(e, arm, vt, gives_nil, se, sv);
        PUT(e, " { ");
        NodeId res = a->b;
        SymId given = NODE(u, res)->kind == AST_IDENT && u->refs[res] && SYM(u->refs[res])->kind == SYM_METHOD
                          ? u->refs[res]
                          : 0;
        if (value)
        {
            put(e, r);
            PUT(e, " = (");
            if (scalar)
            {
                out_type(e, type, m->tok);
                PUT(e, ")(");
            }
        }
        if (given)
        {
            out_fn_name(e, given);
            PUT(e, "(");
            put(e, sv);
            PUT(e, ")");
        }
        else if (value)
        {
            emit_as(e, res, type);
        }
        else
        {
            PUT(e, "\n");
            int saved_indent = e->indent;
            e->indent = 2;
            emit_stmt(e, res, e->fn ? sema_fn_ret(&cx.units[SYM(e->fn)->unit], e->fn) : T_VOID);
            e->indent = saved_indent;
        }
        put(e, value ? "); } else " : "; } else ");
    }
    PUT(e, "{ ");
    // an `error:` arm takes every error: none goes up, and nothing is written for one (a function
    // without `, error` returning a struct has no place for it)
    int every_error = 0;
    for (NodeId arm = m->b; arm && !gives_nil; arm = NEXT(u, arm))
    {
        uint64_t eid;
        int cls = sema_error_arm(u, NODE(u, arm)->a, vt, &eid);
        every_error |= cls == EARM_ERROR || cls == EARM_ANY;
    }
    if (!handled && !gives_nil && !every_error)
    {
        emit_error_up(e, se);
    }
    if (value)
    {
        put(e, r);
        PUT(e, " = (");
        if (scalar)
        {
            out_type(e, type, m->tok);
            PUT(e, ")(");
        }
        put(e, sv);
        PUT(e, "); ");
    }
    PUT(e, "} ");
    if (handled)
    {
        PUT(e, "(");
        out_res_name(e, type);
        PUT(e, "){ ");
        if (value)
        {
            PUT(e, ".v = ");
            put(e, r);
            PUT(e, ", ");
        }
        PUT(e, ".e = ");
        put(e, se);
        PUT(e, " }; })");
    }
    else if (value)
    {
        put(e, r);
        PUT(e, "; })");
    }
    else
    {
        PUT(e, "(void)0; })");
    }
}

// An error stage as the function's scalar result (returned_error), written as a statement whose
// arms return: a call there is a tail call. What no arm takes: an error up, the value returned.
static void emit_error_returned(Emit *e, NodeId id)
{
    Unit *u = e->u;
    const AstNode *m = NODE(u, id);
    NodeId subject = m->a;
    SymId fn = u->refs[subject];
    TypeId vt = u->types[subject], type = u->types[id];
    TypeId ret = sema_fn_ret(&cx.units[SYM(e->fn)->unit], e->fn);
    int gives_nil = (m->aux & MATCH_NIL) != 0;
    char s[32], sv[40], se[40];
    snprintf(s, sizeof(s), "m_s%u", (unsigned)id);
    snprintf(sv, sizeof(sv), "%s.v", s);
    snprintf(se, sizeof(se), "%s.e", s);
    PUT(e, "{\n");
    int saved_indent = e->indent;
    e->indent++;
    out_indent(e);
    out_res_name(e, sema_fn_ret(&cx.units[SYM(fn)->unit], fn));
    put(e, " ");
    put(e, s);
    PUT(e, " = ");
    NodeId saved = e->handled;
    e->handled = subject;
    emit_expr(e, subject);
    e->handled = saved;
    PUT(e, ";\n");
    int every_error = 0;
    for (NodeId arm = m->b; arm; arm = NEXT(u, arm))
    {
        uint64_t eid;
        int cls = sema_error_arm(u, NODE(u, arm)->a, vt, &eid);
        every_error |= !gives_nil && (cls == EARM_ERROR || cls == EARM_ANY);
        NodeId r = NODE(u, arm)->b;
        SymId given = NODE(u, r)->kind == AST_IDENT && u->refs[r] && SYM(u->refs[r])->kind == SYM_METHOD
                          ? u->refs[r]
                          : 0;
        out_indent(e);
        emit_error_arm_test(e, arm, vt, gives_nil, se, sv);
        PUT(e, "\n");
        out_indent(e);
        PUT(e, "{\n");
        e->indent++;
        if (given)
        {
            out_indent(e);
            PUT(e, "return (");
            out_type(e, type, m->tok);
            PUT(e, ")(");
            out_fn_name(e, given);
            PUT(e, "(");
            put(e, sv);
            PUT(e, "));\n");
        }
        else if (tail_call(e, r))
        {
            emit_tail(e, r);
        }
        else if (returned_any(e, r, ret) && arms_tail(e, r, ret, 0))
        {
            out_indent(e);
            emit_match_as(e, r, 1);
            PUT(e, "\n");
        }
        else
        {
            out_indent(e);
            PUT(e, "return (");
            out_type(e, type, m->tok);
            PUT(e, ")(");
            emit_as(e, r, type);
            PUT(e, ");\n");
        }
        e->indent--;
        out_indent(e);
        PUT(e, "}\n");
    }
    out_indent(e);
    if (!gives_nil && !every_error)
    {
        emit_error_up(e, se);
    }
    PUT(e, "return (");
    out_type(e, type, m->tok);
    PUT(e, ")(");
    put(e, sv);
    PUT(e, ");\n");
    e->indent = saved_indent;
    out_indent(e);
    PUT(e, "}");
}

#define FLAT_ARMS 64
static void emit_match_as(Emit *e, NodeId id, int returned)
{
    if (NODE(e->u, id)->aux & MATCH_ERRORS)
    {
        if (returned)
        {
            emit_error_returned(e, id);
        }
        else
        {
            emit_error_match(e, id);
        }
        return;
    }
    Unit *u = e->u;
    const AstNode *m = NODE(u, id);
    TypeId type = u->types[id], types[16];
    Subject subj[16];
    char temps[16][24];
    int ns = 0;
    TypeId ret = e->fn ? sema_fn_ret(&cx.units[SYM(e->fn)->unit], e->fn) : T_VOID;
    int tail = e->tail && ret == T_VOID && (type == T_VOID || type == T_NONE); // (emit_stmt said it is last)
    e->tail = 0;
    if (m->a)
    {
        put(e, returned ? "{ " : "({ "); // (put: PUT takes literals only)
        for (NodeId v = m->a; v && ns < 16; v = NEXT(u, v), ns++) // one temporary per value
        {
            types[ns] = u->types[v] == T_INT_LIT ? T_I64 : u->types[v]; // (as the checker matched it)
            snprintf(temps[ns], sizeof(temps[ns]), "m_s%u_%d", id, ns);
            subj[ns] = (Subject){0, 0, temps[ns]};
            out_type(e, types[ns], m->tok);
            put(e, " ");
            put(e, temps[ns]);
            PUT(e, " = ");
            emit_as(e, v, types[ns]);
            PUT(e, "; ");
        }
        if (!returned && type != T_VOID && type != T_NONE)
        {
            out_type(e, type, m->tok);
            char r[24];
            snprintf(r, sizeof(r), " m_r%u", id);
            put(e, r);
            PUT(e, "; ");
        }
    }
    else
    {
        int index = 0;
        for (NodeId p = sema_fn_params(u, e->fn); p && ns < 16; p = NEXT(u, p), index++)
        {
            const AstNode *pn = NODE(u, p);
            const Token *name = TOK(u, pn->tok);
            if (!(pn->flags & AST_F_CONTEXT) && !is_self_token(TSTART(name), (int)name->len))
            {
                types[ns] = sema_param_type(u, e->fn, p);
                subj[ns++] = (Subject){p, index, NULL};
            }
        }
        PUT(e, "{\n");
    }
    NodeId only = e->fn ? sema_taken_arm(e->fn, id) : 0; // decided while compiling: that arm, untested
    // Past FLAT_ARMS arms the chain is flat: `if (!m_dN && ...) { m_dN = 1; ... }` per arm, no
    // `else`. clang parses an `else if` chain as nesting and crashed (stack) near 5,000 arms.
    int narms = 0;
    for (NodeId arm = m->b; arm; arm = NEXT(u, arm))
    {
        narms++;
    }
    int flat = !only && narms > FLAT_ARMS;
    char done[24], open_flat[40], open_flat_paren[40];
    snprintf(done, sizeof(done), "m_d%u", (unsigned)id);
    snprintf(open_flat, sizeof(open_flat), "if (!%s && ", done);
    snprintf(open_flat_paren, sizeof(open_flat_paren), "if (!%s && (", done);
    if (flat)
    {
        put(e, "int ");
        put(e, done);
        put(e, " = 0;\n");
    }
    for (NodeId arm = m->b; arm; arm = NEXT(u, arm))
    {
        if (only && arm != only)
        {
            continue;
        }
        const AstNode *a = NODE(u, arm);
        int last = !NEXT(u, arm) || only;
        int tests = 0, k = 0;
        for (NodeId pat = a->a; pat && k < ns && !only; pat = NEXT(u, pat), k++)
        {
            Pattern pt;
            NodeId name;
            if (last && (m->aux & MATCH_LAST_FREE))
            {
                continue;
            }
            if (sema_arm_pattern(u, pat, types[k], &pt)) // `_`: none
            {
                put(e, tests ? " && " : flat ? open_flat : "if (");
                emit_pattern_cond(e, &pt, types[k], subj[k]);
                tests++;
            }
            else if ((name = sema_arm_name(u, pat, types[k]))) // a value known when the program runs
            {
                put(e, tests ? " && " : flat ? open_flat : "if (");
                emit_name_equal(e, subj[k], types[k], name);
                tests++;
            }
            else if ((name = sema_arm_cond(u, pat))) // a condition: the arm when it is true
            {
                put(e, tests ? " && (" : flat ? open_flat_paren : "if ((");
                emit_as(e, name, T_BOOL);
                PUT(e, ")");
                tests++;
            }
        }
        if (flat)
        {
            if (!tests)
            {
                put(e, "if (!");
                put(e, done);
            }
            put(e, ") { ");
            put(e, done);
            put(e, " = 1;\n");
        }
        else
        {
            put(e, tests ? ") {\n" : "{\n");
        }
        NodeId r = a->b;
        int saved = e->indent;
        e->indent = 2;
        if ((!m->a || returned) && !c_statement(u, r) && ret != T_VOID) // on the parameters: the return
        {
            if (tail_call(e, r))
            {
                emit_tail(e, r);
            }
            else if (returned_any(e, r, ret) && arms_tail(e, r, ret, 0))
            {
                out_indent(e); // arms in an arm: theirs return too (a call there is a tail call)
                emit_match_as(e, r, 1);
                PUT(e, "\n");
            }
            else if (e->fn && sema_fn_two(e->fn))
            {
                out_indent(e);
                emit_fail_return(e, r, ret);
            }
            else if (is_array_type(ret))
            {
                emit_array_return(e, r, ret);
            }
            else
            {
                out_indent(e);
                PUT(e, "return ");
                emit_as(e, r, ret);
                PUT(e, ";\n");
            }
        }
        else if (m->a && !returned && type != T_VOID && type != T_NONE)
        {
            char line[32];
            snprintf(line, sizeof(line), "m_r%u = (", id);
            out_indent(e);
            put(e, line);
            out_type(e, type, m->tok); // said out loud: the arm's value wraps into the match's type
            PUT(e, ")(");
            emit_as(e, r, type);
            PUT(e, ");\n");
        }
        else
        {
            if ((!m->a || tail) && ret == T_VOID && !c_statement(u, r) && tail_call(e, r))
            {
                emit_tail(e, r);
            }
            else
            {
                e->tail = tail || (!m->a && ret == T_VOID); // a block there: its last call too
                emit_stmt(e, r, ret);
                e->tail = 0;
            }
            if (!m->a && ret == T_VOID) // (a block of a function with a result returns by itself)
            {
                PUT(e, "        return;\n");
            }
        }
        e->indent = saved;
        if (last && tests && (m->aux & MATCH_PASS) && m->a && !returned && type != T_VOID && type != T_NONE)
        {
            char line[64]; // a stage: the values no arm takes go on as its value (std.md §14)
            if (flat)
            {
                snprintf(line, sizeof(line), "}\nif (!m_d%u) { m_r%u = (", (unsigned)id, id);
            }
            else
            {
                snprintf(line, sizeof(line), "} else { m_r%u = (", id);
            }
            put(e, line);
            out_type(e, type, m->tok);
            PUT(e, ")(");
            out_subject(e, subj[0]);
            PUT(e, "); }\n");
            continue;
        }
        if (last && tests && (m->aux & MATCH_PASS) && m->a && returned && ret != T_VOID)
        {
            if (flat)
            {
                put(e, "}\nif (!");
                put(e, done);
                put(e, ") { return (");
            }
            else
            {
                PUT(e, "} else { return ("); // `return x.(5: 1)`: a value no arm takes is the result
            }
            out_type(e, ret, m->tok);
            PUT(e, ")(");
            out_subject(e, subj[0]);
            PUT(e, "); }\n");
            continue;
        }
        put(e, last || flat ? "}\n" : "} else ");
    }
    if (flat && (!m->a || returned) && ret != T_VOID)
    {
        PUT(e, "__builtin_unreachable();\n"); // the arms cover every value (checked): every one returned
    }
    if (m->a && !returned)
    {
        if (type != T_VOID && type != T_NONE)
        {
            char r[24];
            snprintf(r, sizeof(r), "m_r%u; })", id);
            put(e, r);
        }
        else
        {
            PUT(e, "})");
        }
    }
    else
    {
        PUT(e, "}");
    }
}

// `"file:line:col: <what>\n"`, as a C string.
static void out_place(Emit *e, uint32_t tok, const char *what)
{
    Unit *u = e->u;
    int line, col;
    source_pos(u->src, TSTART(TOK(u, tok)), &line, &col);
    PUT(e, "\"");
    for (const char *c = u->path; *c; c++)
    {
        if (*c == '"' || *c == '\\')
        {
            put_c(e, '\\');
        }
        put_c(e, *c);
    }
    char pos[160];
    snprintf(pos, sizeof(pos), ":%d:%d: %s\\n\"", line, col, what);
    put(e, pos);
}

// a[i]: the element, its index checked unless the checker proved it (std.md §9).
static void emit_index(Emit *e, NodeId id)
{
    Unit *u = e->u;
    const AstNode *n = NODE(u, id);
    TypeId at = u->types[n->a];
    if (n->aux & (INDEX_FROM | INDEX_TO)) // `xs[a..]`, `xs[..n]`: a slice over the same elements
    {
        char tmp[32], k[32];
        snprintf(tmp, sizeof(tmp), "m_i%u", id);
        snprintf(k, sizeof(k), "m_k%u", id);
        PUT(e, "({ m_dyn ");
        put(e, tmp);
        PUT(e, " = ");
        emit_as(e, n->a, u->types[id]);
        PUT(e, "; uint64_t ");
        put(e, k);
        PUT(e, " = m_index((uint64_t)(");
        emit_expr(e, n->b);
        PUT(e, "), ");
        put(e, tmp);
        if (n->aux & INDEX_FROM) // a start may be the length; an end is an element's index
        {
            PUT(e, ".len + 1, ");
        }
        else
        {
            PUT(e, ".len, ");
        }
        out_place(e, n->tok, (n->aux & INDEX_FROM) ? "slice out of range (its start is past the end)"
                                                   : "slice out of range (its end is past the end)");
        PUT(e, "); ");
        if (n->aux & INDEX_FROM)
        {
            PUT(e, "(m_dyn){(const uint8_t *)");
            put(e, tmp);
            PUT(e, ".ptr + ");
            put(e, k);
            PUT(e, " * sizeof(");
            out_type(e, type_ref(u->types[id]), n->tok);
            PUT(e, "), ");
            put(e, tmp);
            PUT(e, ".len - ");
            put(e, k);
            PUT(e, "}; })");
        }
        else
        {
            PUT(e, "(m_dyn){");
            put(e, tmp);
            PUT(e, ".ptr, ");
            put(e, k);
            PUT(e, " + 1}; })");
        }
        return;
    }
    if (at == T_STR)
    {
        char tmp[32];
        snprintf(tmp, sizeof(tmp), "m_i%u", id);
        PUT(e, "({ m_str ");
        put(e, tmp);
        PUT(e, " = ");
        emit_expr(e, n->a);
        PUT(e, "; ");
        put(e, tmp);
        PUT(e, ".ptr[m_index((uint64_t)(");
        emit_expr(e, n->b);
        PUT(e, "), ");
        put(e, tmp);
        PUT(e, ".len, ");
        out_place(e, n->tok, "index out of range (past the string's end)");
        PUT(e, ")]; })");
        return;
    }
    if (type_is_slice(at)) // `xs[i]` of a `[..]T`: in its length, which the run knows
    {
        char tmp[32];
        snprintf(tmp, sizeof(tmp), "m_i%u", id);
        PUT(e, "(*({ m_dyn "); // (an lvalue: a slice that writes assigns through it)
        put(e, tmp);
        PUT(e, " = ");
        emit_expr(e, n->a);
        PUT(e, "; &((");
        out_type(e, type_ref(at), n->tok);
        PUT(e, " *)");
        put(e, tmp);
        PUT(e, ".ptr)[m_index((uint64_t)(");
        emit_expr(e, n->b);
        PUT(e, "), ");
        put(e, tmp);
        PUT(e, ".len, ");
        out_place(e, n->tok, "index out of range (past the array's length)");
        PUT(e, ")]; }))");
        return;
    }
    emit_expr(e, n->a);
    at = type_kind(at) == T_PTR ? type_ref(at) : at; // `p: *[N]T`: indexed in place
    const AstNode *ix = NODE(u, n->b);
    uint64_t k;
    if (ix->kind == AST_NUMBER_LIT && number_value(TSTART(TOK(u, ix->tok)), TOK(u, ix->tok)->len, &k, NULL) &&
        k < type_len(at))
    {
        char lit[32];
        snprintf(lit, sizeof(lit), "[%llu]", (unsigned long long)k);
        put(e, lit);
        return;
    }
    if (n->aux & INDEX_SAFE)
    {
        PUT(e, "[(uint64_t)(");
        emit_expr(e, n->b);
        PUT(e, ")]");
        return;
    }
    PUT(e, "[m_index((uint64_t)(");
    emit_expr(e, n->b);
    char len[96];
    snprintf(len, sizeof(len), "), %lluull, ", (unsigned long long)type_len(at));
    put(e, len);
    snprintf(len, sizeof(len), "index out of range (0 to %llu)", (unsigned long long)type_len(at) - 1);
    out_place(e, n->tok, len);
    PUT(e, ")]");
}


// `q = q && ...` for each field of the structs st at the C places l and r, as statements: a
// struct in it field by field, an array of numbers or bools by its bytes, one of structs in a loop
// (its index named by depth). A field with no bytes is the same constant in both.
static void emit_struct_equal(Emit *e, SymId st, const char *l, const char *r, const char *q, int depth)
{
    Unit *home = &cx.units[SYM(st)->unit];
    for (NodeId m = NODE(home, SYM(st)->decl)->a; m; m = NEXT(home, m))
    {
        if (NODE(home, m)->kind != AST_FIELD_DECL || layout_member_gone(st, m))
        {
            continue;
        }
        const Token *f = TOK(home, NODE(home, m)->tok);
        TypeId ft = sema_type_of(home, NODE(home, m)->a, st);
        char fl[200], fr[200];
        snprintf(fl, sizeof(fl), "%s.%.*s", l, (int)f->len, TSTART(f));
        snprintf(fr, sizeof(fr), "%s.%.*s", r, (int)f->len, TSTART(f));
        if (type_kind(ft) == T_STRUCT)
        {
            emit_struct_equal(e, type_ref(ft), fl, fr, q, depth);
            continue;
        }
        char line[600];
        if (type_kind(ft) != T_ARRAY)
        {
            snprintf(line, sizeof(line), "%s = %s && %s == %s; ", q, q, fl, fr);
            put(e, line);
            continue;
        }
        TypeId et = ft;
        uint64_t count = 1;
        while (type_kind(et) == T_ARRAY)
        {
            count *= type_len(et);
            et = type_ref(et);
        }
        if (type_kind(et) != T_STRUCT) // numbers or bools: their bytes are their values
        {
            snprintf(line, sizeof(line),
                     "%s = %s && m_dyn_eq((m_dyn){ (const uint8_t *)&%s, %lluu }, (m_dyn){ (const uint8_t *)&%s, "
                     "%lluu }, %uu); ",
                     q, q, fl, (unsigned long long)count, fr, (unsigned long long)count, type_layout(et).size);
            put(e, line);
            continue;
        }
        // structs: the elements in a loop (an array of arrays of them, as one run of elements)
        char il[240], ir[240];
        snprintf(line, sizeof(line), "for (uint64_t m_i%d = 0; %s && m_i%d < %lluu; m_i%d++) { ", depth, q, depth,
                 (unsigned long long)count, depth);
        put(e, line);
        out_type(e, et, NODE(home, m)->tok);
        snprintf(il, sizeof(il), " *m_pl%d = (", depth);
        put(e, il);
        out_type(e, et, NODE(home, m)->tok);
        snprintf(il, sizeof(il), " *)&%s + m_i%d; ", fl, depth);
        put(e, il);
        out_type(e, et, NODE(home, m)->tok);
        snprintf(ir, sizeof(ir), " *m_pr%d = (", depth);
        put(e, ir);
        out_type(e, et, NODE(home, m)->tok);
        snprintf(ir, sizeof(ir), " *)&%s + m_i%d; ", fr, depth);
        put(e, ir);
        snprintf(il, sizeof(il), "(*m_pl%d)", depth);
        snprintf(ir, sizeof(ir), "(*m_pr%d)", depth);
        emit_struct_equal(e, type_ref(et), il, ir, q, depth + 1);
        PUT(e, "} ");
    }
}

static void emit_expr(Emit *e, NodeId id)
{
    Unit *u = e->u;
    const AstNode *n = NODE(u, id);
    const Token *t = TOK(u, n->tok);
    TypeId type = u->types[id];

    switch (n->kind)
    {
    case AST_NUMBER_LIT:
        if (memchr(TSTART(t), '.', t->len))
        {
            unsupported(e, n->tok, "a fractional number");
        }
        {
            // Written in decimal, whatever its spelling: C gives a hex literal another type
            // (0xffffffff is unsigned int, 4294967295 is long), and has no `_` separators.
            uint64_t v = 0;
            char digits[24];
            int k = 24;
            number_value(TSTART(t), t->len, &v, NULL);
            do
            {
                digits[--k] = (char)('0' + v % 10);
                v /= 10;
            } while (v);
            put_n(e, digits + k, (size_t)(24 - k));
        }
        if (literal_above_i64(e->u, id))
        {
            PUT(e, "u"); // C's own type for it, said out loud (no warning)
        }
        break;
    case AST_SITE:
    {
        char text[600];
        int k = sema_site_text(u, id, text, sizeof(text));
        char len[24];
        PUT(e, "((m_str){(const uint8_t *)");
        put_c_bytes(e, (const uint8_t *)text, (size_t)k);
        snprintf(len, sizeof(len), ", %d})", k);
        put(e, len);
        break;
    }
    case AST_STRING_LIT:
        PUT(e, "M_STR(");
        for (uint32_t i = 0; i < t->len; i++) // a Modal string may span lines; a C one may not
        {
            char ch = TSTART(t)[i];
            if (ch == '\n')
            {
                PUT(e, "\\n");
            }
            else if (ch == '\r')
            {
                PUT(e, "\\r");
            }
            else
            {
                put_c(e, ch);
            }
        }
        PUT(e, ")");
        break;
    case AST_IDENT:
    {
        uint64_t bound_v;
        SymId s = u->refs[id];
        if (is_self_ident(u, id))
        {
            PUT(e, "(*self)");
        }
        else if (s && SYM(s)->kind == SYM_FIELD)
        {
            PUT(e, "self->"); // a bare member name, through implicit self
            out_tok(e, n->tok);
        }
        else if (s && SYM(s)->kind == SYM_CONST && emit_unsized(e, id))
        {
        }
        else if (s && SYM(s)->kind == SYM_CONST && SYM(s)->unit != 0 && type == T_ERROR &&
                 sema_comptime_value(s, &bound_v))
        {
            // an error of an imported file (`missing`, in std/file): its number, as the loop over
            // imported files declares no global for it (unit 0, the program's, has g_<name>)
            char num[32];
            snprintf(num, sizeof(num), "%lluull", (unsigned long long)bound_v);
            put(e, num);
        }
        else if (s && SYM(s)->kind == SYM_CONST)
        {
            PUT(e, "g_");
            out_tok(e, n->tok);
        }
        else if (s)
        {
            unsupported(e, n->tok, "using a function, a type or an import as a value");
            PUT(e, "0");
        }
        else if (type == T_BOOL && (t->len == 4 || t->len == 5) &&
                 (!memcmp(TSTART(t), "true", 4) || !memcmp(TSTART(t), "false", 5)))
        {
            out_tok(e, n->tok);
        }
        else if (type == T_NIL)
        {
            PUT(e, "0"); // no reference, or no error
        }
        else if (!u->refs[id] && sema_bound_value(u, id, &bound_v))
        {
            char num[32]; // `N`: the number this specialization was made for
            snprintf(num, sizeof(num), "%lluull", (unsigned long long)bound_v);
            put(e, num);
        }
        else if (!u->refs[id] && e->fn && sema_bound_type(e->fn, token_name(TOK(u, n->tok))) != T_NONE)
        {
            out_desc_value(e, sema_bound_type(e->fn, token_name(TOK(u, n->tok)))); // `T`, as this one is for
        }
        else
        {
            PUT(e, "v_");
            out_tok(e, n->tok);
        }
        break;
    }
    case AST_PAREN_GROUP:
        PUT(e, "(");
        emit_expr(e, n->a);
        PUT(e, ")");
        break;
    case AST_STRUCT_LIT: // a compound literal: C zeroes what it does not name (here, nothing)
    {
        // A field with no bytes (nothing reads it, or a constant) is not in the C struct, but a
        // value of it that does something (a call) still runs: inside the first initializer
        // there is, so the literal stays one (`&(T){ ... }` takes its address).
        if (n->aux == 3 && !type_is_slice(u->types[id]) && type_kind(u->types[id]) != T_STRUCT)
        {
            PUT(e, "0"); // `{}` given to a number or a bool
            break;
        }
        if (n->aux == 3) // `{}`: every field 0, or an empty slice
        {
            PUT(e, "((");
            out_type(e, u->types[id], n->tok);
            PUT(e, "){0})");
            break;
        }
        PUT(e, "((");
        out_type(e, u->types[id], n->tok);
        PUT(e, "){");
        int any = 0, pending = 1;
        for (NodeId f = n->a; f || pending; f = f ? NEXT(u, f) : 0)
        {
            SymId field = f ? u->refs[f] : 0;
            if (f && (!field || layout_field_use(field, NULL) != FIELD_KEPT))
            {
                continue;
            }
            put(e, any ? ", ." : " .");
            any = 1;
            if (f && NODE(u, f)->aux == 2)
            {
                PUT(e, "m_body"); // `bag{ &a[..2], cap: 4 }`: the nameless field's value
            }
            else if (f)
            {
                out_tok(e, NODE(u, f)->tok);
            }
            else
            {
                PUT(e, "m_empty"); // every field is gone: C's one byte
            }
            PUT(e, " = ");
            if (pending)
            {
                pending = 0;
                for (NodeId g = n->a; g; g = NEXT(u, g))
                {
                    SymId gone = u->refs[g];
                    const AstNode *v = NODE(u, NODE(u, g)->a);
                    if (gone && layout_field_use(gone, NULL) != FIELD_KEPT && v->kind != AST_NUMBER_LIT &&
                        v->kind != AST_STRING_LIT && v->kind != AST_IDENT &&
                        !(v->kind == AST_UNARY_OP && NODE(u, v->a)->kind == AST_NUMBER_LIT))
                    {
                        PUT(e, "(void)(");
                        emit_as(e, NODE(u, g)->a, sema_value_type(&cx.units[SYM(gone)->unit], gone));
                        PUT(e, "), ");
                    }
                }
            }
            if (f && is_array_type(sema_value_type(&cx.units[SYM(field)->unit], field)))
            {
                emit_arr_value(e, NODE(u, f)->a, sema_value_type(&cx.units[SYM(field)->unit], field));
            }
            else if (f)
            {
                emit_as(e, NODE(u, f)->a, sema_value_type(&cx.units[SYM(field)->unit], field));
            }
            else
            {
                PUT(e, "0");
            }
            if (!f)
            {
                break;
            }
        }
        PUT(e, " })");
        break;
    }
    case AST_UNARY_OP:
        if (t->kind == TOK_AMP && is_self_ident(u, n->a))
        {
            PUT(e, "self"); // &self: the reference itself
            break;
        }
        if (t->kind == TOK_AMP && type_is_slice(u->types[n->a])) // `&x[1..]`: the same address and length
        {
            emit_expr(e, n->a);
            break;
        }
        if (t->kind == TOK_AMP && type_kind(u->types[n->a]) == T_ARRAY) // &a: its first element's address
        {
            PUT(e, "((");
            out_type(e, type_ref(u->types[n->a]), n->tok);
            PUT(e, " *)");
            emit_expr(e, n->a);
            PUT(e, ")");
            break;
        }
        if (t->kind == TOK_MINUS && type >= T_U8 && type <= T_INT) // wraps, as `0 - x` does
        {
            PUT(e, "((");
            out_type(e, type, n->tok);
            PUT(e, ")(0 - (uint64_t)(");
            emit_expr(e, n->a);
            PUT(e, ")))");
            break;
        }
        put_c(e, '(');
        put_c(e, t->kind == TOK_AMP ? '&' : *TSTART(t)); // (a `&` the checker made has no text: amp_tok)
        emit_expr(e, n->a);
        PUT(e, ")");
        break;
    case AST_BIN_OP:
    {
        const char *op = t->kind == TOK_AND ? "&&" : t->kind == TOK_OR ? "||" : NULL;
        TypeId va = type_kind(u->types[n->a]) == T_PTR ? type_ref(u->types[n->a]) : u->types[n->a];
        TypeId vb = type_kind(u->types[n->b]) == T_PTR ? type_ref(u->types[n->b]) : u->types[n->b];
        if ((t->kind == TOK_CMP || t->kind == TOK_NEQ) &&
            (type_is_slice(u->types[n->a]) || type_is_slice(u->types[n->b]) ||
             (type_kind(va) == T_ARRAY && type_kind(vb) == T_ARRAY &&
              !(type_kind(u->types[n->a]) == T_PTR && type_kind(u->types[n->b]) == T_PTR))))
        {
            // two views: equal lengths and bytes (the checker took only elements that are their bytes)
            TypeId dyn = type_make(T_DYN, type_ref(type_is_slice(va) || type_kind(va) == T_ARRAY ? va : vb));
            char size[40];
            snprintf(size, sizeof(size), ", %uu))", type_layout(type_ref(dyn)).size);
            put(e, t->kind == TOK_NEQ ? "(!m_dyn_eq(" : "(m_dyn_eq(");
            emit_as(e, n->a, dyn);
            PUT(e, ", ");
            emit_as(e, n->b, dyn);
            put(e, size);
            break;
        }
        if ((t->kind == TOK_CMP || t->kind == TOK_NEQ) && type_kind(u->types[n->a]) == T_STRUCT &&
            type_kind(u->types[n->b]) == T_STRUCT)
        {
            // two structs, field by field (the checker took only numbers, bools, structs and arrays)
            char l[48], r[48], q[48];
            snprintf(l, sizeof(l), "m_el%u", (unsigned)id);
            snprintf(r, sizeof(r), "m_er%u", (unsigned)id);
            snprintf(q, sizeof(q), "m_eq%u", (unsigned)id);
            put(e, t->kind == TOK_NEQ ? "(!({ " : "(({ ");
            out_type(e, u->types[n->a], n->tok);
            put_c(e, ' ');
            put(e, l);
            PUT(e, " = ");
            emit_as(e, n->a, u->types[n->a]);
            PUT(e, "; ");
            out_type(e, u->types[n->a], n->tok);
            put_c(e, ' ');
            put(e, r);
            PUT(e, " = ");
            emit_as(e, n->b, u->types[n->a]);
            PUT(e, "; bool ");
            put(e, q);
            PUT(e, " = 1; ");
            emit_struct_equal(e, type_ref(u->types[n->a]), l, r, q, 0);
            put(e, q);
            PUT(e, "; }))");
            break;
        }
        if (u->types[n->a] == T_STR || u->types[n->b] == T_STR)
        {
            unsupported(e, n->tok, "an operator on strings");
        }
        // Arithmetic is done in the Modal type: u8 wraps at 256 at every step, as declared.
        // `+ - *` are computed in uint64_t and converted back: that is the same wrap as the
        // native code, where C's own arithmetic would be undefined on a signed overflow (and on
        // u16 * u16, which C promotes to int).
        int wraps = type >= T_U8 && type <= T_INT &&
                    (t->kind == TOK_PLUS || t->kind == TOK_MINUS || t->kind == TOK_STAR);
        if (wraps)
        {
            PUT(e, "((");
            out_type(e, type, n->tok);
            PUT(e, ")((uint64_t)(");
            emit_expr(e, n->a);
            PUT(e, ") ");
            put_n(e, TSTART(t), t->len);
            PUT(e, " (uint64_t)(");
            emit_expr(e, n->b);
            PUT(e, ")))");
            break;
        }
        TypeId ta = u->types[n->a], tb = u->types[n->b];
        int cmp = t->kind == TOK_CMP || t->kind == TOK_NEQ || t->kind == TOK_LT || t->kind == TOK_GT ||
                  t->kind == TOK_LE || t->kind == TOK_GE;
        if (cmp && ta != tb && ta >= T_U8 && ta <= T_INT && tb >= T_U8 && tb <= T_INT)
        {
            emit_mixed_compare(e, id);
            break;
        }
        if (t->kind == TOK_SLASH && type >= T_U8 && type <= T_INT)
        {
            // A zero divisor stops the program with its place, as in the native code.
            int line, col;
            source_pos(u->src, TSTART(t), &line, &col);
            PUT(e, "m_div_");
            out_type(e, type, n->tok);
            PUT(e, "(");
            emit_expr(e, n->a);
            PUT(e, ", ");
            emit_expr(e, n->b);
            PUT(e, ", \"");
            for (const char *c = u->path; *c; c++)
            {
                if (*c == '"' || *c == '\\')
                {
                    put_c(e, '\\');
                }
                put_c(e, *c);
            }
            char pos[48];
            snprintf(pos, sizeof(pos), ":%d:%d: division by zero\\n\")", line, col);
            put(e, pos);
            break;
        }
        if (type >= T_U8 && type <= T_INT)
        {
            PUT(e, "((");
            out_type(e, type, n->tok);
            PUT(e, ")");
        }
        else
        {
            PUT(e, "(");
        }
        PUT(e, "(");
        emit_expr(e, n->a);
        put_c(e, ' ');
        if (op)
        {
            put(e, op);
        }
        else
        {
            put_n(e, TSTART(t), t->len);
        }
        put_c(e, ' ');
        emit_expr(e, n->b);
        PUT(e, "))");
        break;
    }
    case AST_SELECTOR:
    {
        SymId member = u->refs[id];
        if ((u->types[n->a] == T_STR || type_is_slice(u->types[n->a])) && TOK(u, n->tok)->len == 3 &&
            memcmp(TSTART(TOK(u, n->tok)), "len", 3) == 0)
        {
            PUT(e, "((uint64_t)("); // `s.len`
            emit_expr(e, n->a);
            PUT(e, ").len)");
            break;
        }
        if (type_is_slice(u->types[n->a]) && TOK(u, n->tok)->len == 2 && !memcmp(TSTART(TOK(u, n->tok)), "at", 2))
        {
            PUT(e, "((uint64_t)(uintptr_t)("); // `xs.at`: the address
            emit_expr(e, n->a);
            PUT(e, ").ptr)");
            break;
        }
        if (member && SYM(member)->kind == SYM_CONST && emit_unsized(e, id))
        {
            break; // `util.limit`, an unsized constant of another module
        }
        uint64_t known;
        if (member && SYM(member)->kind == SYM_CONST && u->types[id] == T_ERROR && sema_comptime_value(member, &known))
        {
            char num[32]; // `panic.index`: a module's error, its number
            snprintf(num, sizeof(num), "%lluull", (unsigned long long)known);
            put(e, num);
            break;
        }
        if (sema_typeof_field(u, id, &known)) // `typeof(point).size`
        {
            char num[32];
            snprintf(num, sizeof(num), "%lluull", (unsigned long long)known);
            put(e, num);
            break;
        }
        if (!member || SYM(member)->kind != SYM_FIELD)
        {
            unsupported(e, n->tok, "using a method as a value");
            PUT(e, "0");
            break;
        }
        uint64_t constant;
        if (layout_field_use(member, &constant) != FIELD_KEPT) // no bytes: the constant it always is
        {
            char num[48];
            PUT(e, "(");
            if (NODE(u, n->a)->kind != AST_IDENT)
            {
                PUT(e, "(void)(");
                emit_expr(e, n->a);
                PUT(e, "), ");
            }
            PUT(e, "(");
            out_type(e, u->types[id], n->tok);
            snprintf(num, sizeof(num), ")%lluull)", (unsigned long long)constant);
            put(e, num);
            break;
        }
        if (is_self_ident(u, n->a))
        {
            PUT(e, "self->");
        }
        else
        {
            PUT(e, "(");
            emit_expr(e, n->a);
            put(e, type_kind(u->types[n->a]) == T_PTR ? ")->" : ").");
        }
        if (n->aux & SELECTOR_BODY)
        {
            PUT(e, "m_body");
        }
        else
        {
            out_tok(e, n->tok);
        }
        if (is_array_type(u->types[id]))
        {
            PUT(e, ".a"); // an array field: the array in its struct (emit_struct)
        }
        break;
    }
    case AST_CALL:
        if (is_array_type(u->types[id]) && sema_primitive(u, id) == PRIM_NONE)
        {
            PUT(e, "("); // an array a function returns: the array in its struct
            emit_call(e, id);
            PUT(e, ").a");
        }
        else
        {
            emit_call(e, id);
        }
        break;
    case AST_ASSIGN:
        if (NODE(u, n->a)->kind == AST_SELECTOR && u->refs[n->a] && SYM(u->refs[n->a])->kind == SYM_FIELD &&
            layout_field_use(u->refs[n->a], NULL) != FIELD_KEPT)
        {
            PUT(e, "(void)("); // a field with no bytes: the value is computed, and goes nowhere
            emit_as(e, n->b, u->types[n->a]);
            PUT(e, ")");
            break;
        }
        if (NODE(u, n->a)->kind == AST_SELECTOR && type_is_slice(u->types[NODE(u, n->a)->a]))
        {
            // `xs.len = n`, `xs.at = a` (R50): a word of the slice a field holds
            const AstNode *t = NODE(u, n->a);
            int at = TOK(u, t->tok)->len == 2;
            PUT(e, "(");
            emit_expr(e, t->a);
            if (at)
            {
                PUT(e, ").ptr = (const void *)(uintptr_t)(");
            }
            else
            {
                PUT(e, ").len = (");
            }
            emit_as(e, n->b, T_U64);
            PUT(e, ")");
            break;
        }
        emit_expr(e, n->a);
        PUT(e, " = ");
        emit_as(e, n->b, u->types[n->a]);
        break;
    case AST_FN_LIT:
        unsupported(e, n->tok, "a function literal inside another function");
        PUT(e, "0");
        break;
    case AST_MATCH:
        emit_match(e, id);
        break;
    case AST_IF:
    {
        const AstNode *br = NODE(u, n->b);
        TypeId ret = e->fn ? sema_fn_ret(&cx.units[SYM(e->fn)->unit], e->fn) : T_VOID;
        int saved = e->indent;
        PUT(e, "if (");
        emit_as(e, n->a, T_BOOL);
        PUT(e, ") {\n");
        e->indent = saved + 1;
        emit_stmt(e, br->a, ret);
        e->indent = saved;
        out_indent(e);
        PUT(e, "}");
        if (br->b)
        {
            PUT(e, " else {\n");
            e->indent = saved + 1;
            emit_stmt(e, br->b, ret);
            e->indent = saved;
            out_indent(e);
            PUT(e, "}");
        }
        break;
    }
    case AST_INDEX:
        emit_index(e, id);
        break;
    default:
        unsupported(e, n->tok, "this expression");
        PUT(e, "0");
        break;
    }
}

// ---- statements ------------------------------------------------------------------------------

// Is the call `id`, as the last act of function e->fn, one C can make a tail call (M_TAIL:
// clang's and GCC's musttail)? Modal's loops are recursion, and without it a long one runs out
// of stack: at -O0 always (`--run` builds without flags), and even optimized when the C
// compiler chooses not to. musttail needs the same prototype on both sides; with only numbers
// and bools passed, no argument can point into the frame that the callee takes over.
static int scalar_type(TypeId t)
{
    return t == T_VOID || t == T_BOOL || (type_is_int(t) && t != T_INT_LIT);
}

// An argument that is the caller's own immutable parameter, given on unchanged (`xs`, `out`): an
// array or a reference in it points into a frame below this one, never into the one a tail call
// hands over. (A local array, a mutable array parameter's copy, `&local`: this frame; not these.)
static int passed_on(const Unit *u, NodeId arg)
{
    while (arg && NODE(u, arg)->kind == AST_PAREN_GROUP)
    {
        arg = NODE(u, arg)->a;
    }
    return arg && NODE(u, arg)->kind == AST_IDENT && !u->refs[arg] && (NODE(u, arg)->aux & IDENT_PARAM);
}

static int tail_call(Emit *e, NodeId id)
{
    Unit *u = e->u;
    const AstNode *n = NODE(u, id);
    SymId caller = e->fn;
    if (n->kind != AST_CALL || !caller || (n->flags & AST_F_SINK) || sema_primitive(u, id) ||
        (SYM(caller)->flags & SYM_F_LOCAL_HEAP)) // (a `[n]T` local's memory outlives the callee)
    {
        return 0;
    }
    const AstNode *callee_node = NODE(u, n->a);
    SymId fn = u->refs[id];
    uint64_t size;
    if (sema_fn_two(fn) || sema_fn_two(caller))
    {
        return 0; // a result with its error: a struct, not the scalar musttail takes here
    }
    Capture caps[1];
    if (sema_captures(fn, caps, 1) || sema_captures(caller, caps, 1))
    {
        return 0; // a literal's captures are parameters the other does not have
    }
    for (int side = 0; side < 2; side++)
    {
        const SymId *given;
        uint32_t ng = sema_spec_functions(side ? caller : fn, &given);
        for (uint32_t g = 0; g < ng; g++)
        {
            if (sema_captures(given[g], caps, 1))
            {
                return 0; // (the same for a specialization that passes them on)
            }
        }
    }
    if (callee_node->kind != AST_IDENT || TOK(u, callee_node->tok)->kind == TOK_WRITE || !fn ||
        SYM(fn)->kind != SYM_METHOD || !SYM(fn)->decl || SYM(fn)->owner || SYM(caller)->owner ||
        sema_is_std_print(u, u->refs[n->a]) || sema_std_member(u, u->refs[n->a]) == STD_SYS_PUT ||
        sema_sizeof(u, id, &size))
    {
        return 0;
    }
    Unit *home = &cx.units[SYM(fn)->unit], *mine = &cx.units[SYM(caller)->unit];
    TypeId ret = sema_fn_ret(home, fn);
    if (ret != sema_fn_ret(mine, caller) || !(scalar_type(ret) || (returns_array(fn) && !e->result)))
    {
        return 0; // (an array: m_ret passed on, unless a local of this frame lives in it)
    }
    NodeId p = sema_fn_params(home, fn), q = sema_fn_params(mine, caller), arg = n->b;
    for (;;)
    {
        // (the types a specialization is for, and the functions given, are not passed: not compared)
        while (p && (sema_bound_type(fn, token_name(TOK(home, NODE(home, p)->tok))) != T_NONE ||
                     type_kind(sema_param_type(home, fn, p)) == T_FUNC))
        {
            p = NEXT(home, p);
            arg = arg ? NEXT(u, arg) : 0;
        }
        while (q && (sema_bound_type(caller, token_name(TOK(mine, NODE(mine, q)->tok))) != T_NONE ||
                     type_kind(sema_param_type(mine, caller, q)) == T_FUNC))
        {
            q = NEXT(mine, q);
        }
        if (!p || !q)
        {
            break;
        }
        TypeId t = sema_param_type(home, fn, p);
        if (t != sema_param_type(mine, caller, q) || t == T_VOID ||
            (!scalar_type(t) && !(passed_on(u, arg) && (type_kind(t) == T_ARRAY || type_kind(t) == T_PTR) &&
                                  !(NODE(home, p)->flags & AST_F_MUT))))
        {
            return 0;
        }
        p = NEXT(home, p);
        q = NEXT(mine, q);
        arg = arg ? NEXT(u, arg) : 0;
    }
    return !p && !q;
}

// `return call` as a tail call when it can be one (the value needs no conversion: the same type).
static void emit_tail(Emit *e, NodeId call)
{
    out_indent(e);
    e->musttail = 1;
    e->dest = returns_array(e->fn) ? "m_ret" : NULL; // an array: m_ret passed on
    emit_call(e, call);
    PUT(e, ";\n");
}

// `return v` where the result is an array: v written in the caller's place, m_ret. The local the
// function returns is there already; a call writes it there itself (a tail call when it can be).
static void emit_array_return(Emit *e, NodeId v, TypeId ret)
{
    Unit *u = e->u;
    const AstNode *n = NODE(u, v);
    out_indent(e);
    if (n->kind == AST_IDENT && e->result && token_name(TOK(u, n->tok)) == e->result)
    {
        PUT(e, "return;\n");
        return;
    }
    if (n->kind == AST_CALL && returns_array(u->refs[v]) && type_len(u->types[v]) == type_len(ret) &&
        (sema_primitive(u, v) == PRIM_NONE || sema_primitive(u, v) == PRIM_BOUND))
    {
        if (tail_call(e, v))
        {
            e->musttail = 1;
            e->dest = "m_ret";
            emit_call(e, v);
            PUT(e, ";\n");
            return;
        }
        PUT(e, "{ ");
        e->dest = "m_ret";
        emit_call(e, v);
        PUT(e, "; return; }\n");
        return;
    }
    PUT(e, "{ *m_ret = *(");
    out_arr_name(e, ret);
    PUT(e, " *)(");
    emit_expr(e, v);
    PUT(e, "); return; }\n");
}

// An array local: its elements packed, at zero or copied from `init`'s (`c := a` is a copy).
static void emit_array_local(Emit *e, NodeId id, TypeId t, NodeId init)
{
    Unit *u = e->u;
    const AstNode *n = NODE(u, id);
    int result = e->result && token_name(TOK(u, n->tok)) == e->result; // the one returned: m_ret's
    int called = init && NODE(u, init)->kind == AST_CALL && returns_array(u->refs[init]) &&
                 (sema_primitive(u, init) == PRIM_NONE || sema_primitive(u, init) == PRIM_BOUND) &&
                 type_len(t) == type_len(u->types[init]);
    out_indent(e);
    out_type(e, type_ref(t), n->tok);
    char len[96];
    if (result)
    {
        PUT(e, " *v_");
        out_tok(e, n->tok);
        PUT(e, " = m_ret->a;");
        if (!init)
        {
            PUT(e, " *m_ret = (");
            out_arr_name(e, sema_fn_ret(u, e->fn));
            PUT(e, "){0};");
        }
        PUT(e, "\n");
    }
    else
    {
        PUT(e, " v_");
        out_tok(e, n->tok);
        snprintf(len, sizeof(len), init ? "[%u];\n" : "[%u] = {0};\n", type_len(t)); // (an init writes all)
        put(e, len);
    }
    if (!init)
    {
        return;
    }
    out_indent(e);
    if (called) // an array a function returns: written straight into the local (no copy after)
    {
        char dest[160];
        size_t k = 0;
        if (result)
        {
            k = (size_t)snprintf(dest, sizeof(dest), "m_ret");
        }
        else
        {
            char name[96];
            const Token *tk = TOK(u, n->tok);
            size_t nl = tk->len < sizeof(name) - 1 ? tk->len : sizeof(name) - 1;
            memcpy(name, TSTART(tk), nl);
            name[nl] = 0;
            k = (size_t)snprintf(dest, sizeof(dest), "(m_arr_%u *)v_%s", (unsigned)u->types[init], name);
        }
        (void)k;
        e->dest = dest;
        emit_call(e, init);
        PUT(e, ";\n");
        return;
    }
    PUT(e, "{ const ");
    out_type(e, type_ref(t), n->tok);
    PUT(e, " *m_s = ");
    emit_expr(e, init);
    snprintf(len, sizeof(len), "; for (uint64_t m_k = 0; m_k < %uu; m_k++) v_", type_len(t));
    put(e, len);
    out_tok(e, n->tok);
    PUT(e, "[m_k] = m_s[m_k]; }\n");
}

static void emit_stmt(Emit *e, NodeId id, TypeId ret)
{
    Unit *u = e->u;
    const AstNode *n = NODE(u, id);
    int tail = e->tail && ret == T_VOID; // (taken here: nothing inside is last unless said below)
    e->tail = 0;

    switch (n->kind)
    {
    case AST_FOR: // (study, I1; sema's check_for says what it means)
    {
        const AstNode *h = NODE(u, n->a);
        const AstNode *w = NODE(u, h->a);
        TypeId t = u->types[n->a];
        char hi[32], lo[32];
        snprintf(hi, sizeof(hi), "m_hi%u", (unsigned)id);
        snprintf(lo, sizeof(lo), "m_lo%u", (unsigned)id);
        uint32_t index_tok = !h->b || n->aux == 2 ? n->tok + 1 : n->tok; // `for`: a name no program writes
        out_indent(e);
        PUT(e, "{\n");
        e->indent++;
        out_indent(e);
        if (!h->b) // lo..hi, both included: out after hi, before the index could wrap
        {
            out_type(e, t, n->tok);
            put(e, " ");
            put(e, lo);
            PUT(e, " = ");
            emit_as(e, w->a, t);
            PUT(e, ", ");
            put(e, hi);
            PUT(e, " = ");
            emit_as(e, w->b, t);
            PUT(e, ";\n");
            out_indent(e);
            PUT(e, "if (");
            put(e, lo);
            PUT(e, " <= ");
            put(e, hi);
            PUT(e, ") for (");
            out_type(e, t, n->tok);
            PUT(e, " v_");
            out_tok(e, index_tok);
            PUT(e, " = ");
            put(e, lo);
            PUT(e, ";; v_");
            out_tok(e, index_tok);
            PUT(e, "++) {\n");
            e->indent++;
            emit_stmt(e, n->b, ret);
            out_indent(e);
            PUT(e, "if (v_");
            out_tok(e, index_tok);
            PUT(e, " == ");
            put(e, hi);
            PUT(e, ") break;\n");
        }
        else
        {
            TypeId at = u->types[h->a];
            at = type_kind(at) == T_PTR ? type_ref(at) : at;
            PUT(e, "uint64_t ");
            put(e, hi);
            PUT(e, " = ");
            if (at == T_STR || type_is_slice(at))
            {
                PUT(e, "(");
                emit_expr(e, h->a);
                PUT(e, ").len");
            }
            else
            {
                char k[32];
                snprintf(k, sizeof(k), "%lluull", (unsigned long long)type_len(at));
                put(e, k);
            }
            PUT(e, ";\n");
            out_indent(e);
            PUT(e, "for (uint64_t v_");
            out_tok(e, index_tok);
            PUT(e, " = 0; v_");
            out_tok(e, index_tok);
            PUT(e, " < ");
            put(e, hi);
            PUT(e, "; v_");
            out_tok(e, index_tok);
            PUT(e, "++) {\n");
            e->indent++;
            emit_stmt(e, h->b, ret); // `x := xs[i]`
            emit_stmt(e, n->b, ret);
        }
        e->indent--;
        out_indent(e);
        PUT(e, "}\n");
        e->indent--;
        out_indent(e);
        PUT(e, "}\n");
        return;
    }
    case AST_BLOCK:
        out_indent(e);
        PUT(e, "{\n");
        e->indent++;
        for (NodeId s = n->a; s; s = NEXT(u, s))
        {
            e->tail = tail && !NEXT(u, s);
            emit_stmt(e, s, ret);
        }
        e->tail = 0;
        e->indent--;
        out_indent(e);
        PUT(e, "}\n");
        return;
    case AST_DEFINE:
        if (n->b) // `n, e := f()`: the value and its error (guards.md §5)
        {
            TypeId vt = u->types[id];
            SymId callee = NODE(u, n->a)->kind == AST_CALL ? u->refs[n->a]
                           : NODE(u, n->a)->kind == AST_MATCH && (NODE(u, n->a)->aux & MATCH_ERRORS)
                               ? u->refs[NODE(u, n->a)->a]
                               : 0;
            int fails = callee && sema_fn_fails(callee);
            int guard = NODE(u, n->a)->kind == AST_CALL; // a boundary: a panic below comes back here
            int has_value = vt != T_VOID && vt != T_NONE;
            char r[48], jb[48];
            snprintf(r, sizeof(r), "m_r%u", (unsigned)id);
            snprintf(jb, sizeof(jb), "m_jb%u", (unsigned)id);
            out_indent(e);
            if (has_value)
            {
                out_type(e, vt, n->tok);
                PUT(e, " v_");
                out_tok(e, n->tok);
                PUT(e, "; ");
            }
            PUT(e, "uint64_t v_");
            out_tok(e, n->b);
            PUT(e, ";\n");
            out_indent(e);
            NodeId arena = 0; // the arena, as it is at the call: given back on an error (DEFINE_ROLLBACK)
            if (guard && (n->aux & DEFINE_ROLLBACK))
            {
                for (NodeId a = NODE(u, n->a)->b; a && !arena; a = NEXT(u, a))
                {
                    const Token *t = TOK(u, NODE(u, a)->tok);
                    TypeId at = u->types[a];
                    if (NODE(u, a)->kind == AST_IDENT && type_kind(at) == T_PTR && t->len == 5 &&
                        memcmp(TSTART(t), "arena", 5) == 0)
                    {
                        arena = a;
                    }
                }
            }
            if (arena)
            {
                out_struct_name(e, type_ref(type_ref(u->types[arena])));
                char snap[40];
                snprintf(snap, sizeof(snap), " m_snap%u = *(", (unsigned)id);
                put(e, snap);
                emit_as(e, arena, u->types[arena]);
                PUT(e, "); ");
            }
            if (guard)
            {
                PUT(e, "{ jmp_buf ");
                put(e, jb);
                PUT(e, "; jmp_buf *m_outer = m_jb; m_jb = &");
                put(e, jb);
                PUT(e, "; if (!setjmp(");
                put(e, jb);
                PUT(e, ")) { ");
            }
            NodeId saved = e->handled;
            e->handled = n->a;
            if (fails)
            {
                out_res_name(e, vt);
                put(e, " ");
                put(e, r);
                PUT(e, " = ");
                emit_expr(e, n->a);
                PUT(e, "; ");
                if (has_value)
                {
                    PUT(e, "v_");
                    out_tok(e, n->tok);
                    PUT(e, " = ");
                    put(e, r);
                    PUT(e, ".v; ");
                }
                PUT(e, "v_");
                out_tok(e, n->b);
                PUT(e, " = ");
                put(e, r);
                PUT(e, ".e; ");
            }
            else // a call that cannot fail: its error is nil, unless a panic comes back
            {
                if (has_value)
                {
                    PUT(e, "v_");
                    out_tok(e, n->tok);
                    PUT(e, " = ");
                    emit_as(e, n->a, vt);
                    PUT(e, "; ");
                }
                else
                {
                    emit_expr(e, n->a);
                    PUT(e, "; ");
                }
                PUT(e, "v_");
                out_tok(e, n->b);
                PUT(e, " = 0; ");
            }
            e->handled = saved;
            if (guard)
            {
                PUT(e, "} else { ");
                if (has_value)
                {
                    PUT(e, "v_");
                    out_tok(e, n->tok);
                    PUT(e, " = (");
                    out_type(e, vt, n->tok);
                    PUT(e, "){0}; ");
                }
                PUT(e, "v_");
                out_tok(e, n->b);
                PUT(e, " = m_panic; } m_jb = m_outer; }");
            }
            if (arena)
            {
                char snap[64];
                PUT(e, " if (v_");
                out_tok(e, n->b);
                PUT(e, ") *(");
                emit_as(e, arena, u->types[arena]);
                snprintf(snap, sizeof(snap), ") = m_snap%u;", (unsigned)id);
                put(e, snap);
            }
            PUT(e, "\n");
            if (n->aux & DEFINE_UNREAD) // no line reads e: an error that reaches it stops the program
            {
                int line, col;
                source_pos(u->src, TSTART(TOK(u, n->b)), &line, &col);
                char tail[96];
                out_indent(e);
                PUT(e, "if (v_");
                out_tok(e, n->b);
                PUT(e, ") m_trap_k(5, \"");
                put(e, u->path);
                const Token *et = TOK(u, n->b);
                snprintf(tail, sizeof(tail), ":%d:%d: panic.unhandled: the error in '%.*s' is not handled\\n\");\n",
                         line, col, (int)et->len, TSTART(et));
                put(e, tail);
            }
            return;
        }
        if (NODE(u, n->a)->kind == AST_FN_LIT)
        {
            return; // the literal was emitted as a function of its own; calls name it directly
        }
        if (type_kind(u->types[id]) == T_FUNC) // `f := double`: calls name it; `a := f(x)`: bound
        {
            if (NODE(u, n->a)->kind == AST_CALL)
            {
                emit_bound_args(e, id);
            }
            return;
        }
        if (type_kind(u->types[id]) == T_ARRAY)
        {
            emit_array_local(e, id, u->types[id], n->a);
            return;
        }
        out_indent(e);
        out_type(e, u->types[id], n->tok);
        PUT(e, " v_");
        out_tok(e, n->tok);
        PUT(e, " = ");
        emit_as(e, n->a, u->types[id]);
        PUT(e, ";\n");
        return;
    case AST_FIELD_DECL: // a local with its type: its value converted to it, or zero
        if (n->aux & FIELD_RUNTIME)
        {
            // `[n]u8 buf` (R58): local_take's zeroed bytes, given back by m__heap_give when the
            // block is left by any path (C's cleanup, after a return's value is computed)
            uint32_t size = type_layout(type_ref(u->types[id])).size;
            heap_used = 1;
            out_indent(e);
            PUT(e, "void m__heap_give(uint64_t (*)[2]);\n");
            out_indent(e);
            PUT(e, "uint64_t m_heap_");
            out_tok(e, n->tok);
            PUT(e, "[2] __attribute__((cleanup(m__heap_give))) = {0, (uint64_t)(");
            emit_as(e, NODE(u, n->a)->b, T_U64);
            char num[48];
            snprintf(num, sizeof(num), ") * %uull};\n", size);
            put(e, num);
            out_indent(e);
            PUT(e, "m_heap_");
            out_tok(e, n->tok);
            PUT(e, "[0] = ");
            out_fn_name(e, sema_local_heap(0));
            PUT(e, "(m_heap_");
            out_tok(e, n->tok);
            PUT(e, "[1]);\n");
            out_indent(e);
            PUT(e, "m_dyn v_");
            out_tok(e, n->tok);
            PUT(e, " = {(const void *)(uintptr_t)m_heap_");
            out_tok(e, n->tok);
            PUT(e, "[0], m_heap_");
            out_tok(e, n->tok);
            snprintf(num, sizeof(num), "[1] / %uull};\n", size);
            put(e, num);
            return;
        }
        if (type_kind(u->types[id]) == T_ARRAY) // its elements start at zero, or are init's
        {
            emit_array_local(e, id, u->types[id], n->b);
            return;
        }
        out_indent(e);
        out_type(e, u->types[id], n->tok);
        PUT(e, " v_");
        out_tok(e, n->tok);
        PUT(e, " = ");
        if (n->b)
        {
            emit_as(e, n->b, u->types[id]);
        }
        else
        {
            put(e, type_kind(u->types[id]) == T_STRUCT ? "{0}" : "0");
        }
        PUT(e, ";\n");
        return;
    case AST_RETURN:
        if (e->fn && sema_fn_two(e->fn))
        {
            out_indent(e);
            emit_fail_return(e, n->a, ret);
            return;
        }
        if (n->a && is_array_type(ret))
        {
            emit_array_return(e, n->a, ret); // an array: written in the caller's place
            return;
        }
        if (n->a && NODE(u, n->a)->kind == AST_UNARY_OP && TOK(u, NODE(u, n->a)->tok)->kind == TOK_AMP &&
            NODE(u, NODE(u, n->a)->a)->kind == AST_STRUCT_LIT) // `return &point{ ... }`: built in self
        {
            out_indent(e);
            PUT(e, "*self = ");
            emit_expr(e, NODE(u, n->a)->a);
            PUT(e, ";\n");
            out_indent(e);
            PUT(e, "return self;\n");
            return;
        }
        if (n->a && tail_call(e, n->a))
        {
            emit_tail(e, n->a);
            return;
        }
        if (n->a && (returned_match(e, n->a, ret) || (returned_error(e, n->a, ret) && arms_tail(e, n->a, ret, 0))))
        {
            out_indent(e);
            emit_match_as(e, n->a, 1);
            PUT(e, "\n");
            return;
        }
        out_indent(e);
        PUT(e, "return");
        if (n->a)
        {
            PUT(e, " ");
            emit_as(e, n->a, ret);
        }
        PUT(e, ";\n");
        return;
    default:
        if (tail && n->kind == AST_CALL && tail_call(e, id))
        {
            emit_tail(e, id); // the last act of a void function, in a block or an arm: a loop's turn
            return;
        }
        out_indent(e);
        if (n->kind == AST_CALL && u->types[id] == T_ERROR && u->refs[id] && !sema_fn_fails(u->refs[id]) &&
            e->fn && (sema_fn_fails(e->fn) || ret == T_ERROR))
        {
            char err[32];
            snprintf(err, sizeof(err), "m_t%u", (unsigned)id); // `run()` alone: its error goes up
            PUT(e, "{ uint64_t ");
            put(e, err);
            PUT(e, " = ");
            emit_expr(e, id);
            PUT(e, "; ");
            emit_error_up(e, err);
            PUT(e, "}\n");
            return;
        }
        if (n->kind == AST_BIN_OP || n->kind == AST_UNARY_OP || n->kind == AST_IDENT || n->kind == AST_NUMBER_LIT)
        {
            PUT(e, "(void)"); // a value nothing takes (an arm's, in a statement): computed, dropped
        }
        e->tail = tail && n->kind == AST_MATCH; // a statement of arms: each arm's last act is the function's
        emit_expr(e, id);
        e->tail = 0;
        PUT(e, ";\n");
        return;
    }
}

// ---- declarations ----------------------------------------------------------------------------

static const AstNode *fn_node(const Unit *u, SymId fn)
{
    const AstNode *n = NODE(u, SYM(fn)->decl);
    return n->kind == AST_DEFINE ? NODE(u, n->a) : n;
}

// `static <ret> modal_name(<params>)`
static void emit_signature(Emit *e, SymId fn)
{
    Unit *u = e->u;
    int first = 1;

    PUT(e, "static ");
    if (sema_fn_two(fn))
    {
        out_res_name(e, sema_fn_ret(u, fn)); // the value and its error (or its side)
    }
    else if (is_array_type(sema_fn_ret(u, fn)))
    {
        PUT(e, "void"); // an array: written in the caller's place, m_ret
    }
    else
    {
        out_type(e, sema_fn_ret(u, fn), SYM(fn)->tok);
    }
    PUT(e, " ");
    out_fn_name(e, fn);
    PUT(e, "(");
    if (returns_array(fn))
    {
        out_arr_name(e, sema_fn_ret(u, fn));
        PUT(e, " *m_ret");
        first = 0;
    }
    if (SYM(fn)->owner)
    {
        put(e, first ? "" : ", ");
        out_struct_name(e, SYM(fn)->owner);
        PUT(e, " *self");
        first = 0;
    }
    int index = 0;
    for (NodeId p = sema_fn_params(u, fn); p; p = NEXT(u, p), index++)
    {
        TypeId pt = sema_param_type(u, fn, p);
        if (type_kind(pt) == T_FUNC || sema_bound_type(fn, token_name(TOK(u, NODE(u, p)->tok))) != T_NONE)
        {
            continue; // `f: function(...)`, `T: type` in a specialization: known while compiling, not passed
        }
        put(e, first ? "" : ", ");
        if (type_kind(pt) == T_ARRAY) // by its address; a mutable one is copied in (emit_function)
        {
            PUT(e, "const ");
            out_type(e, type_ref(pt), NODE(u, p)->tok);
            PUT(e, " *");
            out_param_name(e, p, index);
            if (NODE(u, p)->flags & AST_F_MUT)
            {
                PUT(e, "__in");
            }
            first = 0;
            continue;
        }
        out_type(e, pt, NODE(u, p)->tok);
        put_c(e, ' ');
        out_param_name(e, p, index);
        first = 0;
    }
    uint32_t nc; // a literal's captures: parameters after its own, named as the locals they are
    Capture *caps = sema_captures_all(fn, &nc);
    for (uint32_t i = 0; i < nc; i++)
    {
        put(e, first ? "" : ", ");
        out_type(e, caps[i].type, 0);
        const Name *nm = name_at(caps[i].name);
        PUT(e, " v_");
        put_n(e, nm->start, nm->len);
        first = 0;
    }
    free(caps);
    const SymId *given; // a specialization made for literals that read their callers' locals: those too
    uint32_t ng = sema_spec_functions(fn, &given);
    for (uint32_t g = 0; g < ng; g++)
    {
        uint32_t gc;
        Capture *gcaps = sema_captures_all(given[g], &gc);
        for (uint32_t i = 0; i < gc; i++)
        {
            put(e, first ? "" : ", ");
            out_type(e, gcaps[i].type, 0);
            const Name *nm = name_at(sema_capture_name(given[g], gcaps[i].name));
            PUT(e, " v_");
            put_n(e, nm->start, nm->len);
            first = 0;
        }
        free(gcaps);
    }
    put(e, first ? "void)" : ")");
}

// A clause with patterns starts by testing them; when they do not match, the same arguments
// go to the next clause.
static void emit_clause_test(Emit *e, SymId fn, TypeId ret)
{
    Unit *u = e->u;
    SymId next = sema_next_clause(u, fn);
    int patterned = 0;
    for (NodeId p = sema_fn_params(u, fn); p && !next; p = NEXT(u, p))
    {
        Pattern pat;
        patterned |= sema_pattern_of(u, p, SYM(fn)->owner, &pat, 0);
    }
    if (!next && !patterned)
    {
        return;
    }
    PUT(e, "    if (!(");
    int index = 0, first = 1;
    for (NodeId p = sema_fn_params(u, fn); p; p = NEXT(u, p), index++)
    {
        Pattern pat;
        if (!sema_pattern_of(u, p, SYM(fn)->owner, &pat, 0))
        {
            continue;
        }
        put(e, first ? "" : " && ");
        first = 0;
        emit_pattern_cond(e, &pat, sema_param_type(u, fn, p), (Subject){p, index, NULL});
    }
    PUT(e, "))\n    {\n        ");
    if (!next) // no clause takes these values: the call does nothing (a nil clause set)
    {
        PUT(e, "return;\n    }\n");
        return;
    }
    int into = returns_array(fn); // an array result: the next clause writes it in m_ret too
    // The same prototype: a tail call. An immutable array or reference is passed on as it came
    // (it points below this frame); a mutable array is this frame's copy.
    int tail = (scalar_type(ret) || into) && !SYM(fn)->owner;
    for (NodeId p = sema_fn_params(u, fn); p && tail; p = NEXT(u, p))
    {
        TypeId pt = sema_param_type(u, fn, p);
        tail = scalar_type(pt) || ((type_kind(pt) == T_ARRAY || type_kind(pt) == T_PTR) &&
                                   !(NODE(u, p)->flags & AST_F_MUT));
    }
    put(e, tail ? "M_TAIL " : ret == T_VOID || into ? "" : "return ");
    out_fn_name(e, next);
    PUT(e, "(");
    first = 1;
    if (into)
    {
        PUT(e, "m_ret");
        first = 0;
    }
    if (SYM(fn)->owner)
    {
        put(e, first ? "" : ", ");
        PUT(e, "self");
        first = 0;
    }
    index = 0;
    for (NodeId p = sema_fn_params(u, fn); p; p = NEXT(u, p), index++)
    {
        put(e, first ? "" : ", ");
        out_param_name(e, p, index);
        first = 0;
    }
    put(e, (ret == T_VOID || into) && !tail ? ");\n        return;\n    }\n" : ");\n    }\n");
}

static void emit_function(Emit *e, SymId fn)
{
    Unit *u = e->u;
    const AstNode *n = fn_node(u, fn);
    TypeId ret = sema_fn_ret(u, fn);

    emit_signature(e, fn);
    PUT(e, "\n{\n");
    e->indent = 1;
    e->fn = fn;
    if (SYM(fn)->owner)
    {
        PUT(e, "    (void)self;\n");
    }
    int pindex = 0;
    for (NodeId p = sema_fn_params(u, fn); p; p = NEXT(u, p), pindex++) // a mutable array: its own copy
    {
        TypeId pt = sema_param_type(u, fn, p);
        if (type_kind(pt) != T_ARRAY || !(NODE(u, p)->flags & AST_F_MUT))
        {
            continue;
        }
        PUT(e, "    ");
        out_type(e, type_ref(pt), NODE(u, p)->tok);
        put_c(e, ' ');
        out_param_name(e, p, pindex);
        char len[96];
        snprintf(len, sizeof(len), "[%u]; for (uint64_t m_k = 0; m_k < %uu; m_k++) ", type_len(pt), type_len(pt));
        put(e, len);
        out_param_name(e, p, pindex);
        PUT(e, "[m_k] = ");
        out_param_name(e, p, pindex);
        PUT(e, "__in[m_k];\n");
    }
    emit_clause_test(e, fn, ret);
    if (n->flags & AST_F_ONELINE)
    {
        NodeId body = fn_body(u, (NodeId)(n - u->nodes.data));
        if (is_array_type(ret) && !sema_fn_two(fn))
        {
            emit_array_return(e, body, ret);
        }
        else if (tail_call(e, body))
        {
            emit_tail(e, body);
        }
        else if (returned_any(e, body, ret) && arms_tail(e, body, ret, 0))
        {
            out_indent(e); // `: if k { 0: acc, _: f(k - 1, ...) }`: each arm returns, a call a tail call
            emit_match_as(e, body, 1);
            PUT(e, "\n");
        }
        else if (ret == T_VOID && NODE(u, body)->kind == AST_MATCH)
        {
            e->tail = 1; // arms of a void function: each arm's last act is the function's
            emit_stmt(e, body, ret);
            e->tail = 0;
        }
        else
        {
            out_indent(e);
            PUT(e, "return ");
            emit_as(e, body, ret);
            PUT(e, ";\n");
        }
    }
    else
    {
        e->result = result_local(u, fn, fn_body(u, (NodeId)(n - u->nodes.data)));
        for (NodeId s = NODE(u, fn_body(u, (NodeId)(n - u->nodes.data)))->a; s; s = NEXT(u, s))
        {
            // A void function's last statement, a call of the same prototype: a tail call too.
            if (!NEXT(u, s) && ret == T_VOID && tail_call(e, s))
            {
                emit_tail(e, s);
                continue;
            }
            e->tail = !NEXT(u, s) && ret == T_VOID; // a block or arms there: their last calls too
            emit_stmt(e, s, ret);
            e->tail = 0;
        }
    }
    e->indent = 0;
    e->fn = 0;
    e->result = 0;
    PUT(e, "}\n\n");
}

// The local a function returning an array returns (`[N]T out ... return out`): it can live in
// the caller's place itself when every return is `return out`, it is the only local of that
// name, no parameter has it, and no arm returns (a body of arms on the parameters).
typedef struct
{
    NameId name;
    int decls, other;
} ResultScan;

static void scan_result(const Unit *u, NodeId id, ResultScan *r, int list, int depth)
{
    for (; id && depth < 256; id = list ? NEXT(u, id) : 0)
    {
        const AstNode *n = NODE(u, id);
        if (n->kind == AST_FN_LIT)
        {
            continue; // a function of its own
        }
        if (n->kind == AST_MATCH && !n->a)
        {
            r->other = 1; // arms on the parameters: an arm may return
        }
        if (n->kind == AST_RETURN)
        {
            const AstNode *v = n->a ? NODE(u, n->a) : NULL;
            NameId name = v && v->kind == AST_IDENT ? token_name(TOK(u, v->tok)) : 0;
            if (!name || (r->name && r->name != name))
            {
                r->other = 1;
            }
            r->name = name;
        }
        uint8_t mask = n->kind < AST__COUNT ? ast_child_mask[n->kind] : 0;
        if ((mask & 1) && n->a)
        {
            scan_result(u, n->a, r, 1, depth + 1);
        }
        if ((mask & 2) && n->b)
        {
            scan_result(u, n->b, r, 1, depth + 1);
        }
    }
}

static void count_decls(const Unit *u, NodeId id, ResultScan *r, int list, int depth)
{
    for (; id && depth < 256; id = list ? NEXT(u, id) : 0)
    {
        const AstNode *n = NODE(u, id);
        if (n->kind == AST_FN_LIT)
        {
            continue;
        }
        if ((n->kind == AST_DEFINE || n->kind == AST_FIELD_DECL) && token_name(TOK(u, n->tok)) == r->name)
        {
            r->decls += is_array_type(u->types[id]) ? 1 : 2;
        }
        uint8_t mask = n->kind < AST__COUNT ? ast_child_mask[n->kind] : 0;
        if ((mask & 1) && n->a)
        {
            count_decls(u, n->a, r, 1, depth + 1);
        }
        if ((mask & 2) && n->b)
        {
            count_decls(u, n->b, r, 1, depth + 1);
        }
    }
}

static NameId result_local(Unit *u, SymId fn, NodeId body)
{
    if (!returns_array(fn) || sema_next_clause(u, fn))
    {
        return 0;
    }
    ResultScan r = {0};
    scan_result(u, NODE(u, body)->a, &r, 1, 0);
    if (r.other || !r.name)
    {
        return 0;
    }
    for (NodeId p = sema_fn_params(u, fn); p; p = NEXT(u, p))
    {
        if (token_name(TOK(u, NODE(u, p)->tok)) == r.name)
        {
            return 0;
        }
    }
    count_decls(u, NODE(u, body)->a, &r, 1, 0);
    return r.decls == 1 ? r.name : 0;
}

// Is this a function the backend can emit? Module-level `self` functions are not, yet.
static int emittable(Emit *e, SymId fn, int report)
{
    if (sema_is_generic(fn))
    {
        return 0; // made once per type: only its specializations are C functions
    }
    const AstNode *n = fn_node(e->u, fn);
    if (!SYM(fn)->owner && (n->flags & AST_F_SELF))
    {
        if (report)
        {
            unsupported(e, SYM(fn)->tok, "a module-level function that takes `self`");
        }
        return 0;
    }
    return 1;
}

// The field symbol a field declaration of struct st declares (an accessor may share its name).
static SymId field_of_decl(const Unit *u, SymId st, NodeId m)
{
    const Token *field = TOK(u, NODE(u, m)->tok);
    SymId s = scope_find(scope_at(SYM(st)->scope_ref), TSTART(field), field->len);
    while (s && SYM(s)->kind != SYM_FIELD)
    {
        s = SYM(s)->next;
    }
    return s;
}

static void emit_struct(Emit *e, NodeId decl)
{
    Unit *u = e->u;
    const AstNode *n = NODE(u, decl);
    const Token *name = TOK(u, n->tok);
    SymId self = scope_find_token(u->scope, name);
    int fields = 0, has_str = 0;
    int block = self && sema_is_register_block(self);
    uint32_t pos = 0;

    for (NodeId m = n->a; m && self; m = NEXT(u, m)) // an array field is a struct `m_arr_t` (C has no
    {                                                // array values): declared first
        if (NODE(u, m)->kind != AST_FIELD_DECL || layout_member_gone(self, m))
        {
            continue;
        }
        SymId f = field_of_decl(u, self, m);
        TypeId ft = f ? sema_value_type(u, f) : T_NONE;
        if (is_array_type(ft))
        {
            emit_arr_type(e, ft);
        }
    }
    PUT(e, "struct ");
    out_struct_name(e, self);
    PUT(e, "\n{\n");
    // The fields in the order sema/layout.c put them (largest alignment first, or as written in
    // a register block): C then lays them out at the same offsets.
    NodeId by_offset[64];
    uint32_t nf = 0, total = 0;
    for (NodeId m = n->a; m; m = NEXT(u, m))
    {
        if (NODE(u, m)->kind == AST_STRUCT_DECL)
        {
            unsupported(e, NODE(u, m)->tok, "a struct declared inside another struct");
        }
        if (NODE(u, m)->kind != AST_FIELD_DECL || (self && layout_member_gone(self, m)))
        {
            continue; // no bytes: not declared in C either
        }
        total++;
        uint32_t at = self ? layout_member_offset(self, m) : 0, k = nf < 64 ? nf++ : 64;
        while (k < 64 && k > 0 && layout_member_offset(self, by_offset[k - 1]) > at)
        {
            by_offset[k] = by_offset[k - 1];
            k--;
        }
        if (k < 64)
        {
            by_offset[k] = m;
        }
    }
    int as_written = !self || total > 64;
    uint32_t next = 0;
    for (NodeId m = as_written ? n->a : (nf ? by_offset[0] : 0); m;
         m = as_written ? NEXT(u, m) : (++next < nf ? by_offset[next] : 0))
    {
        const AstNode *member = NODE(u, m);
        if (member->kind != AST_FIELD_DECL || (self && layout_member_gone(self, m)))
        {
            continue;
        }
        const Token *field = TOK(u, member->tok);
        SymId s = scope_find(scope_at(SYM(self)->scope_ref), TSTART(field), field->len);
        while (s && SYM(s)->kind != SYM_FIELD)
        {
            s = SYM(s)->next; // skip an accessor that shares the field's name
        }
        if (block && s) // a register: padding up to its offset, and every access volatile
        {
            uint32_t at = field_offset_of(s);
            if (at > pos)
            {
                char pad[64];
                snprintf(pad, sizeof(pad), "    uint8_t m_pad_%u[%u];\n", at, at - pos);
                put(e, pad);
            }
            pos = at + type_layout(sema_value_type(u, s)).size;
        }
        put(e, block ? "    volatile " : "    ");
        if (s && is_array_type(sema_value_type(u, s)))
        {
            out_arr_name(e, sema_value_type(u, s));
        }
        else
        {
            out_type(e, s ? sema_value_type(u, s) : T_NONE, member->tok);
        }
        put_c(e, ' ');
        if (member->aux == FIELD_BODY)
        {
            PUT(e, "m_body"); // the nameless field: a name Modal cannot write
        }
        else
        {
            put_n(e, TSTART(field), field->len);
        }
        PUT(e, ";\n");
        fields++;
        has_str |= s && (sema_value_type(u, s) == T_STR || type_kind(sema_value_type(u, s)) == T_STRUCT);
    }
    if (!fields)
    {
        PUT(e, "    char m_empty;\n"); // C has no empty structs
    }
    PUT(e, "};\n");
    // The C compiler checks that sema/layout.c put every field where C does (a string differs:
    // two words in C, one pointer natively). C99: an array of size -1 is an error.
    for (NodeId m = n->a; m && !has_str && self; m = NEXT(u, m))
    {
        const AstNode *member = NODE(u, m);
        if (member->kind != AST_FIELD_DECL || (self && layout_member_gone(self, m)))
        {
            continue;
        }
        const Token *field = TOK(u, member->tok);
        SymId s = scope_find(scope_at(SYM(self)->scope_ref), TSTART(field), field->len);
        while (s && SYM(s)->kind != SYM_FIELD)
        {
            s = SYM(s)->next;
        }
        if (!s)
        {
            continue;
        }
        char check[96];
        PUT(e, "typedef char ");
        out_struct_name(e, self);
        PUT(e, "_layout_");
        if (member->aux == FIELD_BODY)
        {
            PUT(e, "m_body[offsetof(struct ");
            out_struct_name(e, self);
            PUT(e, ", m_body");
        }
        else
        {
            put_n(e, TSTART(field), field->len);
            PUT(e, "[offsetof(struct ");
            out_struct_name(e, self);
            PUT(e, ", ");
            put_n(e, TSTART(field), field->len);
        }
        snprintf(check, sizeof(check), ") == %u ? 1 : -1];\n", field_offset_of(s));
        put(e, check);
    }
    if (self && !has_str)
    {
        char check[64];
        PUT(e, "typedef char ");
        out_struct_name(e, self);
        PUT(e, "_size[sizeof(struct ");
        out_struct_name(e, self);
        snprintf(check, sizeof(check), ") == %u ? 1 : -1];\n", type_layout(type_make(T_STRUCT, self)).size);
        put(e, check);
    }
    PUT(e, "\n");
}

// A struct the C program declares: a top-level struct of a file that is part of the program.
static int c_struct(SymId st)
{
    const Symbol *s = SYM(st);
    if (s->kind != SYM_STRUCT || s->owner || !s->decl)
    {
        return 0;
    }
    const Unit *home = &cx.units[s->unit];
    return !home->is_manifest && !home->broken && !home->provided &&
           NODE(home, s->decl)->kind == AST_STRUCT_DECL;
}

// Defines st, after the structs its fields hold by value (C needs those complete first).
static void emit_struct_after_fields(Emit *e, SymId st, uint8_t *defined)
{
    if (defined[st] || !c_struct(st))
    {
        return;
    }
    defined[st] = 1;
    Unit *home = &cx.units[SYM(st)->unit];
    for (NodeId m = NODE(home, SYM(st)->decl)->a; m; m = NEXT(home, m))
    {
        if (NODE(home, m)->kind != AST_FIELD_DECL)
        {
            continue;
        }
        const Token *field = TOK(home, NODE(home, m)->tok);
        SymId f = scope_find(scope_at(SYM(st)->scope_ref), TSTART(field), field->len);
        while (f && SYM(f)->kind != SYM_FIELD)
        {
            f = SYM(f)->next;
        }
        TypeId t = f ? sema_value_type(home, f) : T_NONE;
        while (type_kind(t) == T_ARRAY)
        {
            t = type_ref(t); // `[4]point ps`: point first
        }
        if (f && type_kind(t) == T_STRUCT)
        {
            emit_struct_after_fields(e, type_ref(t), defined);
        }
    }
    e->u = home;
    emit_struct(e, SYM(st)->decl);
}

static const char *const prelude =
    "// Generated by the Modal compiler (backend: c). Do not edit.\n"
    "#include <stdbool.h>\n"
    "#include <stddef.h>\n"
    "#include <stdint.h>\n"
    "#include <stdlib.h>\n" // exit
    "#include <unistd.h>\n" // write: the only system interface the program uses (docs/std.md §1)
    "#include <setjmp.h>\n" // a boundary (`n, e := f()`, guards.md §5): a panic below comes back to it
    "\n"
    "typedef struct\n" // `[..]T`: a length only the run knows; a []u8 is one, [..]u8
    "{\n"
    "    const uint8_t *ptr;\n"
    "    uint64_t len;\n"
    "} m_dyn;\n"
    "typedef m_dyn m_str;\n"
    "\n"
    "#define M_STR(s) ((m_str){(const uint8_t *)(s), sizeof(s) - 1})\n"
    // std.sys.call: a Linux system call, made here (no C library function is called for it).
    "#if defined(__linux__) && defined(__x86_64__)\n"
    "static inline int64_t m_sys(uint64_t n, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f)\n"
    "{\n"
    "    register uint64_t r10 __asm__(\"r10\") = d, r8 __asm__(\"r8\") = e, r9 __asm__(\"r9\") = f;\n"
    "    uint64_t r;\n"
    "    __asm__ volatile(\"syscall\" : \"=a\"(r) : \"a\"(n), \"D\"(a), \"S\"(b), \"d\"(c), \"r\"(r10), \"r\"(r8), \"r\"(r9)\n"
    "                     : \"rcx\", \"r11\", \"memory\");\n"
    "    return (int64_t)r;\n"
    "}\n"
    "#elif defined(__linux__) && defined(__aarch64__)\n"
    "static inline int64_t m_sys(uint64_t n, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f)\n"
    "{\n"
    "    register uint64_t x8 __asm__(\"x8\") = n, x0 __asm__(\"x0\") = a, x1 __asm__(\"x1\") = b, x2 __asm__(\"x2\") = c;\n"
    "    register uint64_t x3 __asm__(\"x3\") = d, x4 __asm__(\"x4\") = e, x5 __asm__(\"x5\") = f;\n"
    "    __asm__ volatile(\"svc #0\" : \"+r\"(x0) : \"r\"(x8), \"r\"(x1), \"r\"(x2), \"r\"(x3), \"r\"(x4), \"r\"(x5) : \"memory\");\n"
    "    return (int64_t)x0;\n"
    "}\n"
    "#else\n"
    "#define m_sys(...) m_sys_is_a_linux_system_call_and_this_is_not_linux\n"
    "#endif\n"
    // A tail call (`return f(...)` of the same prototype): Modal's loops are recursion.
    "#if defined(__has_attribute)\n"
    "#if __has_attribute(musttail)\n"
    "#define M_TAIL __attribute__((musttail)) return\n"
    "#endif\n"
    "#endif\n"
    "#ifndef M_TAIL\n"
    "#define M_TAIL return\n"
    "#endif\n"
    "#if defined(__GNUC__) || defined(__clang__)\n"
    "#define M_RT static inline __attribute__((unused))\n"
    "#else\n"
    "#define M_RT static inline\n"
    "#endif\n"
    "\n"
    // The program's output: a buffer written with write(2) when full and at the end, as the
    // native runtime does. No stdio: the C backend's programs use only write and exit. (mrt_:
    // no Modal name becomes it, so a program's own `out` or `put` cannot clash.)
    "static uint8_t mrt_buf[4096];\n"
    "static size_t mrt_len;\n"
    "M_RT void mrt_out(int fd, const uint8_t *p, size_t n) {\n"
    "    while (n) { ssize_t k = write(fd, p, n); if (k <= 0) return; p += k; n -= (size_t)k; }\n"
    "}\n"
    "M_RT void mrt_flush(void) { mrt_out(1, mrt_buf, mrt_len); mrt_len = 0; }\n"
    "M_RT void mrt_put(const uint8_t *p, size_t n) {\n"
    "    if (n > sizeof(mrt_buf) - mrt_len) { mrt_flush(); if (n > sizeof(mrt_buf)) { mrt_out(1, p, n); return; } }\n"
    "    for (size_t i = 0; i < n; i++) mrt_buf[mrt_len + i] = p[i];\n"
    "    mrt_len += n;\n"
    "}\n"
    "M_RT void m_write_str(m_str s) { mrt_put(s.ptr, s.len); }\n"
    // `a == b` of two views: equal lengths, then equal bytes (size: an element's)
    "M_RT bool m_dyn_eq(m_dyn a, m_dyn b, uint64_t size) {\n"
    "    uint64_t i = 0, n = a.len * size;\n"
    "    if (a.len != b.len) return false;\n"
    "#if defined(__GNUC__) || defined(__clang__)\n" // 8 bytes at a time (a load, not a call)
    "    for (uint64_t x, y; i + 8 <= n; i += 8) {\n"
    "        __builtin_memcpy(&x, a.ptr + i, 8); __builtin_memcpy(&y, b.ptr + i, 8);\n"
    "        if (x != y) return false;\n"
    "    }\n"
    "#endif\n"
    "    for (; i < n; i++) if (a.ptr[i] != b.ptr[i]) return false;\n"
    "    return true;\n"
    "}\n"
    // A trap: the output so far, then the place, then status 1 (as the native backends do).
    // A panic (k: its number) goes back to the boundary there is; else the program stops.
    "static jmp_buf *m_jb; static uint64_t m_panic;\n"
    "M_RT void m_trap_k(uint64_t k, const char *m) {\n"
    "    if (m_jb) { m_panic = k; longjmp(*m_jb, 1); }\n"
    "    size_t n = 0; while (m[n]) n++;\n"
    "    mrt_flush(); mrt_out(2, (const uint8_t *)m, n); exit(1);\n"
    "}\n"
    // a part of trap(a, b, ...) (docs/std.md): written after the output so far, then the next
    // (nothing while a boundary waits: the panic comes back to it)
    "M_RT void m_trap_part(m_str s) { if (m_jb) return; mrt_flush(); mrt_out(2, s.ptr, s.len); }\n"
    // std's any (std/any.modal): T(a) gives a's address when a holds a T, and traps otherwise.
    "M_RT void *m_unany(const uint64_t *a, uint64_t id, const char *m) {\n"
    "    if (((const uint64_t *)(uintptr_t)a[1])[0] != id) m_trap_k(4, m); return (void *)(uintptr_t)a[0];\n"
    "}\n"
    // Division: a zero divisor traps; the smallest signed value by -1 wraps (as `0 - x` does).
    "#define M_DIV(T) M_RT T m_div_##T(T a, T b, const char *m) { if (!b) m_trap_k(1, m); \\\n"
    "    if ((T)-1 < 0 && b == (T)-1) return (T)(0 - (uint64_t)a); return (T)(a / b); }\n"
    "M_DIV(uint8_t) M_DIV(uint16_t) M_DIV(uint32_t) M_DIV(uint64_t)\n"
    "M_DIV(int8_t) M_DIV(int16_t) M_DIV(int32_t) M_DIV(int64_t)\n"
    // An index: past the length, the program stops with its place (as in the native code).
    "M_RT uint64_t m_index(uint64_t i, uint64_t n, const char *m) { if (i >= n) m_trap_k(2, m); return i; }\n"
    "M_RT void m_write_uint(unsigned long long n) {\n"
    "    uint8_t b[24]; int i = 24;\n"
    "    do { b[--i] = (uint8_t)('0' + n % 10); n /= 10; } while (n);\n"
    "    mrt_put(b + i, (size_t)(24 - i));\n"
    "}\n"
    "M_RT void m_write_int(long long n) {\n"
    "    if (n < 0) { uint8_t minus = '-'; mrt_put(&minus, 1); m_write_uint(0ull - (unsigned long long)n); }\n"
    "    else m_write_uint((unsigned long long)n);\n"
    "}\n"
    "M_RT void m_write_bool(bool b) { m_write_str(b ? M_STR(\"true\") : M_STR(\"false\")); }\n"
    "M_RT void m_write_byte(uint8_t b) { mrt_put(&b, 1); }\n"
    "\n"
    "/* output through the program's `out`: every byte to its put method */\n"
    "typedef void (*m_sink)(void *, uint8_t);\n"
    "M_RT void m_sink_str(void *o, m_sink p, m_str s) { for (size_t i = 0; i < s.len; i++) p(o, s.ptr[i]); }\n"
    "M_RT void m_sink_uint(void *o, m_sink p, unsigned long long n) {\n"
    "    uint8_t b[24]; int i = 24;\n"
    "    do { b[--i] = (uint8_t)('0' + n % 10); n /= 10; } while (n);\n"
    "    while (i < 24) p(o, b[i++]);\n"
    "}\n"
    "M_RT void m_sink_int(void *o, m_sink p, long long n) {\n"
    "    if (n < 0) { p(o, '-'); m_sink_uint(o, p, 0ull - (unsigned long long)n); }\n"
    "    else m_sink_uint(o, p, (unsigned long long)n);\n"
    "}\n"
    "M_RT void m_sink_bool(void *o, m_sink p, bool b) { m_sink_str(o, p, b ? M_STR(\"true\") : M_STR(\"false\")); }\n"
    "\n";

// One Emit for the whole job: it holds the output buffer between the three calls.
static Emit emit_state;


// A string or struct value the compiler computed (docs/comptime.md), as a C initializer: the
// fields by name, a string as its bytes and length.
static void emit_computed(Emit *e, const ComptimeAggregate *c, TypeId t, uint32_t off)
{
    char buf[64];
    if (t == T_STR)
    {
        const uint8_t *b = c->str[off / 8];
        uint32_t n = c->len[off / 8];
        PUT(e, "{(const uint8_t *)\"");
        for (uint32_t i = 0; i < n; i++)
        {
            snprintf(buf, sizeof(buf), "\\%03o", b[i]); // octal: never joins the next character
            put(e, buf);
        }
        snprintf(buf, sizeof(buf), "\", %u}", n);
        put(e, buf);
        return;
    }
    if (type_kind(t) == T_STRUCT)
    {
        SymId st = type_ref(t);
        Unit *home = &cx.units[SYM(st)->unit];
        PUT(e, "{");
        int first = 1;
        for (NodeId m = NODE(home, SYM(st)->decl)->a; m; m = NEXT(home, m))
        {
            if (NODE(home, m)->kind != AST_FIELD_DECL || layout_member_gone(st, m))
            {
                continue;
            }
            const Token *field = TOK(home, NODE(home, m)->tok);
            put(e, first ? "." : ", .");
            first = 0;
            put_n(e, TSTART(field), field->len);
            PUT(e, " = ");
            emit_computed(e, c, sema_type_of(home, NODE(home, m)->a, st), off + layout_member_offset(st, m));
        }
        PUT(e, "}");
        return;
    }
    // a number or a bool: its bytes at off, little-endian in the slots
    uint32_t size = type_layout(t).size;
    uint64_t v = 0;
    memcpy(&v, (const uint8_t *)c->slots + off, size > 8 ? 8 : size);
    int is_signed = t == T_I8 || t == T_I16 || t == T_I32 || t == T_I64 || t == T_INT;
    if (is_signed && size < 8 && (v >> (size * 8 - 1)) & 1)
    {
        v |= ~0ull << (size * 8);
    }
    if (is_signed && (int64_t)v < 0)
    {
        snprintf(buf, sizeof(buf), "(-%lldll - 1)", (long long)~v); // -2^63 too
    }
    else
    {
        snprintf(buf, sizeof(buf), "%lluull", (unsigned long long)v);
    }
    put(e, buf);
}

static void backend_c_begin(const BackendJob *job)
{
    Unit *u = job->entry;
    // A program compiled again (main.c: a field `==` reads) starts from nothing written: what
    // the last begin left, which end gives back otherwise, is dropped.
    free(emit_state.mem);
    npieces = 0;
    piece_names_len = 0;
    heap_used = 0;
    if (res_emitted)
    {
        memset(res_emitted, 0, res_cap);
    }
    if (arr_emitted)
    {
        memset(arr_emitted, 0, arr_cap);
    }
    if (c_desc)
    {
        memset(c_desc, 0, c_desc_cap);
    }
    emit_state = (Emit){.u = u, .out = job->out};
    Emit *e = &emit_state;
    if (clause_places)
    {
        memset(clause_places, 0, clause_places_cap * sizeof(uint32_t));
    }
    error_text_used = 0;

    // Other files (std, imported modules) give their functions to the program: each is emitted
    // in its own file's context, named m_u<file>_... Their types and module-level values are
    // the next step, and are reported where they are declared.
    for (uint32_t i = 1; i < cx.nunits; i++)
    {
        Unit *m = &cx.units[i];
        if (m->is_manifest || m->broken || m->provided || m->is_build) // (compile time only)
        {
            continue;
        }
        e->u = m;
        for (NodeId d = NODE(m, m->root)->a; d; d = NEXT(m, d))
        {
            const AstNode *n = NODE(m, d);
            int value = n->kind == AST_FIELD_DECL ||
                        (n->kind == AST_DEFINE && NODE(m, n->a)->kind != AST_FN_LIT && !ast_import_root(m, n->a));
            SymId vs = scope_find_token(m->scope, TOK(m, n->tok));
            uint64_t ev;
            if (value && sema_is_type_variable(vs))
            {
                continue; // `T: type`: a type the arguments give, no value
            }
            if (value && vs && sema_value_type(m, vs) == T_ERROR && sema_comptime_value(vs, &ev))
            {
                continue; // `division: error`: a number, written where it is used
            }
            if (value && vs && sema_value_type(m, vs) == T_INT_LIT)
            {
                continue; // `limit := 5`: an unsized constant, written where it is used (emit_unsized)
            }
            if (value)
            {
                unsupported(e, n->tok, "a module-level value in an imported file");
            }
        }
        e->u = u;
    }

    put(e, prelude);
    // print(e)'s names: made once, at the end, and called (inlined at every print it would be a
    // copy of the table per print)
    PUT(e, "#if defined(__GNUC__) || defined(__clang__)\n"
           "static __attribute__((unused, noinline, cold)) int m__error_text(uint64_t e, m_str *s);\n"
           "static __attribute__((unused, noinline, cold)) void m__write_error(uint64_t e);\n"
           "#else\n"
           "static int m__error_text(uint64_t e, m_str *s);\n"
           "static void m__write_error(uint64_t e);\n"
           "#endif\n");

    // 1. Types, of every file the program reaches: each struct is declared before any is
    //    defined, so they can refer to each other through pointers in any order, and each is
    //    defined after the structs it holds by value.
    for (SymId st = 1; st < cx.syms.size; st++)
    {
        if (c_struct(st))
        {
            PUT(e, "typedef struct ");
            out_struct_name(e, st);
            put_c(e, ' ');
            out_struct_name(e, st);
            PUT(e, ";\n");
        }
    }
    PUT(e, "\n");
    uint8_t *defined = calloc(cx.syms.size, 1);
    for (SymId st = 1; st < cx.syms.size; st++)
    {
        emit_struct_after_fields(e, st, defined);
    }
    free(defined);
    flush(e);
    types_end = e->mem_len; // a struct made later (`vec(u8)` in a body) goes here (late_structs)
    types_syms = (SymId)cx.syms.size;
    e->u = u;

    // 2. Module-level values.
    for (NodeId d = NODE(u, u->root)->a; d; d = NEXT(u, d))
    {
        const AstNode *n = NODE(u, d);
        const Token *name = TOK(u, n->tok);
        int is_const =
            n->kind == AST_DEFINE && NODE(u, n->a)->kind != AST_FN_LIT && !ast_import_root(u, n->a);
        if (n->kind != AST_FIELD_DECL && !is_const)
        {
            continue;
        }
        SymId s = scope_find_token(u->scope, name);
        NodeId init = n->kind == AST_FIELD_DECL ? n->b : n->a;
        TypeId type = s ? sema_value_type(u, s) : T_NONE;
        if (type == T_INT_LIT)
        {
            continue; // unsized: written as its value where it is used
        }
        if (type == T_VOID)
        {
            continue; // `a := show(1)`: the compiler ran it, there is no value to hold
        }
        if (s && sema_device_address(s)) // a device: a constant reference to its registers
        {
            char at[48];
            PUT(e, "static ");
            out_type(e, type, n->tok);
            PUT(e, " const g_");
            put_n(e, TSTART(name), name->len);
            PUT(e, " = (");
            out_type(e, type, n->tok);
            snprintf(at, sizeof(at), ")0x%llxull;\n", (unsigned long long)sema_device_address(s));
            put(e, at);
            continue;
        }

        // A struct is not `const` in C: methods take its address as `self` (Modal keeps it
        // immutable).
        put(e, (n->kind == AST_DEFINE || !(n->flags & AST_F_MUT)) && type_kind(type) != T_STRUCT ? "static const "
                                                                                              : "static ");
        out_type(e, type, n->tok);
        PUT(e, " g_");
        put_n(e, TSTART(name), name->len);
        uint64_t computed;
        const ComptimeAggregate *agg = init && s ? sema_comptime_aggregate(s) : NULL;
        if (agg)
        {
            PUT(e, " = ");
            emit_computed(e, agg, type, 0);
        }
        else if ((init || type == T_ERROR) && s && sema_comptime_value(s, &computed))
        {
            // computed by the compiler (docs/comptime.md): the number, in its type
            char num[48];
            PUT(e, " = (");
            out_type(e, type, n->tok);
            snprintf(num, sizeof(num), ")%lluull", (unsigned long long)computed);
            put(e, num);
        }
        else if (init)
        {
            PUT(e, " = ");
            emit_expr(e, init);
        }
        PUT(e, ";\n");
    }
    PUT(e, "\n");

    // 3. A prototype for every function, so the bodies that follow can call each other in
    //    any order. Signatures need only the declarations.
    for (SymId fn = 1; fn < cx.syms.size; fn++)
    {
        Unit *home = &cx.units[SYM(fn)->unit];
        if (SYM(fn)->kind != SYM_METHOD || home->is_manifest || home->broken || !module_reachable(fn))
        {
            continue; // (one the entry cannot reach is not written: no prototype without a body)
        }
        e->u = home;
        NodeId fd = SYM(fn)->decl ? (NODE(home, SYM(fn)->decl)->kind == AST_DEFINE ? NODE(home, SYM(fn)->decl)->a
                                                                               : SYM(fn)->decl)
                                  : 0;
        if (fd && NODE(home, fd)->kind == AST_FN_LIT && (NODE(home, fd)->flags & AST_F_ONELINE) &&
            !fn_ret_node(home, fd))
        {
            e->u = u;
            continue; // `max := (a, b: u8): ...`: its result is known once checked; it is written before its callers
        }
        if (emittable(e, fn, 1))
        {
            if (sema_fn_two(fn))
            {
                emit_res_type(e, sema_fn_ret(home, fn));
            }
            if (is_array_type(sema_fn_ret(home, fn)))
            {
                emit_arr_type(e, sema_fn_ret(home, fn));
            }
            piece_begin_fn(e, fn);
            emit_signature(e, fn);
            PUT(e, ";\n");
            piece_end(e);
        }
        e->u = u;
    }
    PUT(e, "\n");

    // Type descriptors (std's type), for typeof and *any: data that holds addresses.
    emit_descriptors(e);

    // 4. For each `put(self: out, b: u8)`: the adapter print and write call it through.
    for (SymId fn = 1; fn < cx.syms.size; fn++)
    {
        int len;
        const char *name = symbol_name(fn, &len);
        SymId owner = SYM(fn)->owner;
        int olen = 0;
        const char *oname = owner ? symbol_name(owner, &olen) : "";
        NodeId param = SYM(fn)->kind == SYM_METHOD ? sema_fn_params(u, fn) : 0;
        if (SYM(fn)->unit != u->id || SYM(fn)->kind != SYM_METHOD || len != 3 ||
            memcmp(name, "put", 3) != 0 || olen != 3 || memcmp(oname, "out", 3) != 0 || !param ||
            NEXT(u, param) || !emittable(e, fn, 1))
        {
            continue;
        }
        PUT(e, "static void ");
        out_sink_name(e, fn);
        PUT(e, "(void *o, uint8_t b) { ");
        out_fn_name(e, fn);
        PUT(e, "((m_out *)o, b); }\n");
    }
    PUT(e, "\n");
}

// A specialization made while checking: its prototype now, between two functions, so the
// function that calls it (written before it) can.
static void backend_c_declare(const BackendJob *job, SymId fn)
{
    (void)job;
    Emit *e = &emit_state;
    Unit *saved = e->u;
    e->u = &cx.units[SYM(fn)->unit];
    if (emittable(e, fn, 0))
    {
        if (sema_fn_two(fn))
        {
            emit_res_type(e, sema_fn_ret(e->u, fn));
        }
        if (is_array_type(sema_fn_ret(e->u, fn)))
        {
            emit_arr_type(e, sema_fn_ret(e->u, fn));
        }
        piece_begin_fn(e, fn);
        emit_signature(e, fn);
        PUT(e, ";\n");
        piece_end(e);
    }
    e->u = saved;
}

// Called once per function, right after it is checked, while its body is still in memory.
static void backend_c_function(const BackendJob *job, SymId fn)
{
    (void)job;
    Unit *caller = emit_state.u;
    emit_state.u = &cx.units[SYM(fn)->unit];
    if (emittable(&emit_state, fn, 0))
    {
        piece_begin_fn(&emit_state, fn);
        emit_function(&emit_state, fn);
        piece_end(&emit_state);
    }
    emit_state.u = caller;
}

static int backend_c_end(const BackendJob *job)
{
    Unit *u = job->entry;
    Emit *e = &emit_state;
    SymId entry = scope_find(u->scope, "main", 4);

    if (!entry || SYM(entry)->kind != SYM_METHOD || sema_fn_params(u, entry) ||
        SYM(entry)->next_overload)
    {
        diag_at(u, entry ? SYM(entry)->tok : 0, "error",
                "backend c: the program needs one `main()` without parameters to start from");
        e->errors++;
    }
    else if (sema_fn_ret(u, entry) == T_VOID)
    {
        PUT(e, "int main(void)\n{\n    ");
        out_fn_name(e, entry);
        PUT(e, "();\n    mrt_flush();\n    return 0;\n}\n");
    }
    else
    {
        PUT(e, "int main(void)\n{\n    int status = (int)");
        out_fn_name(e, entry);
        PUT(e, "();\n    mrt_flush();\n    return status;\n}\n");
    }

    if (error_text_used)
    {
        // The names of print(e): one switch for the program (the compiler makes it a table or a
        // search), with every error the program declares, known only now.
        uint32_t ne;
        const uint64_t *ids = sema_errors(&ne);
        PUT(e, "static int m__error_text(uint64_t e, m_str *s)\n{\n    switch (e)\n    {\n    case 0: *s = M_STR(\"nil\"); return 1;\n");
        for (uint32_t i = 0; i < ne; i++)
        {
            char name[80], line[64];
            sema_error_name(ids[i], name, sizeof(name));
            snprintf(line, sizeof(line), "    case %lluull: *s = M_STR(", (unsigned long long)ids[i]);
            put(e, line);
            put_c_bytes(e, (const uint8_t *)name, strlen(name));
            PUT(e, "); return 1;\n");
        }
        PUT(e, "    default: return 0;\n    }\n}\n");
        PUT(e, "static void m__write_error(uint64_t e)\n{\n    m_str s;\n    if (m__error_text(e, &s))\n    {\n"
               "        m_write_str(s);\n        return;\n    }\n    m_write_str(M_STR(\"error \"));\n"
               "    m_write_uint(e);\n}\n");
    }

    if (heap_used) // the `[n]T` locals' cleanup (R58)
    {
        PUT(e, "void m__heap_give(uint64_t (*p)[2])\n{\n    ");
        out_fn_name(e, sema_local_heap(1));
        PUT(e, "((*p)[0], (*p)[1]);\n}\n");
    }
    flush(e);
    late_structs(e);
    keep_reached(e);
    return e->errors;
}

void backend_c_init(Backend *b)
{
    b->summary = "portable C99 source, one file per program";
    b->extension = ".c";
    b->toolchain = "cc";
    b->begin = backend_c_begin;
    b->function = backend_c_function;
    b->declare = backend_c_declare;
    b->end = backend_c_end;
}
