// typed.c (v3): the read-only face of the check (see typed.h), over check_int.h's tables.
#include "v3/sema/typed.h"

#include "v3/sema/check_int.h"
#include "v3/sema/reads.h"

#include <stdio.h>
#include <stdlib.h>

struct Typed
{
    Ck *c;
    Reads *reads; // what is given out is noted here (NULL: nobody asked)
};

void typed_reads(Typed *t, Reads *r)
{
    t->reads = r;
}

ReadsKey typed_reads_key(const Typed *t, const Reads *r, Sym *fn)
{
    return reads_key(t->c, r, fn);
}

// What the door gives goes through one of these. What is said of the nodes of the job's own text
// (own_*, told) is an answer of the check; what is said of another declaration is in the face of that
// one, and only which one it is has to be noted.
static Sym *sym_given(const Typed *t, Sym *s)
{
    if (t->reads)
    {
        reads_sym(t->reads, s, 0);
    }
    return s;
}

static TypeId type_given(const Typed *t, TypeId type)
{
    if (t->reads)
    {
        reads_type(t->reads, &t->c->ts, type, 0);
    }
    return type;
}

static Sym *own_sym(const Typed *t, Sym *s)
{
    if (t->reads)
    {
        reads_sym(t->reads, s, 1);
    }
    return s;
}

static TypeId own_type(const Typed *t, TypeId type)
{
    if (t->reads)
    {
        reads_type(t->reads, &t->c->ts, type, 1);
    }
    return type;
}

static uint64_t told(const Typed *t, uint64_t v)
{
    if (t->reads)
    {
        reads_answer(t->reads, v);
    }
    return v;
}

Typed *typed_open(Ck *c)
{
    Typed *t = c ? REGION_NEW(CHECK, Typed, 1) : NULL;
    if (t)
    {
        t->c = c;
        t->reads = NULL;
    }
    return t;
}

Typed *typed_fork(const Typed *t)
{
    Typed *f = REGION_NEW(CHECK, Typed, 1);
    f->reads = NULL;
    f->c = REGION_NEW(CHECK, Ck, 1);
    *f->c = *t->c;
    types_fork(&f->c->ts);
    f->c->lay.ts = &f->c->ts;
    f->c->lay.ctx = f->c;
    f->c->ms = REGION_NEW(CHECK, ModuleSet, 1);
    *f->c->ms = *t->c->ms;
    f->c->ms->frozen = 1;
    return f;
}

void typed_freeze(int on)
{
    if (getenv("TEAR_FREEZE"))
    {
        node_chunk_at = node_chunk_end = NULL; // (a node made from here on is not among the frozen)
        region_freeze(&regions[REGION_SOURCE], on);
        region_freeze(&regions[REGION_PARSE], on);
        region_freeze(&regions[REGION_CHECK], on);
        region_freeze(&regions[REGION_INFO], on);
    }
}

const Types *typed_types(const Typed *t)
{
    return &t->c->ts;
}

const ModuleSet *typed_set(const Typed *t)
{
    return t->c->ms;
}

const Mod *typed_mod(const Typed *t, uint32_t unit)
{
    return mod_at(t->c->ms, unit);
}

TypeId typed_type(const Typed *t, const Node *n)
{
    const NodeInfo *i = ck_info(t->c, n, 0);
    return own_type(t, i ? i->type : T_NONE);
}

int typed_rollback(const Typed *t, const Node *define)
{
    const NodeInfo *i = ck_info(t->c, define, 0);
    return (int)told(t, i && i->rollback == 1);
}

Sym *typed_ref(const Typed *t, const Node *n)
{
    const NodeInfo *i = ck_info(t->c, n, 0);
    return own_sym(t, i ? i->ref : NULL);
}

const Node *typed_made(const Typed *t, const Node *n)
{
    const NodeInfo *i = ck_info(t->c, n, 0);
    return told(t, i && i->made) ? i->made : n;
}

int typed_known(const Typed *t, const Node *n, int64_t *value)
{
    const NodeInfo *i = ck_info(t->c, n, 0);
    if (i && i->known)
    {
        *value = i->value;
        told(t, (uint64_t)i->value);
    }
    return (int)told(t, i && i->known);
}

// A name looked up by its text: what is not there is an answer too, which a declaration elsewhere
// may change.
static Sym *found(const Typed *t, const Mod *m, const Sym *st, const char *name, uint32_t len)
{
    if (t->reads)
    {
        reads_name(t->reads, m, st, name, len);
    }
    return sym_given(t, scope_find(st ? st->members : m->r.scope, name, len));
}

Sym *typed_declared(const Typed *t, const Mod *m, const char *name, uint32_t len)
{
    return found(t, m, NULL, name, len);
}

Sym *typed_member(const Typed *t, const Sym *st, const char *name, uint32_t len)
{
    return found(t, NULL, st, name, len);
}

int typed_fn_writes(const Typed *t, const Sym *fn, uint32_t tok)
{
    return fn_writes_param(t->c, fn, tok);
}

void typed_position(const Typed *t, const Mod *m, uint32_t off, uint32_t *line, uint32_t *col)
{
    if (t->reads)
    {
        reads_place(t->reads);
    }
    diag_position(m->file, off, line, col);
}

const Node *typed_fn_node(const Sym *fn)
{
    return fn_node(fn);
}

Node *typed_fn_params(const Typed *t, const Sym *fn)
{
    return fn_params(t->c, fn);
}

int typed_capture(const Typed *t, const Sym *lit, uint32_t index, uint32_t *tok, TypeId *type)
{
    uint32_t at = t->c->capture_of.data[lit->id - LITERAL_ID];
    for (; at && index; index--)
    {
        at = t->c->captures.data[at - 1].next;
    }
    if (!at)
    {
        return 0;
    }
    *tok = t->c->captures.data[at - 1].tok;
    *type = type_given(t, t->c->captures.data[at - 1].type);
    return 1;
}

static int hidden_at(const Typed *t, const Sym *fn, uint32_t *index, TypedHidden *out)
{
    if (fn->flags & SYM_F_CAPTURES)
    {
        uint32_t k = 0;
        for (; typed_capture(t, fn, k, &out->tok, &out->type); k++)
        {
            if (k == *index)
            {
                out->lit = fn;
                return 1;
            }
        }
        *index -= k;
    }
    const Spec *sp = spec_of(t->c, fn);
    for (uint32_t i = 0; sp && i < spec_nfunctions(sp); i++)
    {
        if (hidden_at(t, spec_function(sp, i), index, out))
        {
            return 1;
        }
    }
    return 0;
}

int typed_hidden(const Typed *t, const Sym *fn, uint32_t index, TypedHidden *out)
{
    int found = hidden_at(t, fn, &index, out);
    sym_given(t, found ? (Sym *)out->lit : NULL);
    return found;
}

Sym *typed_param_function(const Typed *t, const Sym *fn, const Node *param)
{
    const Spec *sp = spec_of(t->c, fn);
    return sym_given(t, sp ? spec_function_param(sp, mod_at(t->c->ms, fn->unit), param) : NULL);
}

int typed_fn_is_generic(const Typed *t, Sym *fn)
{
    return !spec_of(t->c, fn) && fn_is_generic(t->c, fn);
}

TypedMark typed_mark(const Typed *t)
{
    return (TypedMark){t->c->spec_id, t->c->binding, t->c->in_body};
}

TypedMark typed_enter(const Typed *t, const Sym *fn)
{
    TypedMark m = typed_mark(t);
    // (a literal's facts are those of the specialization it is written in)
    uint32_t id = fn_is_literal(fn) ? fn->home_spec : fn->spec;
    t->c->spec_id = id;
    t->c->binding = id ? spec_by_id(t->c, id) : NULL;
    t->c->in_body = 1; // (`[xs.len]U out`: the length it was made for)
    return m;
}

void typed_leave(const Typed *t, TypedMark mark)
{
    t->c->spec_id = mark.spec_id;
    t->c->binding = mark.binding;
    t->c->in_body = mark.in_body;
}

TypeId typed_bound(const Typed *t, const Mod *home, uint32_t tok)
{
    return own_type(t, bound_type(t->c, home, tok));
}

int typed_param_is_type(const Typed *t, const Sym *fn, const Node *param)
{
    const Spec *sp = spec_of(t->c, fn);
    return sp && spec_type_param(sp, param);
}

TypeId typed_ret_type(const Typed *t, Sym *fn)
{
    return type_given(t, fn_ret_type(t->c, fn));
}

int typed_fn_fails(Sym *fn)
{
    return fn_fails(fn);
}

int typed_fn_nil(Sym *fn)
{
    return fn_nil(fn);
}

uint64_t typed_fork_message(const Typed *t)
{
    return told(t, ct_fork_message(t->c));
}

int typed_fn_returns(const Typed *t, const Sym *fn)
{
    return fx_returns(t->c, fn);
}

uint64_t typed_error_id(const Typed *t, const Sym *s)
{
    return error_id(t->c, s);
}

Sym *typed_next_error(const Typed *t, TypedErrors *at)
{
    if (t->reads)
    {
        reads_errors(t->reads);
    }
    for (const ModuleSet *ms = t->c->ms; at->unit < ms->mods.len; at->unit++, at->sym = 0)
    {
        const Resolver *r = &mod_at(ms, at->unit)->r;
        while (at->sym < r->syms.len)
        {
            Sym *s = r->syms.data[at->sym++];
            if (s->kind == SYM_CONST && !s->owner && symbol_type(t->c, s) == T_ERROR)
            {
                return s; // (all of them are read: none is noted by itself)
            }
        }
    }
    return NULL;
}

int64_t typed_type_number(const Typed *t, TypeId type)
{
    if (t->reads)
    {
        reads_number(t->reads, type);
    }
    return type;
}

// A name that stands for a type in an arm's pattern (`u64`, `text`, a struct); its type, or 0.
int typed_named_type(const Typed *t, const Mod *home, const Node *n, TypeId *type)
{
    Mod *saved = t->c->m;
    t->c->m = (Mod *)home;
    int r = is_named_type(t->c, n, type);
    t->c->m = saved;
    own_type(t, r ? *type : T_NONE);
    return r;
}

TypeId typed_param_type(const Typed *t, Sym *fn, const Node *param)
{
    return type_given(t, sym_param_type(t->c, fn, param));
}

TypeId typed_value_type(const Typed *t, Sym *s)
{
    return type_given(t, symbol_type(t->c, s));
}

TypeId typed_resolve(const Typed *t, const Mod *home, const Node *type_node, Sym *owner)
{
    return own_type(t, resolve_type(t->c, (Mod *)home, type_node, owner, 0));
}

Sym *typed_target(const Typed *t, Sym *s)
{
    return sym_given(t, resolve_target(t->c, s));
}

Sym *typed_struct_of(const Typed *t, TypeId type)
{
    return sym_given(t, struct_of(t->c, type));
}

TypeId typed_struct_type(const Typed *t, Sym *st)
{
    return type_given(t, type_sym(&t->c->ts, T_STRUCT, st));
}

// `print := import("std").io.print`: a binding whose value is `import("std").<module>.<member>`.
int typed_is_std(const Typed *t, Sym *s, const char *module, const char *member)
{
    if (!s || s->kind != SYM_IMPORT || s->decl->kind != AST_Define)
    {
        return 0;
    }
    const Mod *home = mod_at(t->c->ms, s->unit);
    const Node *v = s->decl->Define.value;
    if (!v || v->kind != AST_Selector || !ck_tok_is(home, v->tok, member))
    {
        return 0;
    }
    v = v->Selector.target;
    if (v->kind != AST_Selector || !ck_tok_is(home, v->tok, module))
    {
        return 0;
    }
    v = v->Selector.target;
    return v->kind == AST_Import &&
           (ck_tok_is(home, v->tok, "std") || ck_tok_is(home, v->tok, "\"std\""));
}

uint32_t typed_size(const Typed *t, TypeId type)
{
    return layout_of(&t->c->lay, type).size;
}

uint32_t typed_align(const Typed *t, TypeId type)
{
    return layout_of(&t->c->lay, type).align;
}

uint32_t typed_nfields(const Typed *t, Sym *st)
{
    (void)t;
    uint32_t n = 0;
    for (const Node *m = st->decl->StructDecl.members; m; m = m->next)
    {
        n += m->kind == AST_FieldDecl;
    }
    return n;
}

TypeId typed_field_type(const Typed *t, Sym *st, uint32_t index)
{
    uint32_t i = 0;
    for (const Node *m = st->decl->StructDecl.members; m; m = m->next)
    {
        if (m->kind == AST_FieldDecl && i++ == index)
        {
            return type_given(t, member_type(t->c, st, m));
        }
    }
    return T_NONE;
}

int typed_field_index(const Typed *t, Sym *st, const Sym *field)
{
    (void)t;
    int i = 0;
    for (const Node *m = st->decl->StructDecl.members; m; m = m->next)
    {
        if (m->kind == AST_FieldDecl)
        {
            if (m == field->decl)
            {
                return i;
            }
            i++;
        }
    }
    return -1;
}

uint32_t typed_field_offset(const Typed *t, Sym *st, uint32_t index)
{
    if (st->flags &
        SYM_F_REGISTERS) // a register block: each field says where it is (`u8 dr @ 0x18`)
    {
        uint32_t i = 0;
        for (const Node *m = st->decl->StructDecl.members; m; m = m->next)
        {
            if (m->kind == AST_FieldDecl && i++ == index)
            {
                int64_t at;
                int above;
                if ((m->flags & AST_F_PLACED) &&
                    typed_exact(t, mod_at(t->c->ms, st->unit), m->FieldDecl.init, &at, &above) &&
                    at >= 0 && at <= UINT32_MAX)
                {
                    return (uint32_t)at;
                }
                return UINT32_MAX;
            }
        }
        return UINT32_MAX;
    }
    return layout_offset(&t->c->lay, st, index);
}

int typed_const(const Typed *t, const Sym *s, TypedConst *out)
{
    return ct_find(t->c, s, out);
}

int typed_exact(const Typed *t, const Mod *home, const Node *n, int64_t *value, int *above_i64)
{
    Exact e;
    if (!exact_value(t->c, (Mod *)home, n, &e) || e < -(Exact)0x8000000000000000ull ||
        e > (Exact)UINT64_MAX)
    {
        return (int)told(t, 0);
    }
    *value = (int64_t)told(t, (uint64_t)e);
    if (above_i64)
    {
        *above_i64 = e > (Exact)INT64_MAX;
    }
    return 1;
}

const char *typed_text(const Typed *t, const Mod *m, uint32_t tok, uint32_t *len)
{
    (void)t;
    const Token *k = ck_tok(m, tok);
    *len = k->len;
    return m->unit.src + k->start;
}

int typed_tok_is(const Typed *t, const Mod *m, uint32_t tok, const char *word)
{
    (void)t;
    return ck_tok_is(m, tok, word);
}

int typed_pattern(const Typed *t, const Mod *home, const Node *pat, TypeId type, TypedPattern *out)
{
    Ck *c = t->c;
    Mod *saved = c->m;
    c->m = (Mod *)home;
    CkPattern p;
    int ok = arm_pattern(c, pat, type, &p);
    c->m = saved;
    if (ok)
    {
        out->kind = p.kind == PATTERN_VALUE   ? TP_VALUE
                    : p.kind == PATTERN_RANGE ? TP_RANGE
                                              : TP_TEXT;
        out->lo = p.lo;
        out->hi = p.hi;
        told(t, out->kind), told(t, out->lo), told(t, out->hi);
    }
    return (int)told(t, (uint64_t)ok);
}

Sym *typed_next_clause(const Typed *t, Sym *fn)
{
    Ck *c = t->c;
    if (spec_of(c, fn)) // the check makes none for the next clause: it is the generic, which the
    {                   // lowering refuses
        int patterns = 0; // (with none nothing goes on: what follows is another overload)
        for (const Node *p = fn_params(c, fn); p; p = p->next)
        {
            patterns |= (p->flags & AST_F_PATTERN) != 0;
        }
        for (Sym *s = patterns ? fn->next_overload : NULL; s; s = s->next_overload)
        {
            if (s->kind == SYM_METHOD && !fn_is_literal(s))
            {
                return sym_given(t, s);
            }
        }
        return NULL;
    }
    for (Sym *s = fn->next_overload; s; s = s->next_overload)
    {
        const Node *pa = fn_params(c, fn), *pb = fn_params(c, s);
        for (; pa && pb; pa = pa->next, pb = pb->next)
        {
            if (sym_param_type(c, fn, pa) != sym_param_type(c, s, pb))
            {
                break;
            }
        }
        if (s->kind == SYM_METHOD && !pa && !pb)
        {
            return sym_given(t, s);
        }
    }
    return NULL;
}

int typed_side(const Typed *t, const Node *n)
{
    const NodeInfo *i = ck_info(t->c, n, 0);
    return (int)told(t, i ? i->side : 0);
}

int typed_opened(const Typed *t, const Node *n)
{
    const NodeInfo *i = ck_info(t->c, n, 0);
    return (int)told(t, i ? i->open : 0);
}

int typed_is_union(const Typed *t, TypeId type)
{
    return union_type(t->c, type);
}

// The index among st's fields of the one for `side` (-1: the word); -1 if it has none (nil).
int typed_union_index(const Typed *t, Sym *st, int side)
{
    (void)t;
    int nil = union_nil(st), k = 0, idx = 0;
    for (const Node *m = st->decl->StructDecl.members; m; m = m->next)
    {
        int word = m->FieldDecl.type->kind == AST_Side;
        k += !word && k == nil;
        if (word ? side == -1 : side == k)
        {
            return idx;
        }
        k += !word;
        idx++;
    }
    return -1;
}

Sym *typed_body(const Typed *t, const Node *n)
{
    const NodeInfo *i = ck_info(t->c, n, 0);
    return own_sym(t, i ? i->body : NULL);
}

Sym *typed_body_field(const Typed *t, TypeId type)
{
    return sym_given(t, body_field(t->c, type));
}

size_t typed_fn_text(const Typed *t, Sym *fn, char *buf, size_t cap)
{
    if (typed_fn_is_generic(t, fn))
    {
        return 0;
    }
    char type[128];
    size_t n = (size_t)snprintf(buf, cap, "function %.*s%s%.*s(", fn->owner ? (int)fn->owner->len : 0,
                                fn->owner ? fn->owner->name : "", fn->owner ? "." : "", (int)fn->len, fn->name);
    const Node *params = typed_fn_params(t, fn);
    for (const Node *p = params; p && n < cap; p = p->next)
    {
        n += (size_t)snprintf(buf + n, cap - n, "%s%s", p == params ? "" : ", ",
                              type_str(&t->c->ts, typed_param_type(t, fn, p), type, sizeof(type)));
    }
    TypeId ret = typed_ret_type(t, fn);
    if (n < cap)
    {
        n += ret == T_VOID || ret == T_NIL ? (size_t)snprintf(buf + n, cap - n, ")")
                           : (size_t)snprintf(buf + n, cap - n, "): %s", type_str(&t->c->ts, ret, type, sizeof(type)));
    }
    return n < cap ? n : 0;
}
