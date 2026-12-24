// types.c (v3): see types.h.
#include "v3/sema/types.h"

#include <stdio.h>
#include <string.h>

#define CHECK (&regions[REGION_CHECK])

static uint32_t type_slot(uint8_t kind, uint32_t ref, uint32_t len, uint32_t cap)
{
    // every field equality compares goes into the hash: with (kind, ref) alone, every length of
    // an array of one element type would start in one bucket
    uint64_t h = (uint64_t)ref * 0x9E3779B97F4A7C15ull;
    h ^= ((uint64_t)len + 0x632BE59BD9B4E019ull) * 0xC2B2AE3D27D4EB4Full;
    h ^= (uint64_t)kind * 0x165667B19E3779F9ull;
    h ^= h >> 29;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 32;
    return (uint32_t)h & (cap - 1);
}

static void put(Types *ts, TypeId id)
{
    const Type *t = &ts->types.data[id];
    uint32_t i = type_slot(t->kind, t->ref, t->len, ts->cap);
    while (ts->slots[i])
    {
        i = (i + 1) & (ts->cap - 1);
    }
    ts->slots[i] = id + 1;
}

static void table_make(Types *ts, uint32_t cap)
{
    ts->cap = cap;
    ts->slots = REGION_ZNEW(CHECK, uint32_t, cap);
    put(ts, T_STR);
    for (TypeId t = T__PRIM_COUNT; t < ts->types.len; t++)
    {
        put(ts, t);
    }
}

void types_init(Types *ts)
{
    *ts = (Types){0};
    for (uint32_t k = 0; k < T__PRIM_COUNT; k++)
    {
        VEC_PUSH(CHECK, &ts->types, ((Type){(uint8_t)k, 0, 0})); // a primitive's id is its kind
    }
    ts->types.data[T_STR] = (Type){T_DYN, T_U8, 0}; // []u8 is [..]u8: a fixed id, interned as it
    VEC_PUSH(CHECK, &ts->syms, NULL);
    table_make(ts, 64);
}

void types_fork(Types *ts)
{
    ts->fork = 1;
    ts->own = 0;
    ts->shared_syms = ts->syms.len;
    ts->shared_types = ts->types.len;
}

// The fork's own tables, before the first type it adds.
static void types_own(Types *ts)
{
    if (!ts->fork || ts->own)
    {
        return;
    }
    ts->own = 1;
    uint32_t nt = ts->types.len, ns = ts->syms.len;
    Type *types = REGION_NEW(CHECK, Type, nt * 2);
    Sym **syms = REGION_NEW(CHECK, Sym *, ns * 2);
    uint32_t *slots = REGION_NEW(CHECK, uint32_t, ts->cap);
    memcpy(types, ts->types.data, nt * sizeof(Type));
    memcpy(syms, ts->syms.data, ns * sizeof(Sym *));
    memcpy(slots, ts->slots, ts->cap * sizeof(uint32_t));
    ts->types.data = types;
    ts->types.cap = nt * 2;
    ts->syms.data = syms;
    ts->syms.cap = ns * 2;
    ts->slots = slots;
}

static TypeId intern(Types *ts, TypeKind kind, uint32_t ref, uint32_t len)
{
    if (kind < T__PRIM_COUNT)
    {
        return (TypeId)kind;
    }
    for (uint32_t i = type_slot((uint8_t)kind, ref, len, ts->cap); ts->slots[i];
         i = (i + 1) & (ts->cap - 1))
    {
        const Type *t = &ts->types.data[ts->slots[i] - 1];
        if (t->kind == kind && t->ref == ref && t->len == len)
        {
            return ts->slots[i] - 1;
        }
    }
    types_own(ts);
    TypeId id = ts->types.len;
    VEC_PUSH(CHECK, &ts->types, ((Type){(uint8_t)kind, ref, len}));
    if ((ts->types.len + 1) * 2 > ts->cap)
    {
        table_make(ts, ts->cap * 2);
    }
    else
    {
        put(ts, id);
    }
    return id;
}

void types_take(const Types *ts, TypesLog *log)
{
    uint32_t nt = ts->types.len - ts->shared_types, ns = ts->syms.len - ts->shared_syms;
    *log = (TypesLog){NULL, NULL, nt, ns};
    if (ns)
    {
        log->syms = memcpy(REGION_NEW(CHECK, Sym *, ns), ts->syms.data + ts->shared_syms, ns * sizeof(Sym *));
    }
    if (nt)
    {
        log->types = memcpy(REGION_NEW(CHECK, Type, nt), ts->types.data + ts->shared_types, nt * sizeof(Type));
    }
}

void types_drop(Types *ts)
{
    // (the last one put is the first taken: what was put before it does not lie past its slot)
    for (TypeId id = ts->types.len; id-- > ts->shared_types;)
    {
        const Type *t = &ts->types.data[id];
        uint32_t i = type_slot(t->kind, t->ref, t->len, ts->cap);
        while (ts->slots[i] != id + 1)
        {
            i = (i + 1) & (ts->cap - 1);
        }
        ts->slots[i] = 0;
    }
    ts->types.len = ts->shared_types;
    ts->syms.len = ts->shared_syms;
}

void types_join_start(TypesJoin *j, const TypesLog *log, uint32_t types0, uint32_t syms0, Region *r)
{
    *j = (TypesJoin){.log = log, .types0 = types0, .syms0 = syms0, .same = 1};
    if (log->ntypes)
    {
        j->map = REGION_NEW(r, TypeId, log->ntypes);
    }
    j->syms = (Sym **)log->syms;
}

void types_join_to(Types *ts, TypesJoin *j, uint32_t n)
{
    for (; j->done < n; j->done++)
    {
        const Type *t = &j->log->types[j->done];
        uint32_t ref = t->ref;
        if (t->kind == T_STRUCT || t->kind == T_FUNC || t->kind == T_TYPE)
        {
            if (ref >= j->syms0)
            {
                Sym *s = j->syms[ref - j->syms0];
                if (!s->tref)
                {
                    VEC_PUSH(CHECK, &ts->syms, s);
                    s->tref = ts->syms.len - 1;
                }
                ref = s->tref;
            }
        }
        else
        {
            ref = types_joined(j, ref);
        }
        j->map[j->done] = intern(ts, (TypeKind)t->kind, ref, t->len);
        j->same &= j->map[j->done] == j->types0 + j->done;
    }
}

TypeId type_make(Types *ts, TypeKind kind, uint32_t ref)
{
    return intern(ts, kind, ref, 0);
}

TypeId type_find(const Types *ts, TypeKind kind, uint32_t ref)
{
    if (kind < T__PRIM_COUNT)
    {
        return (TypeId)kind;
    }
    for (uint32_t i = type_slot((uint8_t)kind, ref, 0, ts->cap); ts->slots[i]; i = (i + 1) & (ts->cap - 1))
    {
        const Type *t = &ts->types.data[ts->slots[i] - 1];
        if (t->kind == kind && t->ref == ref && t->len == 0)
        {
            return ts->slots[i] - 1;
        }
    }
    return T_NONE; // not made (yet): the type is a number of this compilation, nothing more
}

TypeId type_array(Types *ts, TypeId elem, uint32_t len)
{
    return intern(ts, T_ARRAY, elem, len);
}

TypeId type_sym(Types *ts, TypeKind kind, Sym *s)
{
    uint32_t ref = s->tref;
    if (!ref && ts->fork) // (the symbol is shared: what the fork calls it stays in the fork)
    {
        for (ref = ts->shared_syms; ref < ts->syms.len && ts->syms.data[ref] != s; ref++)
        {
        }
        if (ref == ts->syms.len)
        {
            types_own(ts);
            VEC_PUSH(CHECK, &ts->syms, s);
        }
    }
    else if (!ref)
    {
        VEC_PUSH(CHECK, &ts->syms, s);
        ref = s->tref = ts->syms.len - 1; // (the entry 0 is empty: a ref is never 0 for a symbol)
    }
    return intern(ts, kind, ref, 0);
}

char *type_str(const Types *ts, TypeId t, char *buf, size_t cap)
{
    static const char *const prims[T__PRIM_COUNT] = {
        [T_NONE] = "?",        [T_VOID] = "nothing", [T_BOOL] = "bool", [T_NIL] = "nil",
        [T_INT_LIT] = "int",   [T_U8] = "u8",        [T_U16] = "u16",   [T_U32] = "u32",
        [T_U64] = "u64",       [T_I8] = "i8",        [T_I16] = "i16",   [T_I32] = "i32",
        [T_I64] = "i64",       [T_INT] = "int",      [T_STR] = "[]u8",  [T_EXTERN] = "external",
        [T_MODULE] = "module", [T_ERROR] = "error",
    };
    size_t n = 0;
    buf[0] = 0;
    for (;;)
    {
        TypeKind k = t == T_STR ? T_STR : type_kind(ts, t); // ([..]u8 is spelled []u8)
        if (k < T__PRIM_COUNT)
        {
            snprintf(buf + n, cap - n, "%s", prims[k]);
            return buf;
        }
        if (k == T_ARRAY)
        {
            n += (size_t)snprintf(buf + n, cap - n, "[%u]", type_len(ts, t));
            t = type_ref(ts, t);
        }
        else if (k == T_PTR || k == T_SLICE || k == T_DYN || k == T_DYN_MUT)
        {
            n += (size_t)snprintf(buf + n, cap - n, "%s",
                                  k == T_PTR       ? "*"
                                  : k == T_DYN     ? "[..]"
                                  : k == T_DYN_MUT ? "*[..]"
                                                   : "[]");
            t = type_ref(ts, t);
        }
        else if (type_ref(ts, t) == 0) // `function(T): U` of no function in particular
        {
            snprintf(buf + n, cap - n, "function");
            return buf;
        }
        else
        {
            const Sym *s = type_symbol(ts, t);
            snprintf(buf + n, cap - n, k == T_FUNC ? "function %.*s" : "%.*s", (int)s->len,
                     s->name);
            return buf;
        }
        if (n >= cap)
        {
            return buf;
        }
    }
}
