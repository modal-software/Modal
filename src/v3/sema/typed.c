// typed.c (v3): the read-only face of the check (see typed.h), over check_int.h's tables.
#include "v3/sema/typed.h"

#include "v3/sema/check_int.h"

struct Typed
{
    Ck *c;
};

Ck *ck_result; // set by check_set: the checker of the last run

Typed *typed_open(ModuleSet *ms)
{
    (void)ms;
    if (!ck_result)
    {
        return NULL;
    }
    static Typed t;
    t.c = ck_result;
    return &t;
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
    return i ? i->type : T_NONE;
}

Sym *typed_ref(const Typed *t, const Node *n)
{
    const NodeInfo *i = ck_info(t->c, n, 0);
    return i ? i->ref : NULL;
}

int typed_known(const Typed *t, const Node *n, int64_t *value)
{
    const NodeInfo *i = ck_info(t->c, n, 0);
    if (i && i->known)
    {
        *value = i->value;
    }
    return i && i->known;
}

const Node *typed_fn_node(const Sym *fn)
{
    return fn_node(fn);
}

Node *typed_fn_params(const Typed *t, const Sym *fn)
{
    return fn_params(t->c, fn);
}

int typed_fn_is_generic(const Typed *t, Sym *fn)
{
    return fn_is_generic(t->c, fn);
}

TypeId typed_ret_type(const Typed *t, Sym *fn)
{
    return fn_ret_type(t->c, fn);
}

TypeId typed_param_type(const Typed *t, Sym *fn, const Node *param)
{
    return param_type(t->c, mod_at(t->c->ms, fn->unit), param, fn->owner, 0);
}

TypeId typed_value_type(const Typed *t, Sym *s)
{
    return symbol_type(t->c, s);
}

TypeId typed_resolve(const Typed *t, const Mod *home, const Node *type_node, Sym *owner)
{
    return resolve_type(t->c, (Mod *)home, type_node, owner, 0);
}

Sym *typed_target(const Typed *t, Sym *s)
{
    return resolve_target(t->c, s);
}

Sym *typed_struct_of(const Typed *t, TypeId type)
{
    return struct_of(t->c, type);
}

TypeId typed_struct_type(const Typed *t, Sym *st)
{
    return type_sym(&t->c->ts, T_STRUCT, st);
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
            return resolve_type(t->c, mod_at(t->c->ms, st->unit), m->FieldDecl.type, st, 0);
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
    return layout_offset(&t->c->lay, st, index);
}

int typed_exact(const Typed *t, const Mod *home, const Node *n, int64_t *value, int *above_i64)
{
    Exact e;
    if (!exact_value(t->c, (Mod *)home, n, &e) || e < -(Exact)0x8000000000000000ull ||
        e > (Exact)UINT64_MAX)
    {
        return 0;
    }
    *value = (int64_t)(uint64_t)e;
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
