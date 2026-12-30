// arena.c: see arena.h.
#include "tear/work/arena.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHUNK_LEAST ((size_t)4 << 10)
#define CHUNK_MOST ((size_t)1 << 20)
// Who asked for that much is given what a large page holds, where the system has them: one trap to
// the system in place of 512.
#define CHUNK_LARGE ((size_t)2 << 20)

_Noreturn void tear_no_memory(void)
{
    fprintf(stderr, "tear: no memory for the strands\n");
    exit(70);
}

void *arena_more(Arena *a, size_t size, size_t align)
{
    (void)align; // (a chunk starts at a multiple of 16)
    Chunk *c = a->now ? a->now->next : a->first;
    if (!c || c->size < size)
    {
        size_t more = a->now ? a->now->size * 2 : CHUNK_LEAST;
        more = more < CHUNK_MOST ? more : CHUNK_MOST;
        more = more > size ? more : size;
        const int large = more == CHUNK_MOST && a->now->size >= CHUNK_MOST;
        more = large ? CHUNK_LARGE - sizeof(Chunk) : more;
        Chunk *fresh = more > SIZE_MAX - sizeof(Chunk) - 16 ? NULL
                       : large
                           ? aligned_alloc(CHUNK_LARGE, CHUNK_LARGE)
                           : aligned_alloc(16, (sizeof(Chunk) + more + 15) & ~(size_t)15);
        if (!fresh)
        {
            tear_no_memory();
        }
        fresh->size = more;
        fresh->next = c;
        *(a->now ? &a->now->next : &a->first) = fresh;
        c = fresh;
    }
    a->now = c;
    a->used = size;
    return c->at;
}

void arena_back(Arena *a, ArenaMark m, int junk)
{
    if (junk && a->now)
    {
        for (Chunk *c = m.now ? m.now : a->first;; c = c->next)
        {
            size_t from = c == m.now ? m.used : 0, to = c == a->now ? a->used : c->size;
            memset(c->at + from, 0xDB, to - from);
            if (c == a->now)
            {
                break;
            }
        }
    }
    a->now = m.now;
    a->used = m.used;
}

void arena_free(Arena *a)
{
    for (Chunk *c = a->first, *next; c; c = next)
    {
        next = c->next;
        free(c);
    }
    *a = (Arena){0};
}
