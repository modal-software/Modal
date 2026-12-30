// type.h: what a type is: its code, a few bytes that say all of it, and are the same in any run.
// Two types are one if their codes are. So nobody keeps a table of types, and nobody waits for one:
// who needs a type makes it, and two that make the same make it equal. What is made by types (a
// function made for u64, a literal and what it reads) has the code as its name.
#ifndef V4_TYPE_TYPE_H
#define V4_TYPE_TYPE_H

#include "tear/tape/line.h"
#include "tear/work/strand.h"

typedef enum
{
    TYPE_NOTHING,
    TYPE_SCALAR,   // ty: a number or a bool
    TYPE_ARRAY,    // count of `of`: it lives in memory, and what goes about is where it is
    TYPE_SLICE,    // some of `of`, one after the other: where the first is, and how many
    TYPE_STRUCT,   // of the item: its fields go about each by itself
    TYPE_REF,      // where one of `of` is; of NULL: of the struct `item` (it may be the one that
                   // is being read, so nobody asked for it yet)
    TYPE_FUNCTION, // a function that is known now: what goes about is what it reads of the others
    TYPE_UNION,    // one of some types: which one, and what it holds (body/union.c)
    TYPE_ERROR,    // which error: 0 is none
    TYPE_TYPE,     // a type, `of`, as a value: nothing goes about
} TypeKind;

typedef struct Type Type;

// What a literal reads of the function around it: a name that is there, and what it is.
typedef struct
{
    uint64_t hash;
    uint32_t at;
    const Type *t;
} TypeReads;

typedef struct
{
    uint64_t hash;
    uint32_t at, len; // the name (len 0: it has none, and what it has is as if of the struct)
    const Type *t;
    int fixed;         // `x: [n]T`: its elements may not be written
    uint32_t part, up; // the first of its values; how far into the struct it is, in memory
} TypeField;

typedef struct // one of the values that go about, in memory
{
    uint8_t ty;
    uint32_t up;
} TypePart;

struct Type
{
    uint8_t kind, ty; // ty: of the value that goes about, when there is one
    uint32_t values;  // how many go about
    uint32_t count;
    uint32_t len; // of the code
    const uint8_t *code;
    const Type *of;
    uint8_t writes; // of a slice: `*[..]T`, what it is of may be written through it
    uint8_t memory; // of a struct: it has an array, whose index may be known only when it runs
    // of a struct: (field, part: in memory it is as C has it); of a union, all but the fields
    uint32_t nfield, size, align;
    const TypeField *field;
    const TypePart *part;
    // of a function:
    uint32_t item;         // which; or the one that the literal is written in (or of a struct)
    uint32_t at;           // of a literal: where it is (0: it is not one)
    uint32_t nreads, narg; // arg: the types that its parameters do not say (NULL: that one does);
                           // or the sides of a union
    const TypeReads *reads;
    const Type *const *arg;
};

extern const Type type_text; // a slice of u8: `[]u8`
extern const Type type_error;
#define NO_ITEM UINT32_MAX // of a union with no name: `: u64, nil`
extern const Type type_nothing, type_scalar[TY_COUNT];

int type_same(const Type *a, const Type *b);
const Type *type_array(TearAt *a, const Type *of, uint32_t count);
const Type *type_slice(TearAt *a, const Type *of, int writes);
const Type *type_ref(TearAt *a, const Type *of);
const Type *type_ref_struct(TearAt *a, uint32_t item);
// The struct of the item. field: hash, at, len and t are there; the rest is said here.
const Type *type_struct(TearAt *a, uint32_t item, TypeField *field, uint32_t n);
const Type *type_of_item(TearAt *a, uint32_t item); // (face/face.c: it asks for its face)
uint32_t type_size(const Type *t);                  // in memory
// Two unions are one if they have the same name, or none, and the same sides in the same order.
const Type *type_union(TearAt *a, uint32_t item, const Type *const *side, uint32_t n);
int type_has_union(const Type *t); // is it one, or has one in it?
const Type *type_type(TearAt *a, const Type *of);
// An item, made for the types arg; or the literal at `at`.
const Type *type_function(TearAt *a, uint32_t item, uint32_t at, const TypeReads *reads,
                          uint32_t nreads, const Type *const *arg, uint32_t narg);
const Type *type_of_code(TearAt *a, const uint8_t *code);
void type_code_who(const uint8_t *code, uint32_t *item,
                   uint32_t *at); // of a function
// The strand of a function: the item itself, or a child whose name is the code.
TearStrand *type_strand(TearAt *a, const Type *function);

static inline int type_part(const Type *t,
                            uint32_t i) // what the i-th value that goes about is
{
    return t->part ? t->part[i].ty : t->kind == TYPE_SLICE ? TY_U64 : t->ty;
}

static inline int32_t type_up(const Type *t,
                              uint32_t i) // and where it is, in memory
{
    return (int32_t)(t->part ? t->part[i].up : i * 8);
}

static inline const Type *type_plain(int ty)
{
    return &type_scalar[ty];
}

#endif
