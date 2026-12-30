// arena.h: memory that is given back all at once, to a mark. It answers: where are the next n
// bytes? One worker writes it, with no lock. Its owner gives it back with arena_free.
#ifndef TEAR_ARENA_H
#define TEAR_ARENA_H

#include <stddef.h>
#include <stdint.h>

typedef struct Chunk
{
    struct Chunk *next;
    size_t size;
    _Alignas(16) char at[];
} Chunk;

typedef struct
{
    Chunk *first, *now; // (those after `now` are empty, to be used again)
    size_t used;        // of `now`
} Arena;                // all zero: empty

typedef struct
{
    Chunk *now;
    size_t used;
} ArenaMark;

void *arena_more(Arena *a, size_t size, size_t align);
// `junk`: a test: what is given back is filled, so who still reads it is seen.
void arena_back(Arena *a, ArenaMark m, int junk);
void arena_free(Arena *a);

static inline ArenaMark arena_mark(const Arena *a)
{
    return (ArenaMark){a->now, a->used};
}

// The bytes are not cleared. `align`: a power of 2, 16 at most.
static inline void *arena_alloc(Arena *a, size_t size, size_t align)
{
    size_t from = (a->used + align - 1) & ~(align - 1);
    if (a->now && from <= a->now->size && size <= a->now->size - from)
    {
        a->used = from + size;
        return a->now->at + from;
    }
    return arena_more(a, size, align);
}

_Noreturn void tear_no_memory(void);

#endif
