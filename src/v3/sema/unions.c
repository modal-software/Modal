// unions.c (v3): unions as a type (study, U2). `value: u64, text, nil` is a struct with a field per
// side and, last, the side word (parse_union). The checker alone knows more than that: a value
// given where a union is expected is one of its sides (give_side, kept in NodeInfo.side), and a
// match on a union opens one side per arm (open_union): inside the arm the name is that side's
// value (read_open, kept in NodeInfo.open). The tree is not rewritten: what v2 does by putting
// nodes in place (a literal that writes the field and the word, a selector) is these two facts of
// the node, for the lowering to read.
#include "v3/sema/check_int.h"

#include <stdio.h>
#include <string.h>

int union_sym(const Sym *s)
{
    return s && s->kind == SYM_STRUCT && s->decl && s->decl->kind == AST_StructDecl &&
           (s->decl->aux & DECL_UNION) != 0;
}

int union_type(Ck *c, TypeId t)
{
    return type_kind(&c->ts, t) == T_STRUCT && union_sym(type_symbol(&c->ts, t));
}

int union_nil(const Sym *st) // nil's number, or -1
{
    return (int)(st->decl->aux & 0xff) - 1;
}

// The field of side number `side` (nil's has none), and how many sides there are in *count. The
// side word is asked for as number -1.
Sym *union_field(Ck *c, Sym *st, int side, int *count)
{
    int nil = union_nil(st), k = 0;
    Sym *found = NULL;
    for (const Node *m = st->decl->StructDecl.members; m; m = m->next)
    {
        int word = m->FieldDecl.type->kind == AST_Side;
        k += !word && k == nil;
        if (word ? side == -1 : side == k)
        {
            // (the side word may be named as the first side: the symbol made from this member)
            found = field_of_decl(c, st, m);
        }
        k += !word;
    }
    if (count)
    {
        *count = k + (k == nil);
    }
    return found;
}

int union_sides(Ck *c, Sym *st)
{
    int n;
    union_field(c, st, -2, &n);
    return n;
}

TypeId side_type(Ck *c, Sym *st, int side) // T_NIL for nil's
{
    Sym *f = union_field(c, st, side, NULL);
    return f ? value_type(c, f) : T_NIL;
}

void side_text(Ck *c, Sym *st, int side, char *buf, size_t cap) // as written: `u64`, `nil`
{
    Sym *f = union_field(c, st, side, NULL);
    snprintf(buf, cap, "%.*s", f ? (int)f->len : 3, f ? f->name : "nil");
}

static void sides_list(Ck *c, Sym *st, const char *last, char *buf, size_t cap)
{
    int n = union_sides(c, st);
    size_t len = 0;
    buf[0] = 0;
    for (int k = 0; k < n && len < cap; k++)
    {
        char one[64];
        side_text(c, st, k, one, sizeof(one));
        len += (size_t)snprintf(buf + len, cap - len, "%s%s",
                                !k           ? ""
                                : k == n - 1 ? last
                                             : ", ",
                                one);
    }
}

void sides_text(Ck *c, Sym *st, char *buf, size_t cap) // `u64, text or nil`
{
    sides_list(c, st, " or ", buf, cap);
}

// The declaration: each side a type, all different.
void check_union_decl(Ck *c, const Node *decl, Sym *st)
{
    const char *name = ck_text(c->m, decl->tok);
    int n = union_sides(c, st);
    TypeId seen[MAX_SIDES + 1];
    if (n < 2)
    {
        ck_error(c, DIAG_UNION_ONE_SIDE, decl->tok, name, NULL, NULL, NULL);
    }
    for (int k = 0; k < n && k <= MAX_SIDES; k++)
    {
        Sym *f = union_field(c, st, k, NULL);
        TypeId t = side_type(c, st, k);
        seen[k] = t;
        uint32_t tok = f ? f->tok : decl->tok;
        if (t == T_VOID || t == T_ERROR)
        {
            ck_error(c, DIAG_UNION_SIDE_NOT_YET, tok, ck_type(c, t), NULL, NULL, NULL);
        }
        for (int j = 0; j < k && t != T_NONE; j++)
        {
            if (seen[j] == t)
            {
                char *a = REGION_NEW(CHECK, char, 64), *b = REGION_NEW(CHECK, char, 64);
                side_text(c, st, j, a, 64);
                side_text(c, st, k, b, 64);
                ck_error(c, DIAG_UNION_SAME_TYPE, tok, name, a, b, ck_type(c, t));
            }
        }
    }
}

// The side of st a value of type `have` is: the one of its type, or the only one it fits. -1: none,
// -2: several (an unsized number and two integer sides).
int side_for(Ck *c, Sym *st, TypeId have)
{
    int n = union_sides(c, st), found = -1;
    for (int k = 0; k < n; k++)
    {
        if (side_type(c, st, k) == have)
        {
            return k;
        }
    }
    for (int k = 0; k < n && have != T_NIL; k++)
    {
        TypeId t = side_type(c, st, k);
        if (t != T_NIL && t != T_NONE && fits(c, have, t))
        {
            found = found == -1 ? k : -2;
        }
    }
    return found;
}

// The side of the union `want` that node n, a value of type `have`, is; -1 after an error.
int check_side(Ck *c, const Node *n, TypeId have, TypeId want)
{
    Sym *st = type_symbol(&c->ts, want);
    int side = side_for(c, st, have);
    if (side < 0)
    {
        char *sides = REGION_NEW(CHECK, char, 256);
        sides_text(c, st, sides, 256);
        ck_error(c, side == -2 ? DIAG_UNION_SIDE_AMBIGUOUS : DIAG_UNION_NOT_SIDE, n->tok,
                 ck_text_n(st->name, st->len), sides, ck_type(c, have), NULL);
        return -1;
    }
    ck_note_use(c, st);
    if (union_field(c, st, side, NULL))
    {
        check_bounds(c, n, side_type(c, st, side));
    }
    return side;
}

// Node n, a value of type `have`, where the union `want` is expected: that side of it.
TypeId give_side(Ck *c, Node *n, TypeId have, TypeId want)
{
    int side = check_side(c, n, have, want);
    if (side < 0)
    {
        return T_NONE;
    }
    ck_info(c, n, 1)->side = (int8_t)(side + 1);
    return want;
}

// The name `n`, of type t (the union, or a reference to it), read where side `side` is open: that
// side's value. A reference to the union is one to the side, in place, unless the side is itself a
// reference or a slice: then it is that. nil has no value: the type stays.
TypeId read_open(Ck *c, Node *n, TypeId t, int side)
{
    const Types *ts = &c->ts;
    TypeId un = type_kind(ts, t) == T_PTR ? type_ref(ts, t) : t;
    if (!union_type(c, un))
    {
        return t;
    }
    Sym *f = union_field(c, type_symbol(ts, un), side, NULL);
    if (!f)
    {
        return t;
    }
    NodeInfo *info = ck_info(c, n, 1);
    info->open = (int8_t)(side + 1);
    info->ref = f;
    TypeId ft = value_type(c, f);
    if (type_kind(ts, t) == T_PTR && type_kind(ts, ft) != T_PTR && !type_is_slice(ts, ft) &&
        ft != T_STR)
    {
        return type_make(&c->ts, T_PTR, ft);
    }
    return ft;
}

// A name that is a type, as an arm's pattern writes it: `u64`, `text`. Its type, or T_NONE.
int is_named_type(Ck *c, const Node *n, TypeId *type)
{
    *type = T_NONE;
    if (n->kind != AST_Ident)
    {
        return 0;
    }
    TypeId prim = prim_type(c->m, n->tok);
    if (prim != T_NONE && prim != T_VOID)
    {
        *type = prim;
        return 1;
    }
    Sym *sym;
    TypeId found;
    if (find_name(c, n->tok, &sym, &found) != NAME_SYMBOL)
    {
        return 0;
    }
    Sym *target = resolve_target(c, sym);
    if (is_alias(c, sym))
    {
        *type = alias_type(c, sym);
        return 1;
    }
    if (target && target->kind == SYM_STRUCT)
    {
        *type = type_sym(&c->ts, T_STRUCT, target);
        return 1;
    }
    return 0;
}

// The side an arm's pattern names, by its type; -1 after an error.
int side_named(Ck *c, const Node *pat, Sym *st)
{
    char *sides = REGION_NEW(CHECK, char, 256);
    sides_text(c, st, sides, 256);
    const char *name = ck_text_n(st->name, st->len);
    if (pat->aux != PAT_NAME || !pat->Pattern.lo || pat->Pattern.lo->kind != AST_Ident)
    {
        ck_error(c, DIAG_UNION_ARM_NOT_SIDE, pat->tok, name, sides, NULL, NULL);
        return -1;
    }
    const Node *id = pat->Pattern.lo;
    TypeId type = ck_tok_is(c->m, id->tok, "nil") ? T_NIL : prim_type(c->m, id->tok);
    Sym *sym;
    TypeId found;
    if (type == T_NONE && find_name(c, id->tok, &sym, &found) == NAME_MISSING)
    {
        // a name of the union's file that this one did not bind: the side is written so there
        const Token *t = ck_tok(c->m, id->tok);
        Sym *f = scope_find(st->members, c->m->unit.src + t->start, t->len);
        type = f && f->kind == SYM_FIELD ? value_type(c, f) : T_NONE;
    }
    else if (type == T_NONE)
    {
        is_named_type(c, id, &type);
    }
    for (int k = 0, n = union_sides(c, st); k < n && type != T_NONE; k++)
    {
        if (side_type(c, st, k) == type)
        {
            return k;
        }
    }
    ck_error(c, DIAG_UNION_NOT_A_SIDE_OF, pat->tok, ck_text(c->m, id->tok), name, sides, NULL);
    return -1;
}

// A match on a union, whose values were checked: its arms name sides from here on, and the value
// is the side word. The local the value is the name of is in *local (-1: none, OPEN_SELF: self,
// OPEN_VAR: a module's variable). Returns the union, NULL when the value is not one.
Sym *open_union(Ck *c, Node *m, int ns, TypeId *types, int *local, Sym **var)
{
    const Types *ts = &c->ts;
    *local = -1;
    int at = -1;
    for (int k = 0; k < ns && at < 0; k++)
    {
        at = union_type(c, types[k]) ? k : -1;
        if (type_kind(ts, types[k]) == T_PTR && union_type(c, type_ref(ts, types[k])) &&
            m->Match.subject)
        {
            ck_error(c, DIAG_UNION_REFERENCE_OPENED, m->Match.subject->tok, NULL, NULL, NULL, NULL);
            types[k] = T_NONE;
        }
    }
    if (at < 0)
    {
        return NULL;
    }
    Sym *st = type_symbol(ts, types[at]);
    if (ns != 1 || !m->Match.subject)
    {
        ck_error(c, m->Match.subject ? DIAG_UNION_OPENED_ALONE : DIAG_UNION_OPENED_BY_NAME, m->tok,
                 NULL, NULL, NULL, NULL);
        types[at] = T_NONE;
        return NULL;
    }
    Node *value = m->Match.subject, *name = value;
    while (name->kind == AST_ParenGroup ||
           (name->kind == AST_UnaryOp && ck_tok(c->m, name->tok)->kind == TOK_STAR))
    {
        name = name->kind == AST_ParenGroup ? name->ParenGroup.expr : name->UnaryOp.operand;
    }
    const NodeInfo *ni = ck_info(c, name, 0);
    if (name->kind == AST_Ident && !(ni && ni->ref))
    {
        *local = ck_tok_is(c->m, name->tok, "self") && c->has_self ? OPEN_SELF
                                                                   : local_find(c, name->tok);
    }
    else if (name->kind == AST_Ident && ni->ref->kind == SYM_CONST)
    {
        *local = OPEN_VAR;
        *var = ni->ref;
    }
    for (Node *arm = m->Match.arms; arm; arm = arm->next)
    {
        Node *pat = arm->Arm.patterns;
        if (arm->aux || !pat || pat->next || (pat->aux & PAT_ANY))
        {
            continue; // (`else:`, or several patterns: reported below, as for any match)
        }
        int side = side_named(c, pat, st);
        ck_info(c, pat, 1)->side = (int8_t)(side < 0 ? 1 : side + 1);
    }
    return st;
}

// ---- a result's union: `f(): u64, text, nil` ---------------------------------------------------
//
// The sides of a result that are not `error` and not a lone `nil` make a union of their own, the
// one struct for the same list of types. It is a struct declared here, as if the program had
// written `u64, text, nil` after a name (parse_union): a field per side, then the side word.

struct ResultUnion
{
    int n;
    TypeId types[MAX_RESULT_SIDES];
    Sym *made;
    const Node *tn; // where it is written: a generic's is made once for each type
};

static Node *clone_type_name(const Node *t)
{
    Node *x = node_make((AstKind)t->kind, t->tok, NULL, NULL);
    x->flags = t->flags;
    x->aux = t->aux;
    return x;
}

static Sym *new_member(Ck *c, Sym *owner, uint32_t unit, uint32_t tok, const Token *t, SymKind kind,
                       Node *decl, uint32_t src_unit)
{
    Sym *s = REGION_ZNEW(CHECK, Sym, 1);
    const Mod *m = mod_at(c->ms, src_unit);
    s->kind = (uint8_t)kind;
    s->flags = SYM_F_MUT;
    s->id = (uint32_t)c->anon_unions.len + 0x800000u;
    s->unit = unit;
    s->tok = tok;
    s->name = m->unit.src + t->start;
    s->len = t->len;
    s->hash = (uint32_t)sym_hash(s->name, s->len, 0);
    s->owner = owner;
    s->decl = decl;
    return s;
}

TypeId resolve_result_union(Ck *c, Mod *home, const Node *tn, Sym *owner, int loud)
{
    TypeId sides[MAX_RESULT_SIDES];
    uint32_t k = 0;
    for (const Node *a = tn->TypeUnion.sides; a; a = a->next, k++)
    {
        TypeId at = ck_tok_is(home, a->tok, "nil") ? T_NIL : resolve_type(c, home, a, owner, loud);
        DiagCode why = k == MAX_RESULT_SIDES ? DIAG_RESULT_TOO_MANY_SIDES
                       : at == T_ERROR       ? DIAG_RESULT_ERROR_LAST
                                             : 0;
        for (uint32_t j = 0; !why && j < k; j++)
        {
            why = sides[j] == at ? DIAG_RESULT_SAME_TYPE : 0;
        }
        if (why && loud)
        {
            Mod *saved = c->m;
            c->m = home;
            ck_error(c, why, a->tok, NULL, NULL, NULL, NULL);
            c->m = saved;
        }
        if (why || at == T_NONE)
        {
            return T_NONE;
        }
        sides[k] = at;
    }
    for (uint32_t i = 0; i < c->anon_unions.len; i++)
    {
        const ResultUnion *u = c->anon_unions.data[i];
        if ((uint32_t)u->n == k && !memcmp(u->types, sides, k * sizeof(TypeId)))
        {
            return type_sym(&c->ts, T_STRUCT, u->made);
        }
    }
    ck_alone(c);
    for (uint32_t i = 0; i < c->anon_unions.len; i++)
    {
        if (c->anon_unions.data[i]->tn == tn)
        {
            // v2 (--eager, the oracle) rejects a program that makes this one for two types, which
            // it accepts without --eager (docs/v3-resultados.md, 3n): not a program this stage
            // compares
            ck_note_out(c, OUT_ORACLE);
        }
    }
    // the declaration: a field per side (nil has none), then the side word
    Node *list = NULL, **tail = &list;
    int nil_at = -1, count = 0;
    char *text = REGION_NEW(CHECK, char, 256);
    size_t len = 0;
    text[0] = 0;
    for (const Node *a = tn->TypeUnion.sides; a; a = a->next, count++)
    {
        const Token *t = ck_tok(home, a->tok);
        len += (size_t)snprintf(text + len, 256 - len, "%s%.*s", count ? ", " : "", (int)t->len,
                                home->unit.src + t->start);
        if (ck_tok_is(home, a->tok, "nil"))
        {
            nil_at = count;
            continue;
        }
        Node *f = new_FieldDecl(a->tok, clone_type_name(a), NULL);
        f->flags |= AST_F_MUT;
        *tail = f;
        tail = &f->next;
    }
    *tail = new_FieldDecl(tn->tok, new_Side(tn->tok), NULL);
    Node *decl = new_StructDecl(tn->tok, list);
    decl->aux = (uint16_t)(DECL_UNION | (nil_at + 1));
    const Token *name_tok = ck_tok(home, tn->tok);
    Sym *st = new_member(c, NULL, home->id, tn->tok, name_tok, SYM_STRUCT, decl, home->id);
    st->name = text;
    st->len = (uint32_t)len;
    st->hash = (uint32_t)sym_hash(st->name, st->len, 0);
    st->flags = 0;
    st->members = scope_new(st, 8);
    uint32_t side = 0;
    for (Node *f = list; f; f = f->next)
    {
        Sym *m = new_member(c, st, home->id, f->tok, ck_tok(home, f->tok), SYM_FIELD, f, home->id);
        if (f->FieldDecl.type->kind != AST_Side) // (the types as they were resolved here: `T` of a
        {                                         // specialization is its own, not the name's)
            side += (int)side == nil_at; // (the one written `nil` has no field; a `T` that is nil has)
            m->vtype = sides[side++];
            m->vstate = 2;
        }
        scope_insert(st->members, m);
    }
    ResultUnion *u = REGION_ZNEW(CHECK, ResultUnion, 1);
    u->n = (int)k;
    memcpy(u->types, sides, k * sizeof(TypeId));
    u->made = st;
    u->tn = tn;
    VEC_PUSH(CHECK, &c->anon_unions, u);
    return type_sym(&c->ts, T_STRUCT, st);
}
