// decls.c (v3): the types of declarations: a type as written, the type of a parameter, a field, a
// module-level value, a function's result; and when a value of one type goes where another is
// taken (fits). The port of v2's «types of declarations».
#include "v3/sema/check_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int is_self_tok(const Mod *m, uint32_t tok)
{
    return ck_tok_is(m, tok, "self");
}

// The built-in type a name spells, or T_NONE.
TypeId prim_type(const Mod *m, uint32_t tok)
{
    const Token *t = ck_tok(m, tok);
    const char *s = m->unit.src + t->start;
    switch (t->len)
    {
    case 2:
        return s[1] == '8' ? (s[0] == 'u' ? T_U8 : s[0] == 'i' ? T_I8 : T_NONE) : T_NONE;
    case 3:
        if (!memcmp(s, "int", 3))
        {
            return T_INT;
        }
        if (!memcmp(s, "nil", 3))
        {
            return T_VOID; // `nil f(...)`: no result (a type to write first, so it can be
                           // overloaded)
        }
        if (s[0] == 'u' || s[0] == 'i')
        {
            int u = s[0] == 'u';
            if (s[1] == '1' && s[2] == '6')
            {
                return u ? T_U16 : T_I16;
            }
            if (s[1] == '3' && s[2] == '2')
            {
                return u ? T_U32 : T_I32;
            }
            if (s[1] == '6' && s[2] == '4')
            {
                return u ? T_U64 : T_I64;
            }
        }
        return T_NONE;
    case 4:
        return memcmp(s, "bool", 4) == 0 ? T_BOOL : T_NONE;
    case 5:
        return memcmp(s, "error", 5) == 0 ? T_ERROR : T_NONE;
    default:
        return T_NONE;
    }
}

const Node *fn_node(const Sym *fn)
{
    return fn->decl->kind == AST_Define ? fn->decl->Define.value : fn->decl;
}

const char *fn_name(const Sym *s)
{
    static _Thread_local char buf[4][128];
    static _Thread_local unsigned k;
    char *b = buf[k++ & 3];
    snprintf(b, 128, "%.*s", (int)s->len, s->name);
    return b;
}

// `self` is not among a function's parameters for a call.
static Mod *home_of(Ck *c, const Sym *s)
{
    return mod_at(c->ms, s->unit);
}

Node *fn_params(Ck *c, const Sym *fn)
{
    Node *p = fn_node(fn)->kid[0];
    return p && is_self_tok(home_of(c, fn), p->tok) ? p->next : p;
}

Sym *resolve_target(Ck *c, Sym *s)
{
    return s && s->kind == SYM_IMPORT ? module_binding_target(c->ms, s) : s;
}

int is_alias(Ck *c, Sym *s)
{
    s = resolve_target(c, s);
    return s && s->kind == SYM_CONST && !s->owner && s->decl && s->decl->kind == AST_TypeAlias;
}

TypeId alias_type(Ck *c, Sym *s)
{
    if (!is_alias(c, s))
    {
        return T_NONE;
    }
    s = resolve_target(c, s);
    if (c->depth >= 32) // a name for itself: reported where it is declared
    {
        return T_NONE;
    }
    c->depth++;
    TypeId t = resolve_type(c, home_of(c, s), s->decl->TypeAlias.type, NULL, 0);
    c->depth--;
    return t;
}

static Sym *struct_find(const Sym *owner, const char *name, uint32_t len)
{
    for (; owner; owner = owner->owner)
    {
        Sym *s = owner->members ? scope_find(owner->members, name, len) : NULL;
        if (s)
        {
            return s;
        }
    }
    return NULL;
}

// The std `any` struct: a reference to one takes the type of what it points to along.
static int is_any(Ck *c, Sym *st)
{
    return st && st->kind == SYM_STRUCT && st->len == 3 && memcmp(st->name, "any", 3) == 0 &&
           home_of(c, st)->in_std;
}

int is_any_ref(Ck *c, TypeId t)
{
    return type_kind(&c->ts, t) == T_PTR && type_kind(&c->ts, type_ref(&c->ts, t)) == T_STRUCT &&
           is_any(c, type_symbol(&c->ts, type_ref(&c->ts, t)));
}

TypeId resolve_type(Ck *c, Mod *home, const Node *tn, Sym *owner, int loud)
{
    if (!tn)
    {
        return T_VOID;
    }
    loud = loud && home == c->m;
    Types *ts = &c->ts;
    TypeId each;
    if (owner && owner->each && each_field_type(c, owner, tn, &each))
    {
        return each;
    }
    switch (tn->kind)
    {
    case AST_TypeSlice:
    {
        TypeId elem = resolve_type(c, home, tn->TypeSlice.elem, owner, loud);
        if (elem == T_NONE)
        {
            return T_NONE;
        }
        if (tn->aux == 1) // `[..]T`: a length only the run knows
        {
            return type_make(ts, T_DYN, elem);
        }
        return elem == T_U8 ? T_STR : type_make(ts, T_SLICE, elem);
    }
    case AST_TypePtr:
    {
        TypeId elem = resolve_type(c, home, tn->TypePtr.pointee, owner, loud);
        if (elem == T_NONE)
        {
            return T_NONE;
        }
        if (type_kind(ts, elem) == T_DYN) // `*[..]T`: a slice that writes the elements it views
        {
            return type_make(ts, T_DYN_MUT, type_ref(ts, elem));
        }
        return type_make(ts, T_PTR, elem);
    }
    case AST_TypeFunc: // `function(T): U`
        ck_note_out(c, OUT_FNLITS);
        return type_make(ts, T_FUNC, 0);
    case AST_Side:
        return T_U64;
    case AST_TypeApply: // `pair(u8)`
        return typefn_apply(c, home, tn, owner, loud);
    case AST_TypeExpr:
        ck_note_out(c, OUT_TYPEFNS);
        return T_NONE;
    case AST_TypeUnion: // `: A, B, nil`
        return resolve_result_union(c, home, tn, owner, loud);
    case AST_TypeArray: // [N]T: N a literal or a constant, T a number, a bool or a struct
    {
        TypeId elem = resolve_type(c, home, tn->TypeArray.elem, owner, loud);
        if (elem == T_NONE)
        {
            return T_NONE;
        }
        if (!tn->TypeArray.length) // [.]T: its length is what the body returns (3d)
        {
            return result_array(c, elem, tn, loud);
        }
        Exact len;
        int known = length_value(c, home, tn->TypeArray.length, &len);
        if (!known && c->resolving_signature && tn->TypeArray.length->kind == AST_Selector)
        {
            return T_NONE; // `[xs.len]U` in a generic signature: each call binds it
        }
        if (!known || len < 1 || len > (1 << 24))
        {
            if (loud)
            {
                ck_error(c, DIAG_ARRAY_LENGTH, tn->TypeArray.length->tok, NULL, NULL, NULL, NULL);
            }
            return T_NONE;
        }
        int struct_elem =
            type_kind(ts, elem) == T_STRUCT && !(type_symbol(ts, elem)->flags & SYM_F_REGISTERS);
        if (!(type_is_int(elem) && elem != T_INT_LIT) && elem != T_BOOL && !struct_elem &&
            elem != T_STR)
        {
            if (loud)
            {
                ck_error(c, DIAG_ARRAY_ELEMENT, tn->tok, ck_type(c, elem), NULL, NULL, NULL);
            }
            return T_NONE;
        }
        return type_array(ts, elem, (uint32_t)len);
    }
    case AST_TypeName:
    {
        uint32_t tok = tn->tok;
        if (tn->aux) // a dotted path: a type of another module
        {
            return T_EXTERN;
        }
        if (c->each_bind && home == c->each_bind->home &&
            same_text(home, tok, c->each_bind->rule->FnLit.params->tok))
        {
            return c->each_type; // `F` in a rule of type.each: the type of the field it is applied to
        }
        TypeId given = typefn_bound(c, home, owner, tok);
        if (given != T_NONE)
        {
            return given; // `T` in a struct a type function made: the type given
        }
        TypeId prim = prim_type(home, tok);
        if (prim != T_NONE)
        {
            return prim;
        }
        TypeId bound = bound_type(c, home, tok);
        if (bound != T_NONE)
        {
            return bound; // `a: T` in a specialization: the type T was given
        }
        if (is_self_tok(home, tok))
        {
            return owner ? type_make(ts, T_PTR, type_sym(ts, T_STRUCT, owner)) : T_MODULE;
        }
        const Token *t = ck_tok(home, tok);
        const char *name = home->unit.src + t->start;
        Sym *s = owner ? struct_find(owner, name, t->len) : NULL;
        if (!s || s->kind == SYM_FIELD) // `text text`, or a union's side: the field is no type
        {
            s = scope_find(home->r.scope, name, t->len);
        }
        if (s && s->kind == SYM_STRUCT)
        {
            return type_sym(ts, T_STRUCT, s);
        }
        if (is_alias(c, s)) // `text: []u8`
        {
            return alias_type(c, s);
        }
        if (s && s->kind == SYM_TYPEFN)
        {
            if (loud)
            {
                Mod *saved = c->m;
                c->m = home;
                ck_error(c, DIAG_TYPE_FUNCTION_BARE, tok, ck_text(home, tok), NULL, NULL, NULL);
                c->m = saved;
            }
            return T_NONE;
        }
        if (s && s->kind == SYM_IMPORT) // `gpoint := import("./geo").shapes.point`: a struct
        {
            Sym *target = resolve_target(c, s);
            return target && target->kind == SYM_STRUCT ? type_sym(ts, T_STRUCT, target) : T_EXTERN;
        }
        if (ck_tok_is(home, tok, "site"))
        {
            return T_STR; // a call's place, filled by the compiler
        }
        if (loud && home->in_std && type_variable(c, home, tn))
        {
            ck_note_out(c, OUT_TYPEFNS); // std's own type variables (`buf: *[]B`): not made here yet
            return T_NONE;
        }
        if (loud)
        {
            ck_error(c, DIAG_UNKNOWN_TYPE, tok, ck_text(home, tok), NULL, NULL, NULL);
        }
        return T_NONE;
    }
    default:
        if (loud)
        {
            ck_error(c, DIAG_INLINE_STRUCT_TYPE, tn->tok, NULL, NULL, NULL, NULL);
        }
        return T_NONE;
    }
}

TypeId param_type(Ck *c, Mod *home, const Node *param, Sym *owner, int loud)
{
    const Node *type = param->Param.type;
    if (!type) // a pattern, or a literal's parameter typed by its call
    {
        const NodeInfo *given = ck_info(c, param, 0);
        return given ? given->type : T_NONE;
    }
    TypeId t;
    if (c->binding && spec_length_param(c->binding, home, param))
    {
        return length_param_type(c, c->binding, home, param, owner, loud); // `xs: []T`
    }
    if (type->kind == AST_TypeArray || type->kind == AST_TypePtr)
    {
        c->resolving_signature++;
        t = resolve_type(c, home, type, owner, loud);
        c->resolving_signature--;
    }
    else if (type->kind == AST_TypeFunc)
    {
        Sym *given = c->binding ? spec_function_param(c->binding, home, param) : NULL;
        if (given) // `f: function(T): U` in a specialization: the function it was made for
        {
            return type_sym(&c->ts, T_FUNC, given);
        }
        return type_make(&c->ts, T_FUNC, 0);
    }
    else
    {
        t = resolve_type(c, home, type, owner, loud);
    }
    if (!(param->flags & AST_F_CONTEXT))
    {
        return t;
    }
    if (t == T_STR && ck_tok_is(home, param->tok, "site"))
    {
        return T_STR; // `site: site`: the one context that is not a struct, a string by value
    }
    if (type_kind(&c->ts, t) != T_STRUCT)
    {
        if (loud && t != T_NONE)
        {
            ck_error(c, DIAG_CONTEXT_NOT_STRUCT, param->tok, ck_text(home, param->tok), NULL, NULL,
                     NULL);
        }
        return t;
    }
    return type_make(&c->ts, T_PTR, t);
}

static int generic_read(Ck *c, Sym *fn);

int fn_is_generic(Ck *c, Sym *fn)
{
    return fn->generic ? fn->generic == 2 : generic_read(c, fn);
}

static int generic_read(Ck *c, Sym *fn)
{
    Mod *home = home_of(c, fn);
    const Spec *saved = c->binding;
    c->binding = NULL; // (the function as written, not as one of its specializations reads it)
    int generic = 0;
    for (const Node *p = fn_params(c, fn); p; p = p->next)
    {
        const Node *t = p->Param.type;
        if (!t || (p->flags & AST_F_PATTERN))
        {
            continue;
        }
        if (t->kind == AST_TypeFunc) // a function given: made once per function (std's here)
        {
            generic = 1;
            break;
        }
        TypeId pt = param_type(c, home, p, fn->owner, 0);
        if ((pt == T_NONE && type_left_open(c, home, fn, t)) || type_kind(&c->ts, pt) == T_SLICE ||
            (type_kind(&c->ts, pt) == T_PTR && type_kind(&c->ts, type_ref(&c->ts, pt)) == T_SLICE) ||
            (!home->in_std &&
             (type_has_variable(c, home, t) ||
              (type_kind(&c->ts, pt) == T_STRUCT && type_symbol(&c->ts, pt)->len == 4 &&
               !memcmp(type_symbol(&c->ts, pt)->name, "type", 4) &&
               home_of(c, type_symbol(&c->ts, pt))->in_std &&
               type_param_used(home, fn, p, c))))) // a `T: type` parameter another takes
        {
            generic = 1; // `xs: []T` is an array of the length each call has
            break;
        }
    }
    c->binding = saved;
    return generic;
}

TypeId fn_ret_type(Ck *c, Sym *fn)
{
    const Node *f = fn_node(fn);
    const Node *sig = f->kid[1];
    if (f->kind == AST_FnLit && (f->flags & AST_F_ONELINE) && !(sig && sig->Sig.ret))
    {
        // `(k: u64): k * limit`: the expression's type, once its body is checked
        reads_found(fn);
        if (fn->vstate < 2)
        {
            ck_alone(c); // (it may be: another job's)
        }
        return fn->vstate >= 2 ? fn->vtype : T_NONE; // (3: it depends on itself, inferred.c)
    }
    const Spec *saved = c->binding;
    if (!fn_is_literal(fn))
    {
        c->binding = spec_of(c, fn);
    }
    else if (fn->home_spec != c->spec_id) // (a literal's result is read where it is written)
    {
        c->binding = fn->home_spec ? spec_by_id(c, fn->home_spec) : NULL;
    }
    c->resolving_signature++;
    Sym *saved_result = c->result_of;
    c->result_of = fn_is_literal(fn) ? NULL : fn;
    TypeId t = resolve_type(c, home_of(c, fn), sig ? sig->Sig.ret : NULL, fn->owner, 0);
    c->result_of = saved_result;
    c->resolving_signature--;
    c->binding = saved;
    return t;
}

// The type of a field, a module-level value or constant.
TypeId value_type(Ck *c, Sym *s)
{
    const Node *decl = s->decl;
    Mod *home = home_of(c, s);
    if (decl->kind == AST_FieldDecl)
    {
        if (s->vstate == 2 && s->id >= SYM_ID_UNION) // a side of a result's union: made with its type
        {
            return s->vtype;
        }
        TypeId t = resolve_type(c, home, decl->FieldDecl.type, s->owner, 0);
        return (decl->flags & AST_F_PLACED) && !s->owner ? type_make(&c->ts, T_PTR, t) : t;
    }
    if (decl->kind == AST_Define && decl->Define.value)
    {
        const Node *v = decl->Define.value;
        const Token *t = ck_tok(home, v->tok);
        if (v->kind == AST_NumberLit)
        {
            return memchr(home->unit.src + t->start, '.', t->len) ? T_INT : T_INT_LIT;
        }
        if (v->kind == AST_StringLit)
        {
            return T_STR;
        }
        if (v->kind == AST_Ident &&
            (ck_tok_is(home, v->tok, "true") || ck_tok_is(home, v->tok, "false")))
        {
            return T_BOOL;
        }
        if (v->kind != AST_FnLit && !ast_import_root(decl->Define.value) && s->vstate == 2)
        {
            TypeId got = s->vtype;
            if (got == T_INT_LIT)
            {
                return T_INT_LIT; // `k := n * 3 + 1`: still unsized
            }
            if (got == T_VOID && v->kind == AST_Call)
            {
                return T_VOID; // `a := show(1)`: a call run while compiling for what it does
            }
            if (got && got != T_NONE && got != T_EXTERN && got != T_MODULE &&
                (type_is_int(got) || got == T_BOOL || got == T_STR ||
                 type_kind(&c->ts, got) == T_STRUCT))
            {
                return got;
            }
        }
    }
    return T_EXTERN;
}

TypeId symbol_type(Ck *c, Sym *s)
{
    switch (s->kind)
    {
    case SYM_METHOD:
        return type_sym(&c->ts, T_FUNC, s);
    case SYM_STRUCT:
        return type_sym(&c->ts, T_TYPE, s);
    case SYM_FIELD:
    case SYM_CONST:
        if (is_alias(c, s)) // a name for a struct is that struct's (`pair{ ... }`, `pair.new()`)
        {
            TypeId t = alias_type(c, s);
            return type_kind(&c->ts, t) == T_STRUCT
                       ? type_sym(&c->ts, T_TYPE, type_symbol(&c->ts, t))
                       : T_NONE;
        }
        return value_type(c, s);
    case SYM_IMPORT:
    {
        Sym *target = resolve_target(c, s);
        return target && target->kind != SYM_IMPORT ? symbol_type(c, target) : T_EXTERN;
    }
    default:
        return T_EXTERN;
    }
}

Sym *struct_of(Ck *c, TypeId t)
{
    TypeKind k = type_kind(&c->ts, t);
    if (k == T_PTR)
    {
        t = type_ref(&c->ts, t);
        k = type_kind(&c->ts, t);
    }
    return k == T_STRUCT || k == T_TYPE ? type_symbol(&c->ts, t) : NULL;
}

// Can a value of type `from` be used where `to` is expected?
int fits(Ck *c, TypeId from, TypeId to)
{
    const Types *ts = &c->ts;
    if (from == to || from == T_NONE || to == T_NONE || from == T_EXTERN || to == T_EXTERN)
    {
        return 1;
    }
    if ((from == T_INT_LIT && type_is_int(to)) || (to == T_INT_LIT && type_is_int(from)))
    {
        return 1;
    }
    if (from == T_NIL && (type_kind(ts, to) == T_PTR || to == T_ERROR))
    {
        return 1; // nil: no reference, or no error
    }
    if (is_any_ref(c, to) && type_kind(ts, from) == T_PTR && !is_any_ref(c, from))
    {
        return 1; // any reference is an *any: it takes the type of what it points to along
    }
    if (type_kind(ts, to) == T_DYN) // `[..]T` takes an array of T, or a reference to one
    {
        TypeId a = type_kind(ts, from) == T_PTR ? type_ref(ts, from) : from;
        return (type_kind(ts, a) == T_ARRAY || type_kind(ts, from) == T_DYN_MUT) &&
               type_ref(ts, a) == type_ref(ts, to);
    }
    if (type_kind(ts, to) == T_DYN_MUT) // `*[..]T`, a slice that writes: `&a`, or `&x[1..]`
    {
        return type_kind(ts, from) == T_PTR && type_kind(ts, type_ref(ts, from)) == T_ARRAY &&
               type_ref(ts, type_ref(ts, from)) == type_ref(ts, to);
    }
    return 0; // a value is never a reference by itself: `&x` makes one (and `*p` reads one)
}

// ---- the fields of a struct, for the layout
static uint32_t lay_nfields(void *ctx, Sym *st)
{
    (void)ctx;
    uint32_t n = 0;
    for (const Node *m = st->decl->StructDecl.members; m; m = m->next)
    {
        n += m->kind == AST_FieldDecl;
    }
    return n;
}

static TypeId lay_field_type(void *ctx, Sym *st, uint32_t i)
{
    Ck *c = ctx;
    for (const Node *m = st->decl->StructDecl.members; m; m = m->next)
    {
        if (m->kind == AST_FieldDecl && i-- == 0)
        {
            return member_type(c, st, m);
        }
    }
    return T_NONE;
}

void layout_env_init(Ck *c)
{
    c->lay = (LayoutEnv){&c->ts, &target_x86_64_linux, lay_nfields, lay_field_type, c, 0};
}
