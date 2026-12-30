// reach.c: what is reached from a function, and how much stack that may take.
#include "tear/finish/finish.h"
#include "tear/work/arena.h"

#include <stdlib.h>
#include <string.h>

static void *grown(void *at, size_t size)
{
    at = realloc(at, size ? size : 1);
    if (!at)
    {
        tear_no_memory();
    }
    return at;
}

static uint32_t hash_of(uint64_t who)
{
    who *= 0x9e3779b97f4a7c15u;
    return (uint32_t)(who >> 32);
}

static uint32_t *named(TearReach *r, uint64_t who) // where 1 + its place is, or is to be
{
    uint32_t i = hash_of(who) & r->mask;
    while (r->named[i] && r->fn[r->named[i] - 1].who != who)
    {
        i = (i + 1) & r->mask;
    }
    return &r->named[i];
}

// 1 + its place, where that is kept.
static uint32_t *place_of(TearReach *r, const TearParts *p, uint64_t who)
{
    if (who < p->numbered)
    {
        return &r->of[who];
    }
    if (!r->named || r->nnamed * 2 > r->mask)
    {
        uint32_t cap = r->named ? (r->mask + 1) * 2 : 64;
        free(r->named);
        r->named = memset(grown(NULL, cap * 4ul), 0, cap * 4ul);
        r->mask = cap - 1;
        for (uint32_t i = 0; i < r->n; i++)
        {
            if (r->fn[i].who >= p->numbered)
            {
                *named(r, r->fn[i].who) = i + 1;
            }
        }
    }
    return named(r, who);
}

static uint32_t add(TearReach *r, const TearParts *p, uint64_t who) // 1 + its place; 0: no piece
{
    uint32_t *at = place_of(r, p, who);
    if (*at)
    {
        return *at;
    }
    const TearPiece *piece = p->piece(p->ctx, who);
    if (!piece)
    {
        r->missing = who;
        return 0;
    }
    if (r->n == r->cap)
    {
        r->cap = r->cap ? r->cap * 2 : 256;
        r->fn = grown(r->fn, r->cap * sizeof *r->fn);
    }
    r->fn[r->n] = (TearReached){.who = who, .piece = piece};
    r->nnamed += who >= p->numbered;
    r->stops += piece->nstop;
    return *at = ++r->n;
}

uint64_t tear_reach(TearReach *r, const TearParts *p, uint64_t who)
{
    if (!r->of)
    {
        r->of = memset(grown(NULL, p->numbered * 4ul), 0, p->numbered * 4ul);
        r->data = memset(grown(NULL, p->ndata), 0, p->ndata);
    }
    uint32_t first = add(r, p, who), n = 0, cap = 64;
    if (!first)
    {
        return 0;
    }
    // Those being looked at, each called by the one before it. In `on`: is it among them?
    uint32_t *way = grown(NULL, cap * 4ul);
    uint8_t *on = NULL;
    uint32_t on_cap = 0;
    int ok = 1;
    if (r->fn[first - 1].next != UINT32_MAX)
    {
        way[n++] = first - 1;
    }
    while (n)
    {
        uint32_t at = way[n - 1];
        TearReached *f = &r->fn[at];
        if (at >= on_cap)
        {
            uint32_t more = r->cap;
            on = grown(on, more);
            memset(on + on_cap, 0, more - on_cap);
            on_cap = more;
        }
        on[at] = 1;
        if (f->next == f->piece->nhole)
        {
            uint64_t all = f->deepest + f->piece->stack;
            f->deepest = f->deepest == TEAR_BOTTOMLESS ? TEAR_BOTTOMLESS : all;
            f->next = UINT32_MAX;
            on[at] = 0;
            n--;
            continue;
        }
        const TearHole *h = &f->piece->hole[f->next];
        if (h->kind == HOLE_DATA || h->kind == HOLE_DATA_LOW)
        {
            r->data[h->who] = 1;
            f->next++;
            continue;
        }
        uint32_t to = add(r, p, h->who);
        if (!to)
        {
            ok = 0;
            break;
        }
        f = &r->fn[at]; // (add may have moved it)
        TearReached *t = &r->fn[--to];
        if (t->next == UINT32_MAX) // known
        {
            f->deepest = h->kind != HOLE_FUNC && t->deepest > f->deepest ? t->deepest : f->deepest;
            f->next++;
        }
        else if (to < on_cap && on[to]) // a circle
        {
            if (h->kind == HOLE_CALL || (h->kind == HOLE_JUMP && to != at))
            {
                f->deepest = TEAR_BOTTOMLESS;
            }
            f->next++;
        }
        else
        {
            if (n == cap)
            {
                way = grown(way, (cap *= 2) * 4ul);
            }
            way[n++] = to;
        }
    }
    free(way);
    free(on);
    return ok ? r->fn[first - 1].deepest : 0;
}

void tear_reach_free(TearReach *r)
{
    free(r->fn);
    free(r->of);
    free(r->named);
    free(r->data);
    *r = (TearReach){0};
}
