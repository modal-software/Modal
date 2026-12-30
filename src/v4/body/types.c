// types.c: the types that are written in a text. A type may have a name in it that only who calls
// says (`xs: []T`): then reading it gives nothing, and matching it to a type binds that name.
#include "v4/body/read.h"

#include <stdio.h>
#include <string.h>

int read_is_std(const Reader *r, int which)
{
    uint32_t of = r->s.kind == T_NAME ? program_find(r->p, r->s.hash) : UINT32_MAX;
    return of != UINT32_MAX && r->p->item[of].kind == ITEM_STD && r->p->item[of].which == which;
}

const Type *read_type_word(Reader *r)
{
    if (r->s.kind != T_NAME)
    {
        return NULL;
    }
    const Name *n = r->nname ? read_name(r, r->s.hash) : NULL;
    if (n)
    {
        return n->kind == IS_TYPE ? n->t : NULL;
    }
    const uint32_t of = r->s.type ? UINT32_MAX : program_find(r->p, r->s.hash);
    if (of != UINT32_MAX &&
        (r->p->item[of].kind == ITEM_NAMED || r->p->item[of].kind == ITEM_STRUCT))
    {
        return read_face(r, of)->gives;
    }
    return r->s.type                                          ? type_plain(r->s.type)
           : of == UINT32_MAX && read_word_is(&r->s, "error") ? &type_error
                                                              : NULL;
}

// `T`, that std declares, or `K: type` of the program: who calls says which type it is.
// Or it is the `T: type` of the function, where no call is told of.
static int is_variable(const Reader *r)
{
    const Name *n = read_name(r, r->s.hash);
    if (n)
    {
        return n->kind == IS_TYPE && !n->t;
    }
    uint32_t of = program_find(r->p, r->s.hash);
    return of != UINT32_MAX && (r->p->item[of].kind == ITEM_TYPE ||
                                (r->p->item[of].kind == ITEM_STD && r->p->item[of].which == STD_T));
}

static const Type *not_known(Reader *r) // of the word in hand, to after it
{
    r->open = 1;
    r->unbound = r->s.hash;
    r->unbound_at = r->s.at;
    scan_next(&r->s);
    return NULL;
}

static uint32_t length(Reader *r) // of `[n]`, from the n to after the `]`
{
    Scan *s = &r->s;
    uint64_t n = s->number;
    if (s->kind == T_NAME)
    {
        uint32_t of = read_name(r, s->hash) ? UINT32_MAX : program_find(r->p, s->hash);
        if (of == UINT32_MAX || r->p->item[of].kind != ITEM_CONSTANT)
        {
            read_not_yet(r, "this length");
        }
        const Face *f = read_face(r, of);
        n = f->value > 0 && f->value <= UINT32_MAX ? (uint64_t)f->value : 0;
    }
    else if (s->kind != T_NUMBER)
    {
        read_not_yet(r, "this length");
    }
    if (!n || n > 16777216)
    {
        read_wrong(r, s->at,
                   "an array's length is a number known now, from 1 to 16777216 (a literal, a "
                   "module-level constant, or `xs.len` of a parameter `xs: []T`)");
    }
    scan_next(s);
    read_expect(r, ']');
    return (uint32_t)n;
}

uint32_t read_signature(Reader *r, const Type **arg, uint32_t most)
{
    uint32_t n = 0;
    while (r->s.kind != ')')
    {
        const Type *t = read_type(r);
        if (n == most)
        {
            read_not_yet(r, "a function of so many parameters");
        }
        arg[n++] = t;
        if (r->s.kind != ')')
        {
            read_expect(r, ',');
        }
    }
    scan_next(&r->s);
    return n;
}

static const Type *function(Reader *r) // `function(T): U`, from its `(`: who calls gives it
{
    const Type *arg[16];
    read_expect(r, '(');
    read_signature(r, arg, 16);
    if (r->s.kind == ':' && !r->s.line)
    {
        scan_next(&r->s);
        read_type(r);
    }
    r->open = 1;
    r->unbound = 0;
    return NULL;
}

static int is_function(const Reader *r)
{
    return r->s.len == 8 && !memcmp(r->s.text + r->s.at, "function", 8);
}

static uint32_t struct_word(const Reader *r) // the struct that the word in hand names, not asked
{
    const uint32_t of =
        r->s.kind != T_NAME || read_name(r, r->s.hash) ? UINT32_MAX : program_find(r->p, r->s.hash);
    return of != UINT32_MAX && r->p->item[of].kind == ITEM_STRUCT ? of : UINT32_MAX;
}

const Type *read_ref_of(Reader *r, const Type *t)
{
    return t->of ? t->of : read_face(r, t->item)->gives;
}

const Type *read_type(Reader *r)
{
    Scan *s = &r->s;
    if (s->kind == '*')
    {
        scan_next(s);
        if (s->kind == '[' && s->p[0] == '.')
        {
            const Type *t = read_type(r);
            return t ? type_slice(r->at, t->of, 1) : NULL;
        }
        const uint32_t of = struct_word(r);
        if (of != UINT32_MAX)
        {
            scan_next(s);
            return type_ref_struct(r->at, of);
        }
        const Type *t = read_type(r);
        if (t && t->kind != TYPE_SCALAR && t->kind != TYPE_ARRAY && t->kind != TYPE_UNION)
        {
            read_not_yet(r, "a reference to this");
        }
        return t ? type_ref(r->at, t) : NULL;
    }
    if (s->kind == '[')
    {
        scan_next(s);
        if (read_accept(r, T_RANGE)) // [..]T
        {
            read_expect(r, ']');
            const Type *of = read_type(r);
            if (of && of->kind != TYPE_SCALAR && of->kind != TYPE_STRUCT && of->kind != TYPE_UNION)
            {
                read_not_yet(r, "a slice of this");
            }
            return of ? type_slice(r->at, of, 0) : NULL;
        }
        if (read_accept(r, ']'))
        {
            if (s->type == TY_U8 && s->kind == T_NAME && read_type_word(r) == type_plain(TY_U8))
            {
                scan_next(s);
                return &type_text;
            }
            read_type(r);
            r->open = 1;
            r->unbound = 0;
            return NULL;
        }
        uint32_t n = length(r);
        const Type *of = read_type(r);
        if (of && of->kind != TYPE_SCALAR && of->kind != TYPE_STRUCT && of->kind != TYPE_UNION)
        {
            read_not_yet(r, "an array of this");
        }
        return of ? type_array(r->at, of, n) : NULL;
    }
    const Type *t = read_type_word(r);
    if (t)
    {
        scan_next(s);
        return t;
    }
    if (s->kind == T_NAME)
    {
        if (is_variable(r))
        {
            return not_known(r);
        }
        if (is_function(r))
        {
            scan_next(s);
            return function(r);
        }
    }
    read_not_yet(r, "this type");
}

// ---- matching -----------------------------------------------------------------------------------

static int match_function(Reader *r, const Type *t)
{
    const Face *f = t->kind == TYPE_FUNCTION ? read_face_of(r, t) : NULL;
    uint32_t n = 0;
    read_expect(r, '(');
    int is = f != NULL;
    for (; r->s.kind != ')'; n++)
    {
        if (is && n < f->np)
        {
            is = read_type_is(r, f->param[n].t);
        }
        else
        {
            read_type(r);
        }
        if (r->s.kind != ')')
        {
            read_expect(r, ',');
        }
    }
    scan_next(&r->s);
    if (r->s.kind == ':' && !r->s.line)
    {
        scan_next(&r->s);
        is = is ? read_type_is(r, f->gives) : (read_type(r), 0);
    }
    return is && n == f->np;
}

int read_type_is(Reader *r, const Type *t)
{
    Scan *s = &r->s;
    if (s->kind == T_NAME && !read_type_word(r))
    {
        if (is_variable(r))
        {
            read_bind(r, s->hash, s->at, IS_TYPE)->t = t;
            scan_next(s);
            return 1;
        }
        if (is_function(r))
        {
            scan_next(s);
            return match_function(r, t);
        }
    }
    if (s->kind == '*' && t->kind == TYPE_SLICE && t->writes)
    {
        scan_next(s);
    }
    if (s->kind == '*' && t->kind == TYPE_REF)
    {
        scan_next(s);
        t = read_ref_of(r, t);
        if (s->kind != '[')
        {
            return read_type_is(r, t);
        }
    }
    if (s->kind == '[' && *s->p == '.' && t->kind == TYPE_ARRAY)
    {
        scan_next(s);
        scan_next(s);
        scan_next(s);
        return read_type_is(r, t->of);
    }
    if (s->kind == '[' && t->kind == TYPE_SLICE)
    {
        const Scan here = *s;
        scan_next(s);
        if (read_accept(r, T_RANGE) || t == &type_text)
        {
            read_accept(r, ']');
            return read_type_is(r, t->of);
        }
        *s = here;
    }
    if (s->kind == '[' && t->kind == TYPE_ARRAY)
    {
        scan_next(s);
        int any = read_accept(r, ']');
        uint32_t n = any ? t->count : length(r);
        return read_type_is(r, t->of) && n == t->count;
    }
    const Type *is = read_type(r);
    return is && type_same(is, t);
}

// ---- for messages -------------------------------------------------------------------------------

typedef struct
{
    char *at;
    size_t n, cap;
} Says;

static void says(Says *b, const char *text, size_t n)
{
    n = n < b->cap - b->n - 1 ? n : b->cap - b->n - 1;
    memcpy(b->at + b->n, text, n);
    b->n += n;
    b->at[b->n] = 0;
}

static void type(Reader *r, Says *b, const Type *t)
{
    char n[16];
    const char *name;
    uint32_t len;
    switch (t->kind)
    {
    case TYPE_NOTHING:
        says(b, "nothing", 7);
        break;
    case TYPE_SCALAR:
        name = t->ty == TY_I32 ? "int" : tear_type_name[t->ty];
        says(b, name, strlen(name));
        break;
    case TYPE_ARRAY:
        says(b, n, (size_t)snprintf(n, sizeof n, "[%u]", t->count));
        type(r, b, t->of);
        break;
    case TYPE_REF:
        says(b, "*", 1);
        if (t->of)
        {
            type(r, b, t->of);
            break;
        }
        // fallthrough
    case TYPE_STRUCT:
        says(b, r->p->text + r->p->item[t->item].name, r->p->item[t->item].len);
        break;
    case TYPE_SLICE:
        says(b, "*", t->writes);
        says(b, t == &type_text ? "[]" : "[..]", t == &type_text ? 2 : 4);
        type(r, b, t->of);
        break;
    case TYPE_TYPE:
        says(b, "type", 4);
        break;
    case TYPE_ERROR:
        says(b, "error", 5);
        break;
    case TYPE_UNION:
        if (t->item != NO_ITEM)
        {
            says(b, r->p->text + r->p->item[t->item].name, r->p->item[t->item].len);
            break;
        }
        for (uint32_t i = 0; i < t->narg; i++)
        {
            says(b, ", ", i ? 2 : 0);
            t->arg[i]->kind == TYPE_NOTHING ? says(b, "nil", 3) : type(r, b, t->arg[i]);
        }
        break;
    case TYPE_FUNCTION:
        name = strand_name(r->p, t, &len);
        says(b, "function ", 9);
        says(b, name, len);
        break;
    }
}

const char *read_type_says(Reader *r, const Type *t)
{
    Says b = {TEAR_TEMP(r->at, char, 200), 0, 200};
    if (!t)
    {
        return "?";
    }
    type(r, &b, t);
    return b.at;
}

const Type *read_expr_type(const Expr *e)
{
    switch (e->kind)
    {
    case EXPR_VALUE:
        return e->t ? e->t : type_plain(e->v.kind == GATE_COMPARE ? TY_BOOL : e->v.ty);
    case EXPR_FUNCTION:
    case EXPR_PARTS:
    case EXPR_PLACE:
        return e->t;
    case EXPR_TEXT:
        return &type_text;
    case EXPR_NOTHING:
        return &type_nothing;
    default:
        return NULL;
    }
}

const char *read_expr_says(Reader *r, const Expr *e)
{
    char *b;
    switch (e->kind)
    {
    case EXPR_NUMBER:
        return "int";
    case EXPR_TEXT:
        return "[]u8";
    case EXPR_ARRAY:
        b = TEAR_TEMP(r->at, char, 32);
        snprintf(b, 32, "[%u]%s", e->a.count, read_type_says(r, type_plain(e->a.ty)));
        return b;
    case EXPR_FUNCTION:
        return e->t ? read_type_says(r, e->t) : "function";
    default:
        return read_type_says(r, read_expr_type(e));
    }
}
