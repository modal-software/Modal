// types.h (v3): the type table (a port of v2's sema/types.c).
//
// A type is 12 bytes and is referred to by a 32-bit TypeId. Primitive types have fixed ids;
// struct, pointer, slice, array and function types are interned, so two equal types always have
// the same id and comparing types is comparing integers.
#ifndef MODAL_V3_TYPES_H
#define MODAL_V3_TYPES_H

#include "v3/base/vec.h"
#include "v3/sema/scope.h"

typedef uint32_t TypeId;

typedef enum
{
    T_NONE, // not known: an error was already reported, or the expression has no type
    T_VOID,
    T_BOOL,
    T_NIL,
    T_INT_LIT, // an integer literal: becomes whatever integer type it meets
    T_U8,
    T_U16,
    T_U32,
    T_U64,
    T_I8,
    T_I16,
    T_I32,
    T_I64,
    T_INT,
    T_STR,    // []u8: the slice [..]u8 (kind T_DYN, ref T_U8), at a fixed id
    T_EXTERN, // comes from outside the checked program (std): anything is allowed on it
    T_MODULE, // `self` of a module-level function
    T_ERROR,  // an error: one word, its number; nil (0) is ok
    T__PRIM_COUNT,
    // interned: `ref` says of what
    T_STRUCT = T__PRIM_COUNT, // ref = the struct (index in Types.syms)
    T_PTR,                    // ref = pointee type
    T_SLICE,                  // ref = element type
    T_FUNC,                   // ref = the function (index in Types.syms; 0: any function)
    T_TYPE,                   // ref = the struct: the type itself used as a value, `T.new()`
    T_ARRAY,                  // ref = element type, len = its count: `[24]u8`
    T_DYN,                    // ref = element type: `[..]T`, a length only the run knows
    T_DYN_MUT,                // ref = element type: `*[..]T`, a slice that writes what it views
} TypeKind;

typedef struct
{
    uint8_t kind;
    uint32_t ref;
    uint32_t len; // T_ARRAY: the number of elements
} Type;

typedef struct
{
    VEC(Type) types;
    VEC(Sym *) syms; // syms.data[0] is unused: a ref of 0 is "none"
    uint32_t *slots; // open addressing over (kind, ref, len): 1 + a TypeId, 0 empty
    uint32_t cap;
    // A fork (types_fork) reads the tables of the one it was made from. A type that is not there is
    // made in tables of its own, copied from those the first time: its id means nothing outside.
    uint8_t fork, own;
    uint32_t shared_syms, shared_types; // the ones before these are everybody's
} Types;

// What a fork added, for the tables it was forked from: the types it made, by its own numbers.
typedef struct
{
    const Type *types;
    Sym *const *syms;
    uint32_t ntypes, nsyms;
} TypesLog;

void types_init(Types *ts); // into REGION_CHECK
void types_fork(Types *ts); // ts is a copy: from here on nothing it does is written to the original
void types_take(const Types *fork, TypesLog *log); // what it added, copied out ...
void types_drop(Types *fork);                      // ... and let go: it is as it was forked
// The types of a log made in ts, which the fork was made from when it had types0 types and syms0
// symbols: map[i] is the number there of the fork's types0 + i. In steps (types_join_to), since a
// symbol of the log can be one that others are joined to first (generic.c: specs_join).
typedef struct
{
    const TypesLog *log;
    Sym **syms; // the log's, each as it is known to the program
    TypeId *map;
    uint32_t done, types0, syms0;
    int same; // so far every number is the fork's own
} TypesJoin;
void types_join_start(TypesJoin *j, const TypesLog *log, uint32_t types0, uint32_t syms0, Region *r); // (r: the map's)
void types_join_to(Types *ts, TypesJoin *j, uint32_t n); // the first n of the log
static inline TypeId types_joined(const TypesJoin *j, TypeId t)
{
    return t >= j->types0 ? j->map[t - j->types0] : t;
}
TypeId type_make(Types *ts, TypeKind kind, uint32_t ref);
TypeId type_find(const Types *ts, TypeKind kind, uint32_t ref); // read only: T_NONE if never made
TypeId type_sym(Types *ts, TypeKind kind, Sym *s); // a struct, function or type, by its symbol
TypeId type_array(Types *ts, TypeId elem, uint32_t len);
static inline TypeKind type_kind(const Types *ts, TypeId t)
{
    return (TypeKind)ts->types.data[t].kind;
}
static inline uint32_t type_ref(const Types *ts, TypeId t)
{
    return ts->types.data[t].ref;
}
static inline uint32_t type_len(const Types *ts, TypeId t)
{
    return ts->types.data[t].len;
}
static inline Sym *type_symbol(const Types *ts, TypeId t) // of a struct, function or type
{
    return ts->syms.data[ts->types.data[t].ref];
}
static inline int type_is_int(TypeId t) // a sized integer or an integer literal
{
    return t >= T_INT_LIT && t <= T_INT;
}
// `[..]T` or `*[..]T`: a slice, the two words of an address and a length
static inline int type_is_slice(const Types *ts, TypeId t)
{
    return type_kind(ts, t) == T_DYN || type_kind(ts, t) == T_DYN_MUT;
}
// Source-like spelling of a type, for diagnostics; returns buf.
char *type_str(const Types *ts, TypeId t, char *buf, size_t cap);

#endif
