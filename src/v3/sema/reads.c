// reads.c (v3): the list of what a job read, and the faces of what is in it (see reads.h).
#include "v3/sema/reads.h"

#include "v3/sema/flow.h"

#include <stdio.h>
#include <string.h>

typedef struct
{
    const Scope *in; // (NULL: a struct with nothing in it)
    const char *name;
    uint32_t len;
} NameAsked;

static void name_asked(Reads *r, const Scope *in, const char *name, uint32_t len);

#define LIST (&regions[REGION_EMIT]) // (a job of the lowering makes it: what the check keeps is frozen then)

struct Reads
{
    VEC(const Sym *) syms;
    VEC(NameAsked) names;
    VEC(TypeId) numbers;
    VEC(uint32_t) beyond; // the names nothing declares, asked further: 2 * the token, + 1 for a member
    VEC(const Sym *) places; // where each of these is written was read
    uint64_t answers;
    int place, errors;
    const Checked *check; // what a check read, not a job of the lowering (NULL)
};

static uint64_t mix(uint64_t h, uint64_t v)
{
    h = (h ^ v) * 0x9E3779B97F4A7C15ull;
    return h ^ h >> 29;
}

static uint64_t mix_text(uint64_t h, const char *s, size_t n)
{
    return mix(mix(h, n), sym_hash(s, n, h));
}

// ---- the list ----------------------------------------------------------------------------------

Reads *typed_reads_new(void)
{
    return REGION_ZNEW(LIST, Reads, 1);
}

// The declarations are known by their turn in the list, so what is said of them has no number of the
// program in it, and two that change places are another list.
void reads_sym(Reads *r, const Sym *s, int own)
{
    uint32_t i = 0;
    for (; s && i < r->syms.len && r->syms.data[i] != s; i++)
    {
    }
    if (s && i == r->syms.len)
    {
        VEC_PUSH(LIST, &r->syms, s);
    }
    r->answers = own ? mix(r->answers, s ? i + 1 : 0) : r->answers;
}

void reads_type(Reads *r, const Types *ts, TypeId t, int own)
{
    for (;; t = (TypeId)type_ref(ts, t))
    {
        TypeKind k = type_kind(ts, t);
        r->answers = own ? mix(r->answers, k) : r->answers;
        switch (k)
        {
        case T_STRUCT:
        case T_FUNC:
        case T_TYPE:
            reads_sym(r, type_symbol(ts, t), own);
            return;
        case T_ARRAY:
            r->answers = own ? mix(r->answers, type_len(ts, t)) : r->answers;
            break;
        case T_PTR:
        case T_SLICE:
        case T_DYN:
        case T_DYN_MUT:
            break;
        default:
            return;
        }
    }
}

void reads_answer(Reads *r, uint64_t v)
{
    r->answers = mix(r->answers, v);
}

void reads_name(Reads *r, const Mod *m, const Sym *st, const char *name, uint32_t len)
{
    name_asked(r, st ? st->members : m->r.scope, name, len);
}

void scope_told(Reads *r, const Scope *in, const char *name, uint32_t len, const Sym *found)
{
    if (found)
    {
        reads_sym(r, found, 0);
        return;
    }
    name_asked(r, in, name, len);
}

void reads_found(const Sym *s)
{
    if (scope_asked)
    {
        reads_sym(scope_asked, s, 0);
    }
}

void reads_beyond(uint32_t tok, int member)
{
    if (scope_asked)
    {
        VEC_PUSH(LIST, &scope_asked->beyond, 2 * tok + (uint32_t)member);
    }
}

void reads_own_place(void)
{
    if (scope_asked)
    {
        scope_asked->place = 1;
    }
}

void reads_place_of(const Sym *s)
{
    if (scope_asked)
    {
        VEC_PUSH(LIST, &scope_asked->places, s);
    }
}

static void name_asked(Reads *r, const Scope *in, const char *name, uint32_t len)
{
    for (uint32_t i = 0; i < r->names.len; i++)
    {
        const NameAsked *n = &r->names.data[i];
        if (n->in == in && n->len == len && !memcmp(n->name, name, len))
        {
            return;
        }
    }
    VEC_PUSH(LIST, &r->names, ((NameAsked){in, name, len}));
}

void reads_number(Reads *r, TypeId t)
{
    VEC_PUSH(LIST, &r->numbers, t);
}

void reads_errors(Reads *r)
{
    r->errors = 1;
}

void reads_place(Reads *r)
{
    r->place = 1;
}

// ---- the faces ---------------------------------------------------------------------------------

typedef struct
{
    const Node *leave; // (not read: a function's body, when its face is wanted)
    uint32_t from, to; // the tokens
    uint64_t shape;    // what a token does not say: `mut`, `error`, the kind of a node
} Extent;

static unsigned extent_visit(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    Extent *e = ctx;
    if (n == e->leave)
    {
        return ~0u;
    }
    e->from = n->tok < e->from ? n->tok : e->from;
    e->to = n->tok > e->to ? n->tok : e->to;
    e->shape = mix(e->shape, (uint64_t)n->kind << 32 | (uint64_t)n->flags << 16 | n->aux);
    return 0;
}

static uint64_t mix_source(uint64_t h, const Mod *m, const Node *n, const Node *leave)
{
    Extent e = {leave, UINT32_MAX, 0, 0};
    ast_walk(n, extent_visit, &e);
    const Token *a = &m->unit.toks[e.from], *b = &m->unit.toks[e.to];
    return mix_text(mix(h, e.shape), m->unit.src + a->start, b->start + b->len - a->start);
}

static const Node *body_of_fn(const Sym *fn)
{
    const Node *n = fn_node(fn);
    return n->kid[1] ? n->kid[1]->Sig.body : NULL;
}

static uint64_t mix_type(Ck *c, uint64_t h, TypeId t);

// While the key of a check is made: its list, which grows. A check may look at a value down to the last
// struct in it (does it own memory? does it hold a view?), so each struct that a face speaks of is read
// too. And what is found of the body that is checked is what the check gives, so its own face has none.
static Reads *whole;
static int grows; // (not while what the check gave is read: that would hide a thing it read and nobody noted)

static int is_own(const Sym *s)
{
    const Checked *k = whole ? whole->check : NULL;
    return k && s->unit == k->unit && s->tok >= k->from && s->tok <= k->to;
}

// Whose it is, in no number: the file, the struct it is in, its name, and what it was made for.
static uint64_t mix_name(Ck *c, uint64_t h, const Sym *s)
{
    const Mod *m = mod_at(c->ms, s->unit);
    h = mix_text(mix(h, s->kind), m->unit.path, strlen(m->unit.path));
    h = s->owner ? mix_text(h, s->owner->name, s->owner->len) : h;
    h = mix_text(h, s->name, s->len);
    if (grows && s->kind == SYM_STRUCT)
    {
        reads_sym(whole, s, 0);
    }
    if (grows && s->owner)
    {
        reads_sym(whole, s->owner, 0);
    }
    if (is_own(s)) // (a literal has no name but where it is)
    {
        h = mix(h, ck_tok(m, s->tok)->start - ck_tok(m, whole->check->from)->start);
    }
    if (s->made)
    {
        char text[256];
        h = mix_text(h, text, strlen(type_str(&c->ts, type_sym(&c->ts, T_STRUCT, (Sym *)s), text, sizeof(text))));
    }
    return h;
}

static uint64_t mix_type(Ck *c, uint64_t h, TypeId t)
{
    for (;; t = (TypeId)type_ref(&c->ts, t))
    {
        TypeKind k = type_kind(&c->ts, t);
        h = mix(h, k);
        if (k == T_STRUCT || k == T_FUNC || k == T_TYPE)
        {
            const Sym *s = type_symbol(&c->ts, t);
            return s ? mix_name(c, h, s) : h;
        }
        if (k == T_ARRAY)
        {
            h = mix(h, type_len(&c->ts, t));
        }
        else if (k != T_PTR && k != T_SLICE && k != T_DYN && k != T_DYN_MUT)
        {
            return h;
        }
    }
}

typedef struct
{
    Ck *c;
    const Mod *m;
    const Node *leave;
    uint64_t h;
} Meanings;

static unsigned meaning_visit(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    Meanings *v = ctx;
    if (n == v->leave)
    {
        return ~0u;
    }
    if (n->kind == AST_TypeName || n->kind == AST_Ident)
    {
        const Token *t = ck_tok(v->m, n->tok);
        Sym *s = resolve_target(v->c, scope_find(v->m->r.scope, v->m->unit.src + t->start, t->len));
        v->h = s ? mix_name(v->c, v->h, s) : mix(v->h, 0);
        if (s)
        {
            reads_sym(whole, s, 0);
        }
    }
    return 0;
}

// What the names of a declaration stand for, when it has no types of its own to say it: a function made
// once per type, a function that gives a type. The text is the same with `T` declared or not.
static uint64_t mix_meanings(Ck *c, uint64_t h, const Mod *m, const Node *n, const Node *leave)
{
    Meanings v = {c, m, leave, h};
    ast_walk(n, meaning_visit, &v);
    return v.h;
}

typedef struct
{
    const Mod *m;
    uint32_t tok;
    int found;
} WriteScan;

static const Node *root_of(const Node *n)
{
    while (n && (n->kind == AST_Selector || n->kind == AST_Index || n->kind == AST_ParenGroup))
    {
        n = n->kid[0];
    }
    return n;
}

static unsigned write_visit(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    WriteScan *a = ctx;
    const Node *root = NULL;
    if (n->kind == AST_Assign)
    {
        root = root_of(n->Assign.target);
    }
    else if (n->kind == AST_Call && n->Call.callee->kind == AST_Selector) // `h.add(1)`
    {
        root = root_of(n->Call.callee->Selector.target);
    }
    else if (n->kind == AST_UnaryOp) // `&h`: a reference to it
    {
        root = root_of(n->UnaryOp.operand);
    }
    if (root && root->kind == AST_Ident)
    {
        const Token *x = ck_tok(a->m, root->tok), *y = ck_tok(a->m, a->tok);
        a->found |= x->len == y->len && !memcmp(a->m->unit.src + x->start, a->m->unit.src + y->start, x->len);
    }
    return 0;
}

int fn_writes_param(Ck *c, const Sym *fn, uint32_t tok)
{
    const Node *body = body_of_fn(fn);
    WriteScan a = {mod_at(c->ms, fn->unit), tok, 0};
    if (body)
    {
        ast_walk(body, write_visit, &a);
    }
    return a.found;
}

// How a function is called, and what the one that calls it is told of its body: what it gives when
// that is not written, whether it comes back, the parameters it writes, what it takes unsaid.
static uint64_t mix_fn(Ck *c, uint64_t h, Sym *fn)
{
    const Mod *m = mod_at(c->ms, fn->unit);
    const Node *body = body_of_fn(fn);
    int own = is_own(fn);
    h = own ? h : mix_source(h, m, fn_node(fn), fn_is_literal(fn) ? NULL : body); // (a literal has no name but its text)
    if (!spec_of(c, fn) && fn_is_generic(c, fn))
    {
        // (what it is once made for a type is the face of that one)
        return whole && !own ? mix_meanings(c, h, m, fn_node(fn), body) : h;
    }
    h = whole ? h : mix(h, fx_returns(c, fn)); // (a check asks nothing of the calls: it is all noted, and answered after)
    h = own && !(fn_node(fn)->kid[1] && fn_node(fn)->kid[1]->Sig.ret) ? h : mix_type(c, h, fn_ret_type(c, fn));
    const Spec *sp = spec_of(c, fn);
    uint32_t spec_was = c->spec_id;
    const Spec *binding_was = c->binding;
    c->spec_id = fn_is_literal(fn) ? fn->home_spec : fn->spec;
    c->binding = c->spec_id ? spec_by_id(c, c->spec_id) : NULL;
    for (const Node *p = fn_params(c, fn); p; p = p->next)
    {
        int is_type = sp && spec_type_param(sp, p);
        h = mix_type(c, mix(h, is_type), is_type ? bound_type(c, m, p->tok) : sym_param_type(c, fn, p));
        h = whole ? h : mix(h, fn_writes_param(c, fn, p->tok));
    }
    const NodeInfo *gives = body && !own && fn_is_literal(fn) ? ck_info(c, body, 0) : NULL;
    h = gives ? mix_type(c, h, gives->type) : h;
    c->spec_id = spec_was, c->binding = binding_was;
    for (uint32_t i = 0; sp && i < spec_nfunctions(sp); i++)
    {
        h = mix_fn(c, h, spec_function(sp, i));
    }
    for (uint32_t at = fn->flags & SYM_F_CAPTURES && !own ? c->capture_of.data[fn->id - LITERAL_ID] : 0; at;
         at = c->captures.data[at - 1].next)
    {
        const Token *t = ck_tok(m, c->captures.data[at - 1].tok);
        h = mix_type(c, mix_text(h, m->unit.src + t->start, t->len), c->captures.data[at - 1].type);
    }
    return h;
}

static uint64_t mix_struct(Ck *c, uint64_t h, Sym *st)
{
    const Mod *m = mod_at(c->ms, st->unit);
    Layout l = layout_of(&c->lay, type_sym(&c->ts, T_STRUCT, st));
    h = mix(mix(h, l.size), l.align);
    uint32_t i = 0;
    for (const Node *f = st->decl ? st->decl->StructDecl.members : NULL; f; f = f->next)
    {
        if (f->kind != AST_FieldDecl)
        {
            continue; // (a method called is a function read)
        }
        h = mix_source(h, m, f, NULL);
        if (f->FieldDecl.type && f->FieldDecl.type->kind != AST_Side)
        {
            h = mix_type(c, h, member_type(c, st, f));
        }
        h = mix(h, st->flags & SYM_F_REGISTERS ? 0 : layout_offset(&c->lay, st, i));
        i++;
    }
    return h;
}

static uint64_t mix_value(Ck *c, uint64_t h, Sym *s)
{
    Mod *m = mod_at(c->ms, s->unit);
    h = mix_source(h, m, s->decl, NULL);
    TypeId t = symbol_type(c, s);
    h = mix_type(c, h, t);
    if (t == T_ERROR)
    {
        h = mix(h, error_id(c, s));
    }
    TypedConst k;
    if (ct_find(c, s, &k))
    {
        h = mix(h, (uint64_t)k.number);
        h = k.bytes ? mix_text(h, (const char *)k.bytes, k.size) : h;
        for (uint32_t i = 0; k.bytes && i < k.ntexts; i++)
        {
            h = mix_text(mix(h, k.texts[i].off), (const char *)k.texts[i].text, k.texts[i].len);
        }
    }
    const Node *init = s->decl->kind == AST_FieldDecl ? s->decl->FieldDecl.init
                       : s->decl->kind == AST_Define  ? s->decl->Define.value
                                                      : NULL;
    Exact e;
    if (init && t == T_INT_LIT && exact_value(c, m, init, &e)) // (a number that names another)
    {
        h = mix(mix(h, (uint64_t)e), (uint64_t)(e >> 64));
    }
    return h;
}

static uint64_t face(Ck *c, Sym *s)
{
    uint64_t h = mix(mix_name(c, 1, s), whole ? s->flags : s->flags & ~SYM_F_PUBLIC); // (a check says who may use it)
    h = is_own(s) ? mix_name(c, 1, s) : h;
    switch (s->kind)
    {
    case SYM_METHOD:
        // (the ones of the same name after it: the next clause, the overload a call may mean)
        for (; s; s = s->next_overload)
        {
            h = s->kind == SYM_METHOD ? mix_fn(c, h, s) : h;
        }
        return h;
    case SYM_STRUCT:
        return mix_struct(c, h, s);
    case SYM_CONST:
    case SYM_FIELD:
        return s->owner || !s->decl ? h : mix_value(c, h, s);
    default:
        h = s->decl ? mix_source(h, mod_at(c->ms, s->unit), s->decl, NULL) : h;
        return whole && s->kind == SYM_TYPEFN ? mix_meanings(c, h, mod_at(c->ms, s->unit), s->decl, NULL) : h;
    }
}

static uint64_t mix_place(uint64_t h, const Mod *m, uint32_t tok)
{
    uint32_t line, col;
    diag_position(m->file, ck_tok(m, tok)->start, &line, &col);
    return mix(mix(h, line), col);
}

// What was read, after h: the key of what did the reading.
static uint64_t mix_read(Ck *c, uint64_t h, const Reads *r)
{
    for (uint32_t i = 0; i < r->syms.len; i++)
    {
        h = mix(h, face(c, (Sym *)r->syms.data[i]));
    }
    for (uint32_t i = 0; i < r->names.len; i++)
    {
        const NameAsked *n = &r->names.data[i];
        h = mix(mix_text(h, n->name, n->len), n->in && scope_find(n->in, n->name, n->len) != NULL);
    }
    for (uint32_t i = 0; i < r->numbers.len; i++)
    {
        h = mix(h, r->numbers.data[i]);
    }
    for (uint32_t u = 0; r->errors && u < c->ms->mods.len; u++)
    {
        const Resolver *in = &mod_at(c->ms, u)->r;
        for (uint32_t i = 0; i < in->syms.len; i++)
        {
            Sym *s = in->syms.data[i];
            if (s->kind == SYM_CONST && !s->owner && symbol_type(c, s) == T_ERROR)
            {
                h = mix(mix_text(h, s->name, s->len), error_id(c, s));
            }
        }
    }
    for (uint32_t i = 0; i < r->beyond.len; i++)
    {
        uint32_t tok = r->beyond.data[i] / 2;
        const Sym *s = r->beyond.data[i] % 2 ? member_named(c, tok) : NULL;
        h = s ? mix_text(h, s->owner->name, s->owner->len) : mix(h, r->beyond.data[i] % 2 ? 0 : (uint64_t)wildcard_provides(c, tok));
    }
    for (uint32_t i = 0; i < r->places.len; i++)
    {
        h = mix_place(h, mod_at(c->ms, r->places.data[i]->unit), r->places.data[i]->tok);
    }
    return h;
}

ReadsKey reads_key(Ck *c, const Reads *r, Sym *fn)
{
    const Mod *m = mod_at(c->ms, fn->unit);
    uint64_t h = mix_read(c, mix_source(face(c, fn), m, fn_node(fn), NULL), r);
    return (ReadsKey){r->place ? mix_place(h, m, fn_node(fn)->tok) : h, r->answers};
}

// ---- the check of a body -----------------------------------------------------------------------
//
// MODAL3_CHECKS=FILE: of each body, a hash of what its check gave (what is known of its nodes and what
// was said of it), the key of what it read, and its name. (keys_diff.py --check is the judge.)

static _Thread_local Checked *checking;

Checked *checked_start(Ck *c, const Mod *m, const Node *decl, uint32_t spec)
{
    Checked *k = REGION_ZNEW(LIST, Checked, 1);
    Extent e = {NULL, UINT32_MAX, 0, 0};
    ast_walk(decl, extent_visit, &e);
    k->decl = decl, k->spec = spec, k->unit = m->id, k->from = e.from, k->to = e.to;
    k->key = mix(mix_source(1, m, decl, NULL), (uint64_t)c->implicit_self); // (as it is written: the check may note things in it)
    k->reads = typed_reads_new();
    k->reads->check = k;
    k->out = checking; // (a function made for a type may be checked in the middle of the one that calls it)
    checking = k;
    scope_asked = k->reads;
    return k;
}

void checked_end(void)
{
    checking = checking ? checking->out : NULL;
    scope_asked = checking ? checking->reads : NULL;
}

void checked_said(const Ck *c, DiagCode code, uint32_t tok, const char *const *args)
{
    Checked *k = checking;
    if (!k)
    {
        return;
    }
    const Mod *home = mod_at(c->ms, k->unit);
    k->said = mix(mix(k->said, code), ck_tok(c->m, tok)->start - (c->m == home ? ck_tok(home, k->from)->start : 0));
    if (c->m != home) // (it is shown at the call that had it made: that place was read)
    {
        k->said = mix_text(k->said, c->m->unit.path, strlen(c->m->unit.path));
        k->key = mix(k->key, ck_tok(c->m, tok)->start);
    }
    for (uint32_t i = 0; i < 4; i++)
    {
        k->said = args[i] ? mix_text(k->said, args[i], strlen(args[i])) : mix(k->said, 0);
    }
}

typedef struct
{
    Ck *c;
    const Checked *k;
    uint64_t h;
    uint32_t nth;
} Given;

static unsigned given_visit(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    Given *g = ctx;
    uint32_t turn;
    if (n != g->k->decl && unwritten_fn(g->c, n, &turn))
    {
        return ~0u; // (a body by itself)
    }
    g->nth++;
    const NodeInfo *i = ck_info(g->c, n, 0);
    if (!i)
    {
        return 0;
    }
    uint64_t h = mix(mix_type(g->c, mix(g->h, g->nth), i->type), (uint64_t)i->value);
    h = mix(mix(mix(h, i->known), (uint64_t)i->side), (uint64_t)i->open);
    h = i->ref ? mix_name(g->c, h, i->ref) : mix(h, 0);
    g->h = i->body ? mix_name(g->c, h, i->body) : mix(h, i->made != NULL);
    if (i->made && i->made != n)
    {
        ast_walk(i->made, given_visit, g);
    }
    return 0;
}

void checked_write(Ck *c, Checked *const *list, uint32_t n, const char *file)
{
    FILE *out = fopen(file, "w");
    c->quiet++;
    for (uint32_t i = 0; out && i < n; i++)
    {
        const Checked *k = list[i];
        Mod *m = mod_at(c->ms, k->unit);
        begin_unit(c, m);
        uint32_t spec_was = c->spec_id;
        const Spec *binding_was = c->binding;
        c->spec_id = k->spec;
        c->binding = k->spec ? spec_by_id(c, k->spec) : NULL;
        Given g = {c, k, k->said, 0};
        whole = k->reads;
        ast_walk(k->decl, given_visit, &g);
        grows = 1;
        const Sym *fn = k->spec ? spec_sym(c, k->spec - 1) : NULL;
        uint64_t key = mix_read(c, fn ? mix_fn(c, k->key, (Sym *)fn) : k->key, k->reads);
        key = k->reads->place ? mix_place(key, m, k->from) : key;
        whole = NULL, grows = 0;
        c->spec_id = spec_was, c->binding = binding_was;
        const Token *t = ck_tok(m, k->decl->tok);
        fprintf(out, "%016llx %016llx %016llx %s %.*s%s\n", (unsigned long long)g.h, (unsigned long long)key, 0ull,
                m->unit.path, (int)t->len, m->unit.src + t->start, k->said ? " said" : "");
    }
    c->quiet--;
    if (out)
    {
        fclose(out);
    }
}
