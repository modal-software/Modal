// pieces.c (v3): see pieces.h.
#include "v3/mir/pieces.h"

#include <stdlib.h>
#include <string.h>

typedef struct Chunk
{
    struct Chunk *next;
    size_t len, cap;
    _Alignas(16) uint8_t bytes[];
} Chunk;

typedef struct
{
    _Alignas(TEAR_LINE) Chunk *chunk; // finished functions: what is in one never moves
    X64 *x;                           // what makes a function's code
    int bad;
} Maker;

struct Pieces
{
    Maker own[TEAR_MAX_WORKERS];
    const X64Program *with;
    const MirProgram *prog;
    Piece *piece;
};

static void *some(size_t align, size_t n)
{
    void *p = aligned_alloc(align, (n + align - 1) & ~(align - 1));
    if (!p)
    {
        fprintf(stderr, "modal3: no memory for the program's code\n");
        exit(70);
    }
    return p;
}

static void *keep_bytes(Maker *m, const void *p, size_t n)
{
    const size_t bytes = n;
    n = (n + 15) & ~(size_t)15;
    if (!m->chunk || m->chunk->cap - m->chunk->len < n)
    {
        size_t cap = n > (size_t)1 << 20 ? n : (size_t)1 << 20;
        Chunk *c = some(16, sizeof(Chunk) + cap);
        *c = (Chunk){m->chunk, 0, cap};
        m->chunk = c;
    }
    void *to = m->chunk->bytes + m->chunk->len;
    m->chunk->len += n;
    return n ? memcpy(to, p, bytes) : to;
}

static void make_job(void *ctx, uint32_t i, uint32_t worker)
{
    Pieces *s = ctx;
    Maker *m = &s->own[worker];
    X64Made x;
    if (!x64_make(&m->x, s->with, &s->prog->funcs[i], i, &x))
    {
        m->bad = 1;
        return;
    }
    s->piece[i] = (Piece){.code = keep_bytes(m, x.code, x.len),
                          .calls = keep_bytes(m, x.calls, x.ncalls * sizeof(X64Call)),
                          .size = (uint32_t)x.len,
                          .ncalls = x.ncalls,
                          .stack = x.stack};
}

Pieces *pieces_make(const X64Program *with, const MirProgram *p, Tear *tear)
{
    Pieces *s = some(TEAR_LINE, sizeof(Pieces));
    memset(s, 0, sizeof(*s));
    s->with = with, s->prog = p;
    s->piece = some(16, (p->nfuncs + 1) * sizeof(Piece));
    tear_run(tear, p->nfuncs, 16, make_job, s);
    int bad = 0;
    for (uint32_t i = 0; i < TEAR_MAX_WORKERS; i++)
    {
        bad |= s->own[i].bad;
    }
    if (bad)
    {
        pieces_end(s);
        return NULL;
    }
    return s;
}

const Piece *pieces_of(const Pieces *s)
{
    return s->piece;
}

void pieces_end(Pieces *s)
{
    for (uint32_t i = 0; i < TEAR_MAX_WORKERS; i++)
    {
        for (Chunk *k = s->own[i].chunk, *next; k; k = next)
        {
            next = k->next;
            free(k);
        }
        x64_end(s->own[i].x);
    }
    free(s->piece);
    free(s);
}
