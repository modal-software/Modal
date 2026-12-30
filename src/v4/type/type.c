// type.c: see type.h. A code is one byte of what it is, and then what it is made of: numbers of
// four bytes, and codes. All that is made here lives as long as the run.
#include "v4/type/type.h"

#include <string.h>

enum // (a scalar is its number, that is below these)
{
    CODE_NOTHING = 0,
    CODE_ARRAY = 32, // count, of
    CODE_TYPE,       // of
    CODE_SLICE,      // of
    CODE_REF,        // of
    CODE_STRUCT,     // item
    CODE_WRITES,     // of: a slice that writes
    CODE_ITEM,       // item
    CODE_MADE,       // item, narg, (0 or 1, code)...
    CODE_UNION,      // item, how many, code...
    CODE_ERROR,
    CODE_LITERAL, // item, at, nreads, (hash, at, code)..., narg, (0 or 1, code)...
};

#define ONE(name, bits, sign) [TY_##name] = TY_##name,
static const uint8_t scalar_code[TY_COUNT] = {TEAR_TYPES(ONE)};
#undef ONE

static const uint8_t text_code[] = {CODE_SLICE, TY_U8};
const Type type_text = {
    .kind = TYPE_SLICE, .values = 2, .len = 2, .code = text_code, .of = &type_scalar[TY_U8]};
static const uint8_t error_code[] = {CODE_ERROR};
const Type type_error = {
    .kind = TYPE_ERROR, .ty = TY_U64, .values = 1, .len = 1, .code = error_code};
const Type type_nothing = {.kind = TYPE_NOTHING, .len = 1, .code = &scalar_code[TY_NIL]};
#define ONE(name, bits, sign)                                                                      \
    [TY_##name] = {.kind = TYPE_SCALAR,                                                            \
                   .ty = TY_##name,                                                                \
                   .values = 1,                                                                    \
                   .len = 1,                                                                       \
                   .code = &scalar_code[TY_##name]},
const Type type_scalar[TY_COUNT] = {TEAR_TYPES(ONE)};
#undef ONE

int type_same(const Type *a, const Type *b)
{
    return a == b || (a && b && a->len == b->len && !memcmp(a->code, b->code, a->len));
}

static uint8_t *number(uint8_t *to, const void *from, uint32_t n)
{
    memcpy(to, from, n);
    return to + n;
}

static uint8_t *type(uint8_t *to, const Type *t)
{
    return number(to, t->code, t->len);
}

static Type *begun(TearAt *a, TypeKind kind, uint32_t len, uint8_t **code)
{
    Type *t = TEAR_KEEP(a, Type, 1);
    *code = TEAR_KEEP(a, uint8_t, len);
    *t = (Type){.kind = (uint8_t)kind, .len = len, .code = *code};
    return t;
}

const Type *type_array(TearAt *a, const Type *of, uint32_t count)
{
    uint8_t *c;
    Type *t = begun(a, TYPE_ARRAY, 5 + of->len, &c);
    *c = CODE_ARRAY;
    type(number(c + 1, &count, 4), of);
    t->of = of;
    t->count = count;
    t->ty = TY_U64;
    t->values = 1;
    return t;
}

const Type *type_slice(TearAt *a, const Type *of, int writes)
{
    if (!writes && of->kind == TYPE_SCALAR && of->ty == TY_U8)
    {
        return &type_text;
    }
    uint8_t *c;
    Type *t = begun(a, TYPE_SLICE, 1 + of->len, &c);
    *c = writes ? CODE_WRITES : CODE_SLICE;
    t->writes = writes != 0;
    type(c + 1, of);
    t->of = of;
    t->values = 2;
    return t;
}

const Type *type_ref(TearAt *a, const Type *of)
{
    uint8_t *c;
    Type *t = begun(a, TYPE_REF, 1 + of->len, &c);
    *c = CODE_REF;
    type(c + 1, of);
    t->of = of;
    t->ty = TY_U64;
    t->values = 1;
    return t;
}

const Type *type_ref_struct(TearAt *a, uint32_t item)
{
    uint8_t *c;
    Type *t = begun(a, TYPE_REF, 6, &c);
    c[0] = CODE_REF;
    c[1] = CODE_STRUCT;
    number(c + 2, &item, 4);
    t->item = item;
    t->ty = TY_U64;
    t->values = 1;
    return t;
}

uint32_t type_size(const Type *t)
{
    switch (t->kind)
    {
    case TYPE_SCALAR:
        return tear_bits[t->ty] / 8;
    case TYPE_ARRAY:
        return t->count * type_size(t->of);
    case TYPE_STRUCT:
    case TYPE_UNION:
        return t->size;
    default:
        return t->values * 8;
    }
}

static uint32_t align_of(const Type *t)
{
    return t->size                  ? t->align
           : t->kind == TYPE_ARRAY  ? align_of(t->of)
           : t->kind == TYPE_SCALAR ? type_size(t)
                                    : 8;
}

// An array inside a struct goes about with it: each of its elements is one of its values.
static uint32_t values_of(const Type *t)
{
    return t->kind == TYPE_ARRAY ? t->count * values_of(t->of) : t->values;
}

static TypePart *parts(TypePart *to, const Type *t, uint32_t up)
{
    if (t->kind == TYPE_ARRAY)
    {
        for (uint32_t i = 0; i < t->count; i++)
        {
            to = parts(to, t->of, up + i * type_size(t->of));
        }
        return to;
    }
    for (uint32_t i = 0; i < t->values; i++)
    {
        *to++ = (TypePart){(uint8_t)type_part(t, i),
                           up + (t->values > 1 ? (uint32_t)type_up(t, i) : 0)};
    }
    return to;
}

const Type *type_struct(TearAt *a, uint32_t item, TypeField *field, uint32_t n)
{
    uint8_t *c;
    Type *t = begun(a, TYPE_STRUCT, 5, &c);
    *c = CODE_STRUCT;
    number(c + 1, &item, 4);
    t->item = item;
    t->field = field;
    t->nfield = n;
    t->align = 1;
    for (uint32_t i = 0; i < n; i++)
    {
        const uint32_t align = align_of(field[i].t);
        t->align = align > t->align ? align : t->align;
        field[i].up = t->size = (t->size + align - 1) & ~(align - 1);
        field[i].part = t->values;
        t->size += type_size(field[i].t);
        t->values += values_of(field[i].t);
        t->memory |= field[i].t->kind == TYPE_ARRAY || field[i].t->memory;
    }
    t->size = (t->size + t->align - 1) & ~(t->align - 1);
    TypePart *part = TEAR_KEEP(a, TypePart, t->values + 1);
    TypePart *to = part;
    for (uint32_t i = 0; i < n; i++)
    {
        to = parts(to, field[i].t, field[i].up);
    }
    t->part = part;
    t->ty = t->values == 1 ? part[0].ty : 0;
    return t;
}

int type_has_union(const Type *t)
{
    int has = t->kind == TYPE_UNION;
    for (uint32_t i = 0; t->kind == TYPE_STRUCT && !has && i < t->nfield; i++)
    {
        has = type_has_union(t->field[i].t);
    }
    return has;
}

const Type *type_union(TearAt *a, uint32_t item, const Type *const *side, uint32_t n)
{
    static const uint8_t word[] = {[1] = TY_U8, [2] = TY_U16, [4] = TY_U32, [8] = TY_U64};
    uint8_t *c;
    uint32_t len = 9, size = 0;
    const Type **arg = TEAR_KEEP(a, const Type *, n);
    for (uint32_t i = 0; i < n; i++)
    {
        len += side[i]->len;
    }
    Type *t = begun(a, TYPE_UNION, len, &c);
    *c = CODE_UNION;
    c = number(number(c + 1, &item, 4), &n, 4);
    t->align = 1;
    for (uint32_t i = 0; i < n; i++)
    {
        const uint32_t its = type_size(side[i]), align = its ? align_of(side[i]) : 1;
        arg[i] = side[i];
        c = type(c, side[i]);
        t->align = align > t->align ? align : t->align;
        size = its > size ? its : size;
    }
    t->item = item;
    t->arg = arg;
    t->narg = n;
    t->values = 1 + (size + t->align - 1) / t->align;
    t->size = t->values * t->align;
    TypePart *part = TEAR_KEEP(a, TypePart, t->values + 1);
    part[0] = (TypePart){TY_U8, 0};
    for (uint32_t i = 1; i <= t->values; i++) // (one more, that says what a word is)
    {
        part[i] = (TypePart){word[t->align], i * t->align};
    }
    t->part = part;
    t->ty = t->values == 1 ? TY_U8 : 0;
    return t;
}

const Type *type_type(TearAt *a, const Type *of)
{
    uint8_t *c;
    Type *t = begun(a, TYPE_TYPE, 1 + of->len, &c);
    *c = CODE_TYPE;
    type(c + 1, of);
    t->of = of;
    return t;
}

const Type *type_function(TearAt *a, uint32_t item, uint32_t at, const TypeReads *reads,
                          uint32_t nreads, const Type *const *arg, uint32_t narg)
{
    uint8_t *c;
    uint32_t len = 5 + (at ? 8 : 0) + (at || narg ? 4 + narg : 0);
    for (uint32_t i = 0; i < nreads; i++)
    {
        len += 12 + reads[i].t->len;
    }
    for (uint32_t i = 0; i < narg; i++)
    {
        len += arg[i] ? arg[i]->len : 0;
    }
    Type *t = begun(a, TYPE_FUNCTION, len, &c);
    *c = at ? CODE_LITERAL : narg ? CODE_MADE : CODE_ITEM;
    c = number(c + 1, &item, 4);
    t->item = item;
    t->at = at;
    t->narg = narg;
    t->arg = arg;
    t->nreads = nreads;
    t->reads = reads;
    if (at)
    {
        c = number(number(c, &at, 4), &nreads, 4);
        for (uint32_t i = 0; i < nreads; i++)
        {
            c = type(number(number(c, &reads[i].hash, 8), &reads[i].at, 4), reads[i].t);
            t->values += reads[i].t->values;
        }
    }
    if (at || narg)
    {
        c = number(c, &narg, 4);
        for (uint32_t i = 0; i < narg; i++)
        {
            *c++ = arg[i] != NULL;
            c = arg[i] ? type(c, arg[i]) : c;
        }
    }
    return t;
}

// ---- from the code ------------------------------------------------------------------------------

static uint32_t taken(const uint8_t **c)
{
    uint32_t n;
    memcpy(&n, *c, 4);
    *c += 4;
    return n;
}

static const Type *decoded(TearAt *a, const uint8_t **c)
{
    uint32_t what = *(*c)++;
    if (what < CODE_ARRAY)
    {
        return what ? &type_scalar[what] : &type_nothing;
    }
    if (what == CODE_ARRAY)
    {
        uint32_t count = taken(c);
        return type_array(a, decoded(a, c), count);
    }
    if (what == CODE_SLICE || what == CODE_WRITES)
    {
        return type_slice(a, decoded(a, c), what == CODE_WRITES);
    }
    if (what == CODE_TYPE)
    {
        return type_type(a, decoded(a, c));
    }
    if (what == CODE_REF && **c != CODE_STRUCT)
    {
        return type_ref(a, decoded(a, c));
    }
    if (what == CODE_REF)
    {
        ++*c;
        return type_ref_struct(a, taken(c));
    }
    if (what == CODE_STRUCT)
    {
        return type_of_item(a, taken(c));
    }
    if (what == CODE_ERROR)
    {
        return &type_error;
    }
    if (what == CODE_UNION)
    {
        const uint32_t named = taken(c), n = taken(c);
        const Type **side = TEAR_TEMP(a, const Type *, n);
        for (uint32_t i = 0; i < n; i++)
        {
            side[i] = decoded(a, c);
        }
        return type_union(a, named, side, n);
    }
    uint32_t item = taken(c), at = 0, nreads = 0, narg = 0;
    TypeReads *reads = NULL;
    const Type **arg = NULL;
    if (what == CODE_LITERAL)
    {
        at = taken(c);
        nreads = taken(c);
        reads = TEAR_KEEP(a, TypeReads, nreads + 1);
        for (uint32_t i = 0; i < nreads; i++)
        {
            memcpy(&reads[i].hash, *c, 8);
            *c += 8;
            reads[i].at = taken(c);
            reads[i].t = decoded(a, c);
        }
    }
    if (what != CODE_ITEM)
    {
        narg = taken(c);
        arg = TEAR_KEEP(a, const Type *, narg + 1);
        for (uint32_t i = 0; i < narg; i++)
        {
            arg[i] = *(*c)++ ? decoded(a, c) : NULL;
        }
    }
    return type_function(a, item, at, reads, nreads, arg, narg);
}

const Type *type_of_code(TearAt *a, const uint8_t *code)
{
    return decoded(a, &code);
}

void type_code_who(const uint8_t *code, uint32_t *item, uint32_t *at)
{
    memcpy(item, code + 1, 4);
    *at = 0;
    if (*code == CODE_LITERAL)
    {
        memcpy(at, code + 5, 4);
    }
}

TearStrand *type_strand(TearAt *a, const Type *f)
{
    return f->at || f->narg ? tear_child(a, f->code, f->len) : tear_numbered(a, f->item);
}
