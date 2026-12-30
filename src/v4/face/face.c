// face.c: what an item, or what is made of one, is for those who name it: the types of a function,
// and the type, the length and the value of a variable of the module. It reads what is between a
// name and its body. (A body is read only for a literal of one line, that does not say what it
// gives.)
#include "v4/body/read.h"

#include <string.h>

#define PARAMS_MOST 4096 // (only so that a wrong text does not take all the memory)

typedef struct
{
    Reader *r;
    const Type *is; // the function: what the call says of its parameters
    Param *param;
    uint32_t np, cap;
} Params;

static Param *add(Params *k, uint64_t hash, uint32_t at, uint32_t len)
{
    if (k->np == k->cap)
    {
        k->cap = k->cap ? k->cap * 2 : 8;
        Param *more = TEAR_TEMP(k->r->at, Param, k->cap);
        if (k->np)
        {
            memcpy(more, k->param, k->np * sizeof *more);
        }
        k->param = more;
    }
    for (uint32_t i = 0; i < k->np; i++)
    {
        if (hash && k->param[i].hash == hash)
        {
            read_not_yet(k->r, "two parameters with one name");
        }
    }
    k->param[k->np] = (Param){.hash = hash, .at = at, .len = len};
    return &k->param[k->np++];
}

// What the call says that the parameter i is (NULL: nothing).
static const Type *said(const Params *k, uint32_t i)
{
    return i < k->is->narg ? k->is->arg[i] : NULL;
}

// The type that is written here is that of the parameters from `i` on. To after it.
static void typed(Params *k, uint32_t i)
{
    Reader *r = k->r;
    const Scan here = r->s;
    int is_type = read_is_std(r, STD_TYPE);
    r->open = is_type;
    const Type *t = is_type ? NULL : read_type(r);
    if (is_type)
    {
        scan_next(&r->s);
    }
    const Scan after = r->s;
    for (; i < k->np; i++)
    {
        Param *p = &k->param[i];
        p->type_at = here.at;
        p->open = (uint8_t)(r->open != 0);
        p->type = (uint8_t)is_type;
        p->t = p->open ? said(k, i) : t;
        if (here.kind == T_NAME && p->hash == here.hash && !is_type)
        {
            r->s = here;
            read_not_yet(r, "a parameter that comes from the context");
        }
        if (is_type)
        {
            read_bind(r, p->hash, p->at, IS_TYPE)->t = p->t ? p->t->of : NULL;
            continue;
        }
        if (!p->t || !p->open)
        {
            continue;
        }
        r->s = here;
        if (!read_type_is(r, p->t))
        {
            tear_fail(r->at, "a function was made for a type that is not of its parameter");
        }
        r->s = after;
        r->open = 1;
    }
}

static void not_typed(Params *k, uint32_t i) // `(x, y): x + y`: the call says the types
{
    for (; i < k->np; i++)
    {
        k->param[i].open = 1;
        k->param[i].t = said(k, i);
    }
}

static int is_pattern(const Scan *at)
{
    Scan s = *at;
    if (s.kind == '-')
    {
        scan_next(&s);
        return s.kind == T_NUMBER;
    }
    return s.kind == T_NUMBER || s.kind == T_TEXT ||
           (s.kind == T_NAME && ((s.len == 4 && !memcmp(s.text + s.at, "true", 4)) ||
                                 (s.len == 5 && !memcmp(s.text + s.at, "false", 5))));
}

static void over_one(Scan *s) // a number, a text or a name, and a `-` before it
{
    if (s->kind == '-')
    {
        scan_next(s);
    }
    scan_next(s);
}

// `u8 0`, `u8 1..4`, `10..`: a parameter with no name, that takes only these values.
static void pattern(Params *k, Param *p)
{
    Scan *s = &k->r->s;
    p->pattern = s->at;
    over_one(s);
    if (s->kind == T_RANGE)
    {
        scan_next(s);
        if (is_pattern(s))
        {
            over_one(s);
        }
    }
}

// Has the parameter in hand its type before its name? (Else it is `x: T`, `x, y: T`, or `x`.)
static int type_first(const Scan *at)
{
    Scan s = *at;
    if (s.kind == '*' || s.kind == '[')
    {
        return 1;
    }
    if (s.kind != T_NAME)
    {
        return 0;
    }
    scan_next(&s);
    return !s.line && (s.kind == T_NAME || s.kind == '.' || s.kind == '(' || is_pattern(&s));
}

static void first_value(Params *k, uint32_t from) // `= 1`: for a call that does not say it
{
    Reader *r = k->r;
    const uint32_t sign = r->s.at;
    if (!read_accept(r, '='))
    {
        if (from && k->param[from - 1].first)
        {
            const Param *p = &k->param[k->np - 1];
            read_wrong(r, p->at,
                       "'%.*s' comes after a parameter with a default, so it needs one too",
                       (int)p->len, r->s.text + p->at);
        }
        return;
    }
    if (k->np - from > 1)
    {
        read_wrong(r, sign, "a default is one parameter's: give the names their own types");
    }
    if (!is_pattern(&r->s))
    {
        read_wrong(r, r->s.at,
                   "a parameter's default is a literal (`u64 i = 4`, `[]u8 sep = \", \"`): a value "
                   "computed at each call is an argument");
    }
    k->param[from].first = r->s.at;
    over_one(&r->s);
}

// `u32 a, b`: names alone after it take its type too. But in `u32 a, b, c: u8` they could take two.
static void same_type(Params *k, Scan type)
{
    Reader *r = k->r;
    Scan *s = &r->s, t = *s;
    const uint32_t from = k->np;
    while (t.kind == ',')
    {
        Scan name = t;
        scan_next(&name);
        t = name;
        scan_next(&t);
        if (name.kind != T_NAME || (t.kind != ',' && t.kind != ')' && t.kind != ':' &&
                                    t.kind != '}' && (!t.line || t.kind != T_NAME)))
        {
            break;
        }
        if (t.kind == ':' && k->np == from)
        {
            return; // `u32 a, b: u8`
        }
        if (t.kind == ':')
        {
            const Param *p = &k->param[from];
            read_wrong(r, p->at,
                       "'%.*s' could take the type before it or the one after: write its type (`T "
                       "%.*s` or `%.*s: T`)",
                       (int)p->len, s->text + p->at, (int)p->len, s->text + p->at, (int)p->len,
                       s->text + p->at);
        }
        add(k, name.hash, name.at, name.len)->written = 1;
        *s = t;
    }
    if (k->np > from)
    {
        t = *s;
        *s = type;
        typed(k, from);
        *s = t;
    }
}

static void self(Params *k) // `self`, with no type: it is of the struct around the method
{
    Reader *r = k->r;
    k->param[0].t = read_face(r, program_find(r->p, r->p->item[k->is->item].of))->gives;
}

// Those of a function, or the fields of a struct: from after the bracket to after `close`, that
// ends them.
static void parameters(Params *k, uint32_t close)
{
    Reader *r = k->r;
    Scan *s = &r->s;
    uint32_t method = k->is->item + 1; // (those of a struct are after it)
    while (s->kind != close)
    {
        const uint32_t from = k->np;
        for (; close == '}' && method < r->p->nitem && r->p->item[method].from < s->at; method++)
        {
        }
        if (close == '}' && method < r->p->nitem && r->p->item[method].from == s->at)
        {
            const Item *it = &r->p->item[method];
            scan_from(s, it->end + !it->line);
            read_accept(r, ',');
            continue;
        }
        if (k->np > PARAMS_MOST)
        {
            read_not_yet(r, "so many parameters");
        }
        if (k->is->at && is_pattern(s)) // of a literal: the call says the type
        {
            pattern(k, add(k, 0, s->at, 0));
            not_typed(k, from);
        }
        else if (type_first(s))
        {
            const Scan first = *s;
            scan_over_type(s);
            const Scan name = *s;
            const int is = is_pattern(s);
            if (close == '}' && (s->line || s->kind == ',' || s->kind == '}')) // it has no name
            {
                *s = first;
                add(k, 0, s->at, 0);
                typed(k, from);
                read_accept(r, ',');
                continue;
            }
            if (!is && s->kind != T_NAME)
            {
                read_not_yet(r, "this parameter");
            }
            add(k, is ? 0 : name.hash, name.at, is ? 0 : name.len)->written = 1;
            *s = first;
            typed(k, from);
            if (s->at != name.at)
            {
                read_not_yet(r, "this parameter");
            }
            if (is)
            {
                pattern(k, &k->param[from]);
            }
            else
            {
                scan_next(s);
                first_value(k, from);
                same_type(k, first);
            }
        }
        else
        {
            for (;;) // x: T, or x, y: T, or x, y
            {
                if (s->kind != T_NAME)
                {
                    read_not_yet(r, "this parameter");
                }
                add(k, s->hash, s->at, s->len);
                scan_next(s);
                if (s->kind != ',')
                {
                    break;
                }
                if (!from && k->np == 1 && r->p->item[k->is->item].of)
                {
                    self(k);
                    break;
                }
                scan_next(s);
            }
            if (k->param[from].t)
            {
                read_accept(r, ',');
                continue;
            }
            if (k->is->at && s->kind == ')')
            {
                not_typed(k, from);
                break;
            }
            if (!from && k->np == 1 && s->kind == ')' && r->p->item[k->is->item].of)
            {
                self(k);
                break;
            }
            read_expect(r, ':');
            typed(k, from);
            first_value(k, from);
        }
        if (s->kind != close && !(close == '}' && s->line))
        {
            read_expect(r, ',');
        }
    }
    if (close == ')')
    {
        scan_next(s);
    }
}

// May the method change what `self` is, or be told that it changed? If not, its value goes.
static int keeps_self(const Reader *r, uint32_t body, uint32_t end)
{
    Scan s = {.text = r->s.text};
    for (scan_from(&s, body); s.at < end && s.kind != T_END; scan_next(&s))
    {
        if (s.kind == '=' || s.kind == '&' || (s.kind == '.' && *s.p == '(') ||
            (s.kind == T_NAME && *s.p == '(' && !s.type))
        {
            return 0;
        }
    }
    return 1;
}

static const Type *given(Reader *r) // the type of what it gives. NULL: the call says it
{
    if (r->s.len == 3 && !memcmp(r->s.text + r->s.at, "nil", 3))
    {
        scan_next(&r->s);
        return &type_nothing;
    }
    if (r->p->item[r->self].of && r->s.len == 4 && !memcmp(r->s.text + r->s.at, "self", 4))
    {
        scan_next(&r->s);
        return type_ref_struct(r->at, program_find(r->p, r->p->item[r->self].of));
    }
    return read_type(r);
}

// `T {`, after the `:` of a literal: it is a type, and not what a line gives.
static int type_and_body(const Reader *r)
{
    Scan s = r->s;
    while (s.kind == '*' || s.kind == '[' || s.kind == ']' || s.kind == T_RANGE)
    {
        scan_next(&s);
    }
    if (s.kind != T_NAME)
    {
        return 0;
    }
    scan_next(&s);
    return s.kind == '{' && !s.line;
}

// From after its parameters: what it gives, and where its body is.
static void rest(Reader *r, int literal, Face *f)
{
    Scan *s = &r->s;
    int sign = read_accept(r, ':');
    if (literal && sign && s->kind != '{' && !type_and_body(r))
    {
        f->line = 1;
        f->body = s->at;
        return;
    }
    f->gives = &type_nothing;
    if (s->kind != '{')
    {
        int fails = 0;
        f->gives = read_sides(r, given(r), &fails);
        f->fails = (uint8_t)fails;
    }
    if (s->kind != '{')
    {
        read_not_yet(r, "a function like this");
    }
    f->body = s->at + 1;
}

static void type_names(Reader *r, Face *f)
{
    TypeReads *k = NULL;
    for (uint32_t i = 0; i < r->nname; i++)
    {
        const Name *n = &r->name[i];
        if (n->kind == IS_TYPE && n->t)
        {
            k = k ? k : TEAR_KEEP(r->at, TypeReads, r->nname);
            k[f->ntype++] = (TypeReads){n->hash, n->at, n->t};
        }
    }
    f->type = k;
}

static void of_function(Reader *r, const Type *is, Face *f)
{
    Params k = {.r = r, .is = is};
    const Item *it = &r->p->item[is->item];
    scan_from(&r->s, is->at ? is->at : it->open);
    if (is->at && r->s.kind == T_NAME) // x: x + 1
    {
        add(&k, r->s.hash, r->s.at, r->s.len);
        not_typed(&k, 0);
        scan_next(&r->s);
    }
    else
    {
        if (is->at)
        {
            scan_next(&r->s);
        }
        parameters(&k, ')');
    }
    if (it->of && !is->at)
    {
        const Type *t = k.param[0].t;
        if (!t || (t->kind != TYPE_STRUCT && t->kind != TYPE_UNION))
        {
            read_wrong(
                r, it->name,
                "the type of `self` must be this module or a struct declared in this file: a "
                "method can only be attached to a type of its own domain");
        }
        k.param[0].place = t->memory || !keeps_self(r, it->body, it->end);
    }
    f->np = k.np;
    f->param = k.np ? memcpy(TEAR_KEEP(r->at, Param, k.np), k.param, k.np * sizeof *k.param) : NULL;
    for (uint32_t i = 0; i < k.np; i++)
    {
        f->open |= !k.param[i].t;
        f->patterns |= k.param[i].pattern != 0;
        f->least = k.param[i].first ? f->least : i + 1;
    }
    type_names(r, f);
    if (is->at || it->literal)
    {
        rest(r, 1, f);
        if (f->line)
        {
            r->how = READ_FACE;
            gate_open(r->g, r->at, 0, r);
            r->g->dead = 1;
            read_names(r, is, f);
            f->gives = read_line_type(r, f->body);
        }
        return;
    }
    f->line = it->line;
    f->body = it->body;
    if (it->type_first)
    {
        scan_from(&r->s, it->from);
        f->gives = given(r);
    }
    else
    {
        rest(r, 0, f);
    }
}

static void of_variable(Reader *r, const Item *it, Face *f)
{
    scan_from(&r->s, it->from);
    int typed = r->s.kind == '[' || r->s.kind == '*' || it->kind == ITEM_VARIABLE;
    if (!typed)
    {
        scan_next(&r->s);
        typed = read_accept(r, ':');
    }
    if (typed)
    {
        f->gives = read_type(r);
        if (!f->gives)
        {
            read_not_yet(r, "this type");
        }
    }
    if (!it->open) // it begins at zero
    {
        return;
    }
    scan_from(&r->s, it->open);
    if (f->gives && r->s.kind == '{' && *r->s.p == '}') // the same
    {
        return;
    }
    if (f->gives && f->gives->kind == TYPE_ARRAY)
    {
        read_not_yet(r, "an array with its first values");
    }
    read_module_value(r, it, f);
}

static void of_struct(Reader *r, uint32_t item, Face *f)
{
    const Type none = {.kind = TYPE_FUNCTION, .item = item};
    Params k = {.r = r, .is = &none};
    scan_from(&r->s, r->p->item[item].open);
    parameters(&k, '}');
    TypeField *field = TEAR_KEEP(r->at, TypeField, k.np + 1);
    uint32_t values = 0;
    for (uint32_t i = 0; i < k.np; i++)
    {
        const Param *p = &k.param[i];
        if (!p->t || p->first || p->pattern)
        {
            r->s.at = p->at;
            read_not_yet(r, "a field like this");
        }
        field[i] = (TypeField){.hash = p->hash, .at = p->at, .len = p->len, .t = p->t};
        field[i].fixed = p->len && !p->written;
        values += p->t->kind == TYPE_ARRAY ? p->t->count * p->t->of->values : p->t->values;
    }
    if (!values || values > 64)
    {
        r->s.at = r->p->item[item].open;
        read_not_yet(r, "a struct of so many values, or none");
    }
    f->gives = type_struct(r->at, item, field, k.np);
}

const Type *type_of_item(TearAt *a, uint32_t item)
{
    const Face *f = tear_ask(a, tear_numbered(a, item), STEP_FACE);
    if (!f->gives)
    {
        tear_fail(a, "a function was made for a struct that is wrong");
    }
    return f->gives;
}

const Face *face_step(TearAt *a, const Program *p, TearStrand *s)
{
    const Type *is = strand_type(a, p, s);
    const Item *it = &p->item[is->item];
    Face *f = TEAR_KEEP(a, Face, 1);
    Reader r;
    Gate g;
    memset(f, 0, sizeof *f);
    reader_begin(&r, a, p, &g, is->at ? READ_FACE : READ_VALUE);
    r.self = is->item;
    r.face = f;
    if (setjmp(r.out))
    {
        f->fault = r.fault;
        return f;
    }
    if (is->at || it->kind == ITEM_FUNCTION)
    {
        for (uint32_t i = 0; i < is->nreads; i++) // the names of types, that parameters may say
        {
            if (is->reads[i].t->kind == TYPE_TYPE && !is->reads[i].at)
            {
                read_bind(&r, is->reads[i].hash, 0, IS_TYPE)->t = is->reads[i].t->of;
            }
        }
        r.block = ++r.blocks;
        of_function(&r, is, f);
    }
    else if (it->kind == ITEM_STRUCT)
    {
        of_struct(&r, is->item, f);
    }
    else if (it->kind == ITEM_NAMED)
    {
        scan_from(&r.s, it->open);
        f->gives = read_sides(&r, read_type(&r), NULL);
        if (f->gives && f->gives->kind == TYPE_UNION && f->gives->item == NO_ITEM)
        {
            f->gives = type_union(a, is->item, f->gives->arg, f->gives->narg); // it has a name
        }
        if (!f->gives || (r.s.kind != T_END && r.s.kind != ';' && !r.s.line))
        {
            read_not_yet(&r, "this type");
        }
    }
    else if (it->kind == ITEM_VARIABLE || it->kind == ITEM_CONSTANT)
    {
        of_variable(&r, it, f);
    }
    return f;
}
