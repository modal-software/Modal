// call.c: f(a, b). If the types of the parameters come from who calls, they are found here, from
// what is given, and the function is the one made for them. A number that is written and a literal
// have no type of their own: they take the one that the others say.
#include "v4/body/number.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct
{
    Expr *arg;
    uint32_t n, cap;
} Args;

static const char *text(const Reader *r, uint32_t at)
{
    return r->p->text + at;
}

static Expr one(Reader *r, const Type *want) // argument
{
    Scan s = r->s;
    if (s.kind == T_NAME)
    {
        scan_next(&s);
        if (s.kind == ':')
        {
            scan_next(&s);
            if (!s.line)
            {
                return read_literal(r);
            }
        }
    }
    Expr e = read_expr_for(r, 0, want);
    read_made(r, &e);
    return e;
}

static const Type *want_of(const Face *face, uint32_t i)
{
    return face && i < face->np ? face->param[i].t : NULL;
}

static void add(Reader *r, Args *k, Expr e)
{
    if (k->n == k->cap)
    {
        k->cap = k->cap ? k->cap * 2 : 8;
        Expr *more = TEAR_TEMP(r->at, Expr, k->cap);
        if (k->n)
        {
            memcpy(more, k->arg, k->n * sizeof *more);
        }
        k->arg = more;
    }
    k->arg[k->n++] = e;
}

static uint32_t text_of(char *to, size_t size, const char *form, ...)
{
    va_list a;
    va_start(a, form);
    int n = vsnprintf(to, size, form, a);
    va_end(a);
    return (size_t)n < size ? (uint32_t)n : (uint32_t)size - 1;
}

// ---- functions of one name ----------------------------------------------------------------------

static const Face *face_of_item(Reader *r, uint32_t item)
{
    const Type is = {.kind = TYPE_FUNCTION, .item = item};
    return read_face_of(r, &is);
}

static int takes(const Face *f, uint32_t n)
{
    return n <= f->np && n >= f->least;
}

// `xs.each(x: ...)` or `xs.each((i, x): ...)`: how many parameters a literal has says which.
static uint32_t by_literals(Reader *r, uint32_t item, const Args *k)
{
    uint32_t literals = 0;
    for (uint32_t i = 0; i < k->n; i++)
    {
        literals += k->arg[i].kind == EXPR_FUNCTION && k->arg[i].l;
    }
    for (; literals; item = r->p->item[item].next)
    {
        const Face *f = face_of_item(r, item);
        int is = f->np == k->n, told = 0;
        for (uint32_t i = 0; is && i < k->n; i++)
        {
            Scan s = r->s;
            scan_from(&s, f->param[i].type_at);
            if (k->arg[i].kind != EXPR_FUNCTION || !k->arg[i].l || s.len != 8 ||
                memcmp(s.text + s.at, "function", 8))
            {
                continue;
            }
            uint32_t n = 0;
            scan_next(&s);
            scan_next(&s);
            while (s.kind != ')')
            {
                scan_over_type(&s);
                n++;
                if (s.kind == ',')
                {
                    scan_next(&s);
                }
            }
            told = 1;
            is = n == k->arg[i].l->np;
        }
        if (is && told)
        {
            return item;
        }
        if (!r->p->item[item].next)
        {
            break;
        }
    }
    return UINT32_MAX;
}

static int may_take(Reader *r, const Param *p, const Expr *e)
{
    if (e->kind == EXPR_NUMBER && p->t && p->t->kind == TYPE_UNION)
    {
        return read_goes(e, p->t);
    }
    if (e->kind == EXPR_NUMBER)
    {
        return p->t && p->t->kind == TYPE_SCALAR && p->t->ty != TY_BOOL &&
               e->n >= number_least(p->t->ty) && e->n <= number_most(p->t->ty);
    }
    const Type *t = e->kind == EXPR_ARRAY ? type_array(r->at, type_plain(e->a.ty), e->a.count)
                                          : read_expr_type(e);
    if (p->t)
    {
        return t && (type_same(t, p->t) || read_goes(e, p->t));
    }
    if (!t)
    {
        return 0;
    }
    Reader of;
    reader_begin(&of, r->at, r->p, r->g, READ_FACE);
    if (setjmp(of.out))
    {
        return 0;
    }
    scan_from(&of.s, p->type_at);
    return read_type_is(&of, t);
}

// Which of the functions with the name of `item` takes these.
static uint32_t chosen(Reader *r, const Expr *f, uint32_t item, const Args *k)
{
    const Item *all = r->p->item;
    uint32_t is = by_literals(r, item, k), n = 0, len = 0;
    if (is != UINT32_MAX)
    {
        return is;
    }
    for (uint32_t i = item;; i = all[i].next)
    {
        if (takes(face_of_item(r, i), k->n))
        {
            is = n++ ? is : i;
        }
        if (!all[i].next)
        {
            break;
        }
    }
    if (n == 1)
    {
        return is;
    }
    char got[200] = "", says[400] = "";
    for (uint32_t i = item;; i = all[i].next)
    {
        const Face *of = face_of_item(r, i);
        if (n && takes(of, k->n))
        {
            int ok = 1;
            for (uint32_t j = 0; ok && j < k->n; j++)
            {
                ok = may_take(r, &of->param[j], &k->arg[j]);
            }
            if (ok)
            {
                return i;
            }
            len += text_of(says + len, sizeof says - len, "%s(", len ? ", " : "");
            for (uint32_t j = 0; j < of->np; j++)
            {
                len += text_of(says + len, sizeof says - len, "%s%s", j ? ", " : "",
                               read_type_says(r, of->param[j].t));
            }
            len += text_of(says + len, sizeof says - len, ")");
        }
        else if (!n)
        {
            len += text_of(says + len, sizeof says - len, "%s%u", len ? " or " : "", of->np);
        }
        if (!all[i].next)
        {
            break;
        }
    }
    const char *name = text(r, all[item].name);
    if (!n)
    {
        uint32_t line, column;
        program_place(r->p, all[item].name, &line, &column);
        read_wrong(r, f->at, "'%.*s' takes %s arguments, but %u %s given (declared at %s:%u)",
                   (int)all[item].len, name, says, k->n, k->n == 1 ? "is" : "are", r->p->file,
                   line);
    }
    len = 0;
    for (uint32_t j = 0; j < k->n; j++)
    {
        len += text_of(got + len, sizeof got - len, "%s%s", j ? ", " : "",
                       read_expr_says(r, &k->arg[j]));
    }
    read_wrong(r, f->at, "no definition of '%.*s' takes (%s): it takes %s", (int)all[item].len,
               name, got, says);
}

static _Noreturn void how_many(Reader *r, const Expr *f, const Face *face, uint32_t n)
{
    uint32_t line, column, len;
    const char *name = strand_name(r->p, f->t, &len);
    program_place(r->p, f->t->at ? f->t->at : r->p->item[f->t->item].name, &line, &column);
    const uint32_t self = !f->t->at && r->p->item[f->t->item].of, np = face->np - self;
    n -= self;
    read_wrong(r, f->at, "'%.*s' takes %u argument%s, but %u %s given (declared at %s:%u)",
               (int)len, name, np, np == 1 ? "" : "s", n, n == 1 ? "is" : "are", r->p->file, line);
}

// ---- for the types of what is given -------------------------------------------------------------

typedef struct
{
    Reader *r, *of; // who calls; who reads the types of the other, where it is written
    const Expr *f;
    const Face *face;
    const Args *arg;
    const Type **t; // of each parameter
    const char *name;
    uint32_t len;
} Making;

// `of` reads in the text of the other, and what is wrong there is said here.
static void at_type(Making *k, uint32_t i)
{
    scan_from(&k->of->s, k->face->param[i].type_at);
    k->of->open = 0;
    k->of->at = k->r->at;
}

static int is_signature(const Making *k)
{
    return k->of->s.kind == T_NAME && k->of->s.len == 8 &&
           !memcmp(k->of->s.text + k->of->s.at, "function", 8);
}

static const char *unbound(const Making *k, uint32_t *len)
{
    uint64_t hash;
    *len = scan_name(text(k->r, k->of->unbound_at), &hash);
    return text(k->r, k->of->unbound_at);
}

static _Noreturn void given_wrong(const Making *k, uint32_t i, const char *what, const Type *is,
                                  const Type *wants)
{
    read_wrong(k->r, k->arg->arg[i].at,
               "the function given to '%.*s' %s %s, but its signature %s %s", (int)k->len, k->name,
               what, read_type_says(k->r, is), strcmp(what, "takes") ? "wants" : "gives it",
               read_type_says(k->r, wants));
}

// The argument i is a function: its parameters are those that the signature says, and what it
// gives may say a type to the others.
static void function(Making *k, uint32_t i)
{
    Reader *r = k->r, *of = k->of;
    Expr *e = &k->arg->arg[i];
    const Type *arg[16];
    const Param *p = &k->face->param[i];
    if (e->kind != EXPR_FUNCTION)
    {
        read_wrong(r, e->at, "argument %u of '%.*s' should be a function, but it is %s", i + 1,
                   (int)k->len, k->name, read_expr_says(r, e));
    }
    scan_next(&of->s);
    scan_next(&of->s);
    of->unbound = 0;
    uint32_t n = read_signature(of, arg, 16);
    uint32_t np = e->t ? read_face_of(r, e->t)->np : e->l->np;
    if (np != n)
    {
        read_wrong(r, e->at,
                   "the function given to '%.*s' takes %u parameter%s, its signature gives %u",
                   (int)k->len, k->name, np, np == 1 ? "" : "s", n);
    }
    if (!e->t)
    {
        for (uint32_t j = e->l->waits; j < n; j++)
        {
            if (!arg[j])
            {
                uint32_t len;
                const char *t = unbound(k, &len);
                read_wrong(r, e->l->wait_at,
                           "'%.*s': no argument gives %.*s, which '%.*s' takes (an untyped number "
                           "takes the type the others give): say it, `u64(0)`",
                           (int)k->len, k->name, (int)len, t, (int)e->l->wait_len,
                           text(r, e->l->wait_at));
            }
        }
        read_literal_made(r, e, arg);
    }
    const Face *f = read_face_of(r, e->t);
    if (f->fails)
    {
        read_not_yet(r, "a function that can fail, given to another");
    }
    if (f->open)
    {
        const Type **t = TEAR_KEEP(r->at, const Type *, n);
        for (uint32_t j = 0; j < n; j++)
        {
            t[j] = f->param[j].open ? arg[j] : NULL;
            if (f->param[j].open && (!t[j] || f->param[j].type))
            {
                read_not_yet(r, "this function, given to another");
            }
        }
        e->t = type_function(r->at, e->t->item, 0, NULL, 0, t, n);
        f = read_face_of(r, e->t);
    }
    // (again, now to match: what a function takes may say a type too)
    scan_from(&of->s, p->type_at);
    scan_next(&of->s);
    scan_next(&of->s);
    for (uint32_t j = 0; j < n; j++)
    {
        const Scan here = of->s;
        const Type *t = f->param[j].t;
        if (!read_type_is(of, t))
        {
            of->s = here;
            given_wrong(k, i, "takes", t, read_type(of));
        }
        read_accept(of, ',');
    }
    scan_next(&of->s);
    if (of->s.kind == ':' && !of->s.line)
    {
        scan_next(&of->s);
        const Scan here = of->s;
        if (!read_type_is(of, f->gives))
        {
            of->s = here;
            given_wrong(k, i, "gives", f->gives, read_type(of));
        }
    }
    read_function_parts(r, e);
    k->t[i] = e->t;
}

static const Type *type_given(Reader *r, const Expr *e) // NULL: a number, or a literal
{
    return e->kind == EXPR_ARRAY             ? type_array(r->at, type_plain(e->a.ty), e->a.count)
           : e->kind == EXPR_NOTHING && e->t ? e->t // a type
                                             : read_expr_type(e);
}

static void matched(Making *k, uint32_t i, const Type *t)
{
    Reader *of = k->of;
    const Scan here = of->s;
    if (read_type_is(of, t))
    {
        of->s = here;
        const Type *is = read_type(of); // (an array may go where a slice does)
        k->t[i] = is ? is : t;
        return;
    }
    // (what it should be, if that is known)
    of->s = here;
    const Expr *e = &k->arg->arg[i];
    const Param *p = &k->face->param[i];
    const Type *want = read_type(of);
    if (want && here.kind == T_NAME)
    {
        read_wrong(k->r, e->at, "'%.*s': %.*s is %s here, but %s from an argument before",
                   (int)k->len, k->name, (int)here.len, here.text + here.at,
                   read_type_says(k->r, t), read_type_says(k->r, want));
    }
    read_wrong(k->r, e->at, "argument %u of '%.*s' should be %.*s, but it is %s (parameter '%.*s')",
               i + 1, (int)k->len, k->name, (int)(of->s.at - here.at), here.text + here.at,
               read_type_says(k->r, t), (int)p->len, text(k->r, p->at));
}

// The function of the item that is made for what is given.
static const Type *made_for(Reader *r, const Expr *f, const Face *face, const Args *arg)
{
    Making k = {.r = r, .f = f, .face = face, .arg = arg};
    const uint32_t n = face->np;
    k.name = strand_name(r->p, f->t, &k.len);
    k.t = TEAR_KEEP(r->at, const Type *, n);
    k.of = TEAR_TEMP(r->at, Reader, 1);
    reader_begin(k.of, r->at, r->p, r->g, READ_FACE);
    if (setjmp(k.of->out))
    {
        r->fault = k.of->fault;
        longjmp(r->out, 1);
    }
    for (uint32_t i = 0; i < n; i++)
    {
        const Param *p = &face->param[i];
        const Type *t = type_given(r, &arg->arg[i]);
        k.t[i] = NULL;
        if (p->type)
        {
            k.t[i] = t;
            read_bind(k.of, p->hash, p->at, IS_TYPE)->t = t->of;
        }
        else if (p->open && t && t->kind != TYPE_FUNCTION)
        {
            at_type(&k, i);
            if (!is_signature(&k))
            {
                matched(&k, i, t);
            }
        }
    }
    for (uint32_t i = 0; i < n; i++)
    {
        const Param *p = &face->param[i];
        if (p->open && !p->type)
        {
            at_type(&k, i);
            if (is_signature(&k))
            {
                function(&k, i);
            }
        }
    }
    for (uint32_t i = 0; i < n; i++)
    {
        if (face->param[i].open && !k.t[i])
        {
            at_type(&k, i);
            k.t[i] = read_type(k.of);
            if (!k.t[i])
            {
                uint32_t len;
                const char *t = unbound(&k, &len);
                read_wrong(r, f->at,
                           "'%.*s': no argument gives %.*s (an untyped number takes the type the "
                           "others give): say it, `u64(1)`",
                           (int)k.len, k.name, (int)len, t);
            }
        }
    }
    return type_function(r->at, f->t->item, 0, NULL, 0, k.t, n);
}

// ---- the call -----------------------------------------------------------------------------------

uint64_t read_who(const Reader *r, const Type *f)
{
    return f->at || f->narg ? (uint64_t)(uintptr_t)type_strand(r->at, f) : f->item;
}

static Expr given_back(Reader *r, const Type *t, GateVal where, GateVal x, uint32_t at)
{
    if (t->values < 2 && where.kind == GATE_NOTHING)
    {
        GateVal *one = TEAR_TEMP(r->at, GateVal, 1);
        *one = x;
        return t->values ? read_of_parts(t, one, at) : (Expr){.kind = EXPR_NOTHING, .at = at};
    }
    GateVal *v = TEAR_TEMP(r->at, GateVal, t->values);
    for (uint32_t i = 0; i < t->values; i++)
    {
        const int ty = type_part(t, i);
        v[i] =
            where.kind == GATE_REF ? gate_load(r->g, ty, where, type_up(t, i)) : gate_number(ty, 0);
    }
    return read_of_parts(t, v, at);
}

// The error of a call goes to who binds it, or up. What gives only an error gives it as its value.
static Expr or_error(Reader *r, const Face *f, GateVal error, Expr e, Expr *caught, uint32_t at)
{
    GateVal *v = TEAR_TEMP(r->at, GateVal, 1);
    *v = error;
    const Expr is = read_of_parts(&type_error, v, at);
    if (f->gives->kind == TYPE_NOTHING)
    {
        return is;
    }
    if (caught)
    {
        *caught = is;
        return e;
    }
    read_goes_up(r, error, at, 0);
    return e;
}

// What stops in there is an error here too. It is not read yet: who puts the program together sees
// if it may be (main.c).
static void catches(Reader *r, uint64_t who, const TearTape *copied, uint32_t at)
{
    for (uint32_t i = 0; copied && i < copied->n; i++)
    {
        if (copied->line[i].op == OP_SITE)
        {
            read_not_yet(r, "a stop that a name receives");
        }
    }
    if (copied)
    {
        return;
    }
    if (r->ncatches == r->catches_cap)
    {
        r->catches_cap = r->catches_cap ? r->catches_cap * 2 : 8;
        Caught *more = TEAR_TEMP(r->at, Caught, r->catches_cap);
        if (r->ncatches)
        {
            memcpy(more, r->catches, r->ncatches * sizeof *more);
        }
        r->catches = more;
    }
    r->catches[r->ncatches++] = (Caught){who, at};
}

Expr read_called(Reader *r, const Type *is, const Face *f, GateVal *v, uint32_t n, uint32_t at)
{
    Gate *g = r->g;
    Expr *caught = r->caught;
    r->caught = NULL;
    const TearTape *t = NULL;
    const int ty = f->fails ? TY_U64 : f->gives->ty;
    int writes = 0;
    const GateVal nothing = ty ? gate_number(ty, 0) : (GateVal){0};
    GateVal where = {0};
    if (r->how == READ_FACE && !f->fails)
    {
        return given_back(r, f->gives, where, nothing, at);
    }
    if (r->how == READ_SHORT) // only who calls nobody is copied
    {
        read_leave(r);
    }
    const uint64_t who = read_who(r, is);
    if (r->how == READ_BODY && who == r->who)
    {
        t = r->same;
        r->calls_itself = 1;
        g->stats.opened += t != NULL;
    }
    else if (r->how == READ_BODY && !(g->without & GATE_NO_COPY))
    {
        t = ((const Short *)tear_ask(r->at, read_strand(r, who), STEP_SHORT))->tape;
    }
    for (uint32_t i = 0; t && i < t->n; i++)
    {
        int op = t->line[i].op;
        writes |= op == OP_STORE || op == OP_STOREX || op == OP_CALL || op == OP_ZERO;
        r->acts |= op == OP_SITE;
        r->ways |= op == OP_JF;
    }
    if (caught && !f->fails) // (it gives none, but it may stop)
    {
        GateVal *none = TEAR_TEMP(r->at, GateVal, 1);
        *none = gate_number(TY_U64, 0);
        *caught = read_of_parts(&type_error, none, at);
    }
    if (caught && r->caught_stops)
    {
        catches(r, who, t, at);
    }
    if (!t || writes)
    {
        r->acts = 1;
        gate_keep_all(g); // it may write what they read
    }
    const uint32_t name = is->at ? is->at : at;
    if (g->dead)
    {
        const Expr e = given_back(r, f->gives, where, nothing, at);
        return f->fails ? or_error(r, f, nothing, e, caught, name) : e;
    }
    if (f->gives->values > 1 || (f->fails && f->gives->values)) // it writes them where we say
    {
        const TearRef area = gate_area(g, (type_size(f->gives) + 7) & ~7u);
        if (caught) // (if there is an error it writes nothing)
        {
            gate_zero(g, area);
        }
        where = gate_address(g, area, 0);
        v[n++] = where;
    }
    GateVal x = t ? gate_copy(g, t, v) : gate_call(g, ty, who, v, n);
    if (f->fails && !caught)
    {
        const Expr e = or_error(r, f, x, (Expr){0}, NULL, name);
        return e.kind == EXPR_PARTS ? e : given_back(r, f->gives, where, x, at);
    }
    const Expr e = given_back(r, f->gives, where, x, at);
    return f->fails ? or_error(r, f, x, e, caught, name) : e;
}

static Expr type_argument(Reader *r) // for a `T: type`
{
    Expr e = {.kind = EXPR_NOTHING, .at = r->s.at};
    const Type *t = read_type(r);
    if (!t)
    {
        read_not_yet(r, "this type");
    }
    e.t = type_type(r->at, t);
    return e;
}

// `&x` of a name that may not change goes only to who reads through it.
static void fixed(Reader *r, const Expr *e, const Face *face, const Param *p, const Type *f)
{
    if (!e->fixed)
    {
        return;
    }
    uint64_t hash;
    uint32_t len;
    const char *x = r->s.text + e->fixed, *name = strand_name(r->p, f, &len),
               *h = r->s.text + p->at;
    const int n = (int)scan_name(x, &hash);
    if (p->written)
    {
        read_wrong(
            r, e->at,
            "'%.*s' is immutable (bound with `%.*s := ...`), and '%.*s' asks for a reference "
            "that writes (its parameter '%.*s' is type-first, `*T %.*s`): declare it "
            "type-first, `T %.*s = ...`, or the parameter name-first, `%.*s: *T`",
            n, x, n, x, (int)len, name, (int)p->len, h, (int)p->len, h, n, x, (int)p->len, h);
    }
    if (type_views(face->gives))
    {
        read_not_yet(r, "a reference that may come back, to a name that does not change");
    }
}

// What goes for the argument e: its values, to `to`.
static uint32_t values(Reader *r, Expr e, const Face *face, uint32_t i, const Type *f, GateVal *to)
{
    const Param *p = &face->param[i];
    const Type *t = p->t;
    switch (t->kind)
    {
    case TYPE_TYPE:
        return 0;
    case TYPE_FUNCTION:
        if (t->values)
        {
            memcpy(to, e.part, t->values * sizeof *to);
        }
        return t->values;
    case TYPE_ARRAY:
        if (e.kind == EXPR_ARRAY && e.a.count == t->count && e.a.ty == t->of->ty)
        {
            r->acts |= e.a.promise != 0;
            *to = read_where(r, gate_kept(r->g, e.a).place);
            return 1;
        }
        if (e.kind == EXPR_PLACE && type_same(e.t, t))
        {
            r->acts = 1;
            *to = read_address(r, &e);
            return 1;
        }
        break;
    case TYPE_STRUCT:
    case TYPE_UNION:
        if (p->place)
        {
            if (e.kind != EXPR_PLACE || e.place.at.kind == GATE_NOTHING)
            {
                e = read_area(r, t, read_parts_as(r, e, t, GOES_FIRST, e.at));
            }
            r->acts = 1;
            *to = read_address(r, &e);
            return 1;
        }
        // fallthrough
    case TYPE_REF:
        fixed(r, &e, face, p, f);
        // fallthrough
    case TYPE_SLICE:
    case TYPE_ERROR:
        if (read_goes(&e, t))
        {
            memcpy(to, read_parts_as(r, e, t, GOES_FIRST, e.at), t->values * sizeof *to);
            return t->values;
        }
        break;
    default:
        break;
    }
    *to = number_argument(r, e, p, i + 1, f);
    return 1;
}

// What a call does not say, and the parameter does: `step: u64 = 1`.
static Expr first_value(Reader *r, const Param *p)
{
    const Scan here = r->s;
    scan_from(&r->s, p->first);
    Expr e = read_expr_for(r, READ_ONE, p->t);
    r->s = here;
    return e;
}

static uint32_t goes(const Param *p) // how many values go for it
{
    return p->place ? 1 : p->t->values;
}

// alone: nothing is written after f: what is given is all.
static Expr called(Reader *r, const Expr *f, uint32_t open_at, const Expr *given, int alone)
{
    const int many = f->t && !f->t->at && !f->t->code && r->p->item[f->t->item].next;
    const Face *face = f->t && !many ? read_face_of(r, f->t) : NULL;
    const int open = !face || face->open;
    uint32_t np = face ? face->np : many ? 0 : f->l->np;
    Expr is = *f;
    Type that;
    Args k = {0};
    uint32_t n = 0, nv = 0, sees = 0;
    Expr *caught = r->caught;
    const Type *want = r->want;
    r->caught = NULL;
    int late = 0; // the value of a `self` is read after the arguments: they may change it
    GateVal few[16], *v = few;
    for (uint32_t i = 0; !open && i < np; i++)
    {
        nv += goes(&face->param[i]);
    }
    if (!open)
    {
        nv += is.t->values + 1;
        v = nv > 16 ? TEAR_TEMP(r->at, GateVal, nv) : few;
        nv = 0;
    }
    r->paren++;
    for (; (given && !n) || (!alone && r->s.kind != ')'); n++)
    {
        Expr e = given && !n                             ? *given
                 : face && n < np && face->param[n].type ? type_argument(r)
                                                         : one(r, want_of(face, n));
        const uint32_t its =
            e.kind == EXPR_PLACE && e.place.block > e.sees ? e.place.block : e.sees;
        sees = its > sees ? its : sees;
        if (open)
        {
            add(r, &k, e);
        }
        else if (given && !n && e.kind == EXPR_PLACE && !face->param[0].place)
        {
            late = 1;
            nv = goes(&face->param[0]);
        }
        else if (n < np)
        {
            nv += values(r, e, face, n, is.t, v + nv);
        }
        if (r->s.kind != ')' && (n || !given) && !alone)
        {
            read_expect(r, ',');
        }
    }
    r->paren--;
    if (!alone)
    {
        scan_next(&r->s);
    }
    if (late)
    {
        values(r, *given, face, 0, is.t, v);
    }
    if (many)
    {
        that = (Type){.kind = TYPE_FUNCTION, .item = chosen(r, f, f->t->item, &k)};
        is.t = &that;
        face = read_face_of(r, is.t);
        np = face->np;
    }
    if (!face && n == np)
    {
        const Type **t = TEAR_TEMP(r->at, const Type *, n + 1);
        for (uint32_t i = 0; i < n; i++)
        {
            t[i] = k.arg[i].kind == EXPR_NUMBER ? type_plain(TY_I32) : type_given(r, &k.arg[i]);
            if (!t[i] || t[i]->kind == TYPE_FUNCTION || t[i]->kind == TYPE_NOTHING ||
                t[i]->kind == TYPE_TYPE)
            {
                read_not_yet(r, "a literal that takes this");
            }
        }
        read_literal_made(r, &is, t);
        face = read_face_of(r, is.t);
    }
    if (n != np && !face)
    {
        read_not_yet(r, "a literal with other arguments");
    }
    if (!takes(face, n))
    {
        how_many(r, &is, face, n);
    }
    for (; n < np; n++)
    {
        Expr e = first_value(r, &face->param[n]);
        if (open)
        {
            add(r, &k, e);
        }
        else
        {
            nv += values(r, e, face, n, is.t, v + nv);
        }
    }
    if (open)
    {
        if (face->open)
        {
            is.t = made_for(r, &is, face, &k);
            face = read_face_of(r, is.t);
        }
        for (uint32_t i = 0; i < np; i++)
        {
            nv += goes(&face->param[i]);
        }
        v = TEAR_TEMP(r->at, GateVal, nv + is.t->values + 2);
        nv = 0;
        for (uint32_t i = 0; i < np; i++)
        {
            nv += values(r, k.arg[i], face, i, is.t, v + nv);
        }
    }
    read_function_parts(r, &is);
    for (uint32_t i = 0; i < is.t->values; i++)
    {
        v[nv++] = is.part[i];
    }
    const Type *gives = face->gives;
    if (gives->kind == TYPE_UNION && gives->item == NO_ITEM && gives->narg == 2 &&
        !type_same(want, gives) &&
        (gives->arg[0]->kind == TYPE_NOTHING || gives->arg[1]->kind == TYPE_NOTHING) &&
        !(r->s.kind == '.' && r->s.p[0] == '('))
    {
        uint32_t len;
        const char *name = strand_name(r->p, is.t, &len);
        read_wrong(r, f->at,
                   "'%.*s' gives a value or nil, and nothing here takes its nil: take it where it "
                   "is called, `%.*s(...).(nil: ...)`, or return it from a function that says `, "
                   "nil` too",
                   (int)len, name, (int)len, name);
    }
    const int arms =
        face->fails && face->gives->kind != TYPE_NOTHING && !alone && read_takes_arms(r);
    Expr *failed = arms ? TEAR_TEMP(r->at, Expr, 1) : NULL;
    r->caught = arms ? failed : caught;
    r->caught_stops = !arms;
    r->caught_at = r->s.at;
    Expr back = read_called(r, is.t, face, v, nv, f->at);
    if (arms)
    {
        r->failed = failed;
        r->failed_to = caught;
        r->failed_at = r->s.at;
        failed->at = f->at;
    }
    back.at = open_at;
    sees = is.sees > sees ? is.sees : sees;
    back.sees = type_views(face->gives) ? sees : 0;
    return back;
}

Expr read_method(Reader *r, uint32_t item, Expr self, const Scan *name, int alone)
{
    const Type is = {.kind = TYPE_FUNCTION, .item = item};
    const Expr f = {.kind = EXPR_FUNCTION, .at = name->at, .len = name->len, .t = &is};
    return called(r, &f, name->at, &self, alone);
}

Expr read_call(Reader *r, const Expr *f, uint32_t open_at)
{
    return called(r, f, open_at, NULL, 0);
}

// The name is of a function, or of one that std gives.
int read_is_called(const Reader *r, uint64_t name)
{
    const Name *n = read_name(r, name);
    uint32_t item = n ? UINT32_MAX : program_find(r->p, name);
    return n ? n->kind == IS_FUNCTION
             : item != UINT32_MAX &&
                   (r->p->item[item].kind == ITEM_FUNCTION || r->p->item[item].kind == ITEM_STD);
}

Expr read_stage_call(Reader *r, Expr e, int alone)
{
    const Scan name = r->s;
    const Name *n = read_name(r, name.hash);
    uint32_t item = n ? UINT32_MAX : program_find(r->p, name.hash);
    Expr f = {.kind = EXPR_NOTHING};
    const Type is = {.kind = TYPE_FUNCTION, .item = item};
    read_made(r, &e);
    if (n)
    {
        f = read_loaded(r, read_name_value(r, n, name.at, name.len));
    }
    else if (item != UINT32_MAX && r->p->item[item].kind == ITEM_FUNCTION)
    {
        f = (Expr){.kind = EXPR_FUNCTION, .at = name.at, .len = name.len};
        f.t = &is;
    }
    else if (read_is_std(r, STD_PRINT))
    {
        if (r->how == READ_SHORT)
        {
            read_leave(r);
        }
        scan_next(&r->s);
        r->acts = 1;
        read_print(r, &e);
        if (!read_accept(r, ')'))
        {
            read_not_yet(r, "a stage that prints more");
        }
        return (Expr){.kind = EXPR_NOTHING, .at = name.at};
    }
    if (f.kind == EXPR_NOTHING && item == UINT32_MAX)
    {
        read_wrong(r, name.at, "'%.*s' is not declared", (int)name.len, name.text + name.at);
    }
    if (f.kind != EXPR_FUNCTION)
    {
        read_not_yet(r, "this stage");
    }
    scan_next(&r->s);
    if (r->s.kind == ':' && !alone) // `v.(f: a, b)` is f(v, a, b)
    {
        scan_next(&r->s);
    }
    return called(r, &f, name.at, &e, alone);
}
