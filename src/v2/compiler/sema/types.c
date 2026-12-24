#include "v2/compiler/sema/types.h"
#include "v2/compiler/cx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Interning table: open addressing over (kind, ref, len), holding TypeIds. 0 = empty slot. The
// hash mixes every field equality compares: with (kind, ref) alone, every length of an array of
// one element type started in the same bucket, and N distinct lengths cost N² probes (study,
// appendix: superlinear work).
static uint32_t *type_map;
static size_t type_map_cap;

static size_t type_slot(uint8_t kind, uint32_t ref, uint32_t len, size_t cap)
{
    uint64_t h = (uint64_t)ref * 0x9E3779B97F4A7C15ull;
    h ^= ((uint64_t)len + 0x632BE59BD9B4E019ull) * 0xC2B2AE3D27D4EB4Full;
    h ^= (uint64_t)kind * 0x165667B19E3779F9ull;
    h ^= h >> 29;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 32;
    return (size_t)h & (cap - 1);
}

static void type_map_put(TypeId id)
{
    const Type *t = &cx.types.data[id];
    size_t i = type_slot(t->kind, t->ref, t->len, type_map_cap);
    while (type_map[i])
    {
        i = (i + 1) & (type_map_cap - 1);
    }
    type_map[i] = id;
}

static TypeId type_push(uint8_t kind, uint32_t ref, uint32_t len)
{
    if (cx.types.size == cx.types.cap)
    {
        cx.types.data = (Type *)region_grow_array(REGION_TYPES, cx.types.data, sizeof(Type),
                                                  &cx.types.cap, cx.types.size + 1);
    }
    cx.types.data[cx.types.size] = (Type){kind, ref, len};
    return (TypeId)cx.types.size++;
}

void types_init(void)
{
    for (uint8_t k = 0; k < T__PRIM_COUNT; k++)
    {
        type_push(k, 0, 0); // a primitive's id is its kind
    }
    // []u8 is [..]u8, the slice of bytes: a fixed id, interned as that slice
    cx.types.data[T_STR] = (Type){T_DYN, T_U8, 0};
    type_map_cap = 64;
    type_map = (uint32_t *)arena_alloc(type_map_cap * sizeof(uint32_t));
    memset(type_map, 0, type_map_cap * sizeof(uint32_t));
    type_map_put(T_STR);
}

static TypeId type_intern(TypeKind kind, uint32_t ref, uint32_t len)
{
    if (kind < T__PRIM_COUNT)
    {
        return (TypeId)kind;
    }
    for (size_t i = type_slot((uint8_t)kind, ref, len, type_map_cap); type_map[i];
         i = (i + 1) & (type_map_cap - 1))
    {
        const Type *t = &cx.types.data[type_map[i]];
        if (t->kind == kind && t->ref == ref && t->len == len)
        {
            return type_map[i];
        }
    }

    TypeId id = type_push((uint8_t)kind, ref, len);
    if ((cx.types.size - T__PRIM_COUNT + 1) * 2 > type_map_cap) // keep the table under half full (and []u8)
    {
        type_map_cap *= 2;
        type_map = (uint32_t *)arena_alloc(type_map_cap * sizeof(uint32_t));
        memset(type_map, 0, type_map_cap * sizeof(uint32_t));
        type_map_put(T_STR);
        for (TypeId t = T__PRIM_COUNT; t < cx.types.size; t++)
        {
            type_map_put(t);
        }
    }
    else
    {
        type_map_put(id);
    }
    return id;
}

static TypeId *touched;
static size_t ntouched, touched_cap;
static uint32_t *touched_in; // per type: the body that asked for it last
static size_t touched_in_cap;
static uint32_t touching; // the body being checked (0: none is followed)

size_t types_touched_begin(void)
{
    touching++;
    return ntouched;
}

TypeId types_touched(size_t i)
{
    return i < ntouched ? touched[i] : T_NONE;
}

static TypeId type_touch(TypeId t)
{
    if (!touching || (t < touched_in_cap && touched_in[t] == touching))
    {
        return t;
    }
    if (t >= touched_in_cap)
    {
        size_t cap = touched_in_cap ? touched_in_cap : 256;
        while (cap <= t)
        {
            cap *= 2;
        }
        touched_in = (uint32_t *)realloc(touched_in, cap * sizeof(uint32_t));
        if (touched_in)
        {
            memset(touched_in + touched_in_cap, 0, (cap - touched_in_cap) * sizeof(uint32_t));
        }
        touched_in_cap = cap;
    }
    if (ntouched == touched_cap)
    {
        touched_cap = touched_cap ? touched_cap * 2 : 256;
        touched = (TypeId *)realloc(touched, touched_cap * sizeof(TypeId));
    }
    if (!touched || !touched_in)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    touched_in[t] = touching;
    touched[ntouched++] = t;
    return t;
}

TypeId type_make(TypeKind kind, uint32_t ref)
{
    return type_touch(type_intern(kind, ref, 0));
}

TypeId type_array(TypeId elem, uint32_t len)
{
    return type_touch(type_intern(T_ARRAY, elem, len));
}

uint32_t type_len(TypeId t)
{
    return cx.types.data[t].len;
}

TypeKind type_kind(TypeId t)
{
    return (TypeKind)cx.types.data[t].kind;
}

uint32_t type_ref(TypeId t)
{
    return cx.types.data[t].ref;
}

int type_is_int(TypeId t)
{
    return t >= T_INT_LIT && t <= T_INT;
}

char *type_str(TypeId t, char *buf, size_t cap)
{
    static const char *const prims[T__PRIM_COUNT] = {
        [T_NONE] = "?",        [T_VOID] = "nothing", [T_BOOL] = "bool", [T_NIL] = "nil",
        [T_INT_LIT] = "int",   [T_U8] = "u8",        [T_U16] = "u16",   [T_U32] = "u32",
        [T_U64] = "u64",       [T_I8] = "i8",        [T_I16] = "i16",   [T_I32] = "i32",
        [T_I64] = "i64",       [T_INT] = "int",      [T_STR] = "[]u8",  [T_EXTERN] = "external",
        [T_MODULE] = "module", [T_ERROR] = "error",
    };
    size_t n = 0;

    buf[0] = '\0';
    for (;;)
    {
        TypeKind k = t == T_STR ? T_STR : type_kind(t); // ([..]u8 is spelled []u8)
        if (k < T__PRIM_COUNT)
        {
            snprintf(buf + n, cap - n, "%s", prims[k]);
            return buf;
        }
        if (k == T_ARRAY)
        {
            n += (size_t)snprintf(buf + n, cap - n, "[%u]", type_len(t));
            if (n >= cap)
            {
                return buf;
            }
            t = type_ref(t);
            continue;
        }
        if (k == T_PTR || k == T_SLICE || k == T_DYN || k == T_DYN_MUT)
        {
            n += (size_t)snprintf(buf + n, cap - n, "%s",
                                  k == T_PTR ? "*" : k == T_DYN ? "[..]" : k == T_DYN_MUT ? "*[..]" : "[]");
            if (n >= cap)
            {
                return buf;
            }
            t = type_ref(t);
            continue;
        }
        if (k == T_STRUCT && sema_is_union(type_ref(t)) && module_union_unnamed(type_ref(t)))
        {
            sema_union_str(type_ref(t), buf + n, cap - n); // `u64, text, nil`: a result's, which has no name
            return buf;
        }
        int len;
        const char *name = symbol_name(type_ref(t), &len);
        snprintf(buf + n, cap - n, k == T_FUNC ? "function %.*s" : "%.*s", len, name);
        return buf;
    }
}
