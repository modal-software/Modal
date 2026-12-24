// effects_again.c (v3): the graph of calls of a program kept open (again.c), closed again where an
// edit reaches.
//
// effects.c closes it whole: every call, for what comes up to every function. Here one body took
// the place of another, and its functions have other calls. The answer of a function is made of its
// own facts and of the answers of whom it calls, so those are made again first, and an answer that
// comes out the same goes no further.
//
// Functions that call each other in a circle are one group, and are made again together, from
// nothing: what only the circle itself held up is not in the answer any more. The groups have an
// order, whom is called before who calls. A new call that goes against it moves the groups between
// its two ends, and no other (D. Pearce and P. Kelly, A Dynamic Topological Sort Algorithm for
// Directed Acyclic Graphs, 2006). A call that makes a circle, or that was of one, is left to
// effects.c, as is an edit with too much to look at.
#include "v3/sema/effects.h"

#include <stdlib.h>
#include <string.h>

enum
{
    FAR = 1 << 14 // calls to look at before the whole graph is less work
};

static void link_in(Fx *x, uint32_t e, uint32_t f)
{
    FxLive *l = &x->live;
    uint32_t *last = &l->last[x->to[e]];
    l->in[e] = (FxIn){f, *last, FX_NONE};
    if (*last != FX_NONE)
    {
        l->in[*last].prev = e;
    }
    *last = e;
}

static void link_out(Fx *x, uint32_t e)
{
    FxLive *l = &x->live;
    const FxIn i = l->in[e];
    *(i.prev == FX_NONE ? &l->last[x->to[e]] : &l->in[i.prev].next) = i.next;
    if (i.next != FX_NONE)
    {
        l->in[i.next].prev = i.prev;
    }
}

static Blocks places(Blocks old, uint32_t used, uint32_t most)
{
    old.free.len = 0;
    old.region = NULL, old.origin = NULL, old.unit = 1, old.end = most;
    block_give(&old, (Block){used, most - used});
    return old;
}

void fx_live_make(Fx *x, uint32_t calls, uint32_t ids)
{
    FxLive *l = &x->live;
    const uint32_t n = x->n, most = n + n / 8 + 1024; // (as fx_close made the others)
    l->room = most, l->whole = 0;
    l->n = n, l->ngroups = 0;
    l->panics = x->panics;
    x->end = REGION_NEW(CHECK, uint32_t, most + 1);
    memcpy(x->end, x->adj + 1, n * sizeof(uint32_t));
    x->idx_end = REGION_NEW(CHECK, uint32_t, most + 1);
    memcpy(x->idx_end, x->idx + 1, n * sizeof(uint32_t));
    l->in = REGION_NEW(CHECK, FxIn, calls + 1);
    l->last = REGION_NEW(CHECK, uint32_t, most + 1);
    l->first = REGION_NEW(CHECK, uint32_t, most + 1);
    l->mate = REGION_NEW(CHECK, uint32_t, most + 1);
    memset(l->last, 0xff, (most + 1) * sizeof(uint32_t));
    memset(l->first, 0xff, (most + 1) * sizeof(uint32_t));
    for (uint32_t f = n; f-- > 0;)
    {
        for (uint32_t e = x->adj[f]; e < x->end[f]; e++)
        {
            link_in(x, e, f);
        }
        uint32_t *first = &l->first[x->comp[f]];
        l->mate[f] = *first;
        *first = f;
        l->ngroups = x->comp[f] >= l->ngroups ? x->comp[f] + 1 : l->ngroups;
    }
    l->calls = places(l->calls, x->edges.len, calls);
    l->ids = places(l->ids, x->ids.len, ids);
    l->seen = REGION_ZNEW(CHECK, uint8_t, most + 1);
    l->noted = REGION_ZNEW(CHECK, uint8_t, most + 1);
    l->count = REGION_ZNEW(CHECK, uint32_t, most + 1);
    l->edited = REGION_NEW(CHECK, uint32_t, most + 1);
    l->made = REGION_NEW(CHECK, uint32_t, most + 1);
    l->heap = REGION_NEW(CHECK, uint32_t, most + 1);
    l->nedited = 0, l->nmade = FX_NONE;
    l->facts = x->facts;
}

// ---- another body -------------------------------------------------------------------------------

static void note(FxLive *l, uint32_t f)
{
    if (!l->noted[f])
    {
        l->noted[f] = 1;
        l->edited[l->nedited++] = f;
    }
}

// The next call of a log from k on that stays in its group.
static uint32_t next_inside(const Fx *x, const FxLog *g, const uint32_t *num, uint32_t k)
{
    while (k < g->nedges && x->comp[num[g->edges[k].from]] != x->comp[num[g->edges[k].to]])
    {
        k++;
    }
    return k;
}

static int same_inside(const Fx *x, const FxLog *a, const uint32_t *anum, const FxLog *b,
                       const uint32_t *bnum)
{
    for (uint32_t i = 0, k = 0;; i++, k++)
    {
        i = next_inside(x, a, anum, i), k = next_inside(x, b, bnum, k);
        if (i == a->nedges || k == b->nedges)
        {
            return i == a->nedges && k == b->nedges;
        }
        const FxEdge *p = &a->edges[i], *q = &b->edges[k];
        if (anum[p->from] != bnum[q->from] || anum[p->to] != bnum[q->to])
        {
            return 0;
        }
    }
}

static void calls_out(Fx *x, uint32_t f)
{
    for (uint32_t e = x->adj[f]; e < x->end[f]; e++)
    {
        link_out(x, e);
    }
    block_give(&x->live.calls, (Block){x->adj[f], x->end[f] - x->adj[f]});
    x->end[f] = x->adj[f];
}

static void ids_out(Fx *x, uint32_t f)
{
    block_give(&x->live.ids, (Block){x->idx[f], x->idx_end[f] - x->idx[f]});
    x->idx_end[f] = x->idx[f];
}

static int by_number(const void *a, const void *b)
{
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

// f calls g, whose group comes after that of f: those g leads to go before those that lead to f,
// all in the places they had. 0: it makes a circle, or there is too much to look at.
static int put_before(Fx *x, uint32_t f, uint32_t g)
{
    FxLive *l = &x->live;
    const uint32_t low = x->comp[f], high = x->comp[g];
    uint32_t down[512], up[512], place[1024], first[1024], ndown = 1, nup = 1, looked = 0;
    int fits = 1;
    down[0] = high, up[0] = low;
    l->seen[high] = l->seen[low] = 1;
    for (uint32_t i = 0; fits && i < ndown; i++)
    {
        for (uint32_t m = l->first[down[i]]; fits && m != FX_NONE; m = l->mate[m])
        {
            for (uint32_t e = x->adj[m]; fits && e < x->end[m]; e++)
            {
                const uint32_t to = x->comp[x->to[e]];
                fits = to != low && ++looked < FAR;
                if (to > low && !l->seen[to] && (fits &= ndown < 512))
                {
                    l->seen[to] = 1;
                    down[ndown++] = to;
                }
            }
        }
    }
    for (uint32_t i = 0; fits && i < nup; i++)
    {
        for (uint32_t m = l->first[up[i]]; fits && m != FX_NONE; m = l->mate[m])
        {
            for (uint32_t e = l->last[m]; fits && e != FX_NONE; e = l->in[e].next)
            {
                const uint32_t by = x->comp[l->in[e].from];
                fits = ++looked < FAR;
                if (by < high && !l->seen[by] && (fits &= nup < 512))
                {
                    l->seen[by] = 1;
                    up[nup++] = by;
                }
            }
        }
    }
    for (uint32_t i = 0; i < ndown; i++)
    {
        l->seen[down[i]] = 0;
    }
    for (uint32_t i = 0; i < nup; i++)
    {
        l->seen[up[i]] = 0;
    }
    if (!fits)
    {
        return 0;
    }
    qsort(down, ndown, sizeof(*down), by_number);
    qsort(up, nup, sizeof(*up), by_number);
    memcpy(place, down, ndown * sizeof(*down));
    memcpy(place + ndown, up, nup * sizeof(*up));
    for (uint32_t i = 0; i < ndown + nup; i++)
    {
        first[i] = l->first[place[i]];
    }
    qsort(place, ndown + nup, sizeof(*place), by_number);
    for (uint32_t i = 0; i < ndown + nup; i++)
    {
        l->first[place[i]] = first[i];
        for (uint32_t m = first[i]; m != FX_NONE; m = l->mate[m])
        {
            x->comp[m] = place[i];
        }
    }
    return 1;
}

// A function that is new is a group of its own, after all the others: nobody calls it yet.
static int functions_new(Fx *x)
{
    FxLive *l = &x->live;
    if (x->fns.len > l->room || l->ngroups + (x->fns.len - l->n) > l->room)
    {
        return 0;
    }
    for (; l->n < x->fns.len; l->n++)
    {
        const uint32_t f = l->n, group = l->ngroups++;
        x->adj[f] = x->end[f] = x->idx[f] = x->idx_end[f] = 0;
        x->val[f] = x->kfx[f] = l->panics[f] = 0;
        x->comp[f] = group, l->first[group] = f, l->mate[f] = FX_NONE;
        note(l, f);
    }
    return 1;
}

// What each function of the log has goes to one place, in the order it was noted.
static int log_in(Fx *x, const FxLog *g, const uint32_t *num)
{
    FxLive *l = &x->live;
    for (uint32_t i = 0; i < g->nedges; i++)
    {
        l->count[num[g->edges[i].from]]++;
    }
    for (uint32_t i = 0; i < g->nedges; i++)
    {
        const uint32_t f = num[g->edges[i].from], to = num[g->edges[i].to];
        if (l->count[f])
        {
            const Block at = block_take(&l->calls, l->count[f]);
            if (!at.n ||
                x->end[f] != x->adj[f]) // (it has calls that no body of this declaration made)
            {
                return 0;
            }
            x->adj[f] = x->end[f] = at.from;
            l->count[f] = 0;
        }
        if (x->comp[to] > x->comp[f] && !put_before(x, f, to))
        {
            return 0;
        }
        const uint32_t e = x->end[f]++;
        x->to[e] = to, x->fl[e] = g->edges[i].flags;
        link_in(x, e, f);
    }
    for (uint32_t i = 0; i < g->nids; i++)
    {
        l->count[num[g->ids[i].fn]]++;
    }
    for (uint32_t i = 0; i < g->nids; i++)
    {
        const uint32_t f = num[g->ids[i].fn];
        if (l->count[f])
        {
            const Block at = block_take(&l->ids, l->count[f]);
            if (!at.n || x->idx_end[f] != x->idx[f])
            {
                return 0;
            }
            x->idx[f] = x->idx_end[f] = at.from;
            l->count[f] = 0;
        }
        x->sorted[x->idx_end[f]++] = (FxId){f, g->ids[i].id, g->ids[i].name};
    }
    return 1;
}

void fx_edit(Ck *c)
{
    FxLive *l = &c->fx->live;
    l->whole |= l->facts != c->fx->facts;
}

void fx_edited(Ck *c, const FxLog *was, const uint32_t *wnum, const FxLog *is, const uint32_t *num)
{
    Fx *x = c->fx;
    FxLive *l = &x->live;
    l->facts = x->facts;
    if (!l->room || l->whole)
    {
        return;
    }
    l->whole = !functions_new(x);
    if (l->whole || !was)
    {
        return;
    }
    if (!same_inside(x, was, wnum, is, num))
    {
        l->whole = 1;
        return;
    }
    for (uint32_t i = 0; i < was->nedges; i++)
    {
        calls_out(x, wnum[was->edges[i].from]);
    }
    for (uint32_t i = 0; i < was->nids; i++)
    {
        ids_out(x, wnum[was->ids[i].fn]);
    }
    for (uint32_t i = 0; i < was->nfns; i++)
    {
        note(l, wnum[i]);
    }
    for (uint32_t i = 0; i < is->nfns; i++)
    {
        note(l, num[i]);
    }
    l->whole = !log_in(x, is, num);
}

// ---- the answers --------------------------------------------------------------------------------

static void heap_put(FxLive *l, uint32_t *n, uint32_t group)
{
    if (l->seen[group])
    {
        return;
    }
    l->seen[group] = 1;
    uint32_t i = (*n)++;
    for (; i && l->heap[(i - 1) / 2] > group; i = (i - 1) / 2)
    {
        l->heap[i] = l->heap[(i - 1) / 2];
    }
    l->heap[i] = group;
}

static uint32_t heap_take(FxLive *l, uint32_t *n)
{
    const uint32_t group = l->heap[0], last = l->heap[--*n];
    uint32_t i = 0;
    for (uint32_t k; (k = 2 * i + 1) < *n; i = k)
    {
        k += k + 1 < *n && l->heap[k + 1] < l->heap[k];
        if (l->heap[k] >= last)
        {
            break;
        }
        l->heap[i] = l->heap[k];
    }
    l->heap[i] = last;
    l->seen[group] = 0;
    return group;
}

typedef struct
{
    uint8_t val, kfx, panics;
} Told;

static Told told(const Fx *x, uint32_t f)
{
    return (Told){x->val[f], x->kfx[f], x->panics[f]};
}

static int differ(Told a, Told b)
{
    return a.val != b.val || a.kfx != b.kfx || a.panics != b.panics;
}

// What f has of its own, and what comes up from whom it calls, as they are now.
static void answer(const Ck *c, Fx *x, uint32_t f)
{
    const FxFn *fn = &x->fns.data[f];
    uint8_t val = x->val[f] | fx_own_val(c, x, f), kfx = x->kfx[f] | fn->own,
            panics = x->panics[f] | fn->panics;
    for (uint32_t e = x->adj[f]; e < x->end[f]; e++)
    {
        const uint32_t g = x->to[e];
        const uint8_t fl = x->fl[e];
        if (fl & (EE_CALLS | EE_ERRORS | EE_PANICS))
        {
            val |= x->val[g] & (FXC_GLOBALS | FXC_NOTWHOLE | FXC_STD);
            kfx |= x->kfx[g];
        }
        val |= fl & EE_ERRORS ? x->val[g] & (FXC_ANY | FXC_FAILS) : 0;
        panics |= fl & EE_PANICS ? x->panics[g] : 0;
        panics |= (fl & EE_UNREAD) && fx_comes_back(x, g) ? 1u << (PANIC_UNHANDLED - 1) : 0;
        panics |= x->comp[f] == x->comp[g] && ((fl & EE_GROWS) || (fn->flags & EF_FRAME))
                      ? 1u << (PANIC_STACK - 1)
                      : 0;
    }
    x->val[f] = val, x->kfx[f] = kfx, x->panics[f] = panics;
}

int fx_close_again(Ck *c)
{
    Fx *x = c->fx;
    FxLive *l = &x->live;
    if (!l->room || l->whole || l->facts != x->facts)
    {
        return 0;
    }
    x->n = l->n;
    x->panics = l->panics;
    uint32_t nheap = 0, looked = 0;
    for (uint32_t i = 0; i < l->nedited; i++)
    {
        l->noted[l->edited[i]] = 0;
        heap_put(l, &nheap, x->comp[l->edited[i]]);
    }
    l->nedited = l->nmade = 0;
    while (nheap)
    {
        const uint32_t group = heap_take(l, &nheap), first = l->first[group];
        const uint32_t from = l->nmade;
        for (uint32_t f = first; f != FX_NONE; f = l->mate[f])
        {
            l->made[l->nmade++] = f;
            looked += 1 + x->end[f] - x->adj[f];
        }
        const uint32_t n = l->nmade - from;
        if (looked > 4 * FAR)
        {
            return 0;
        }
        Told one, *was = n == 1 ? &one : REGION_NEW(&l->mem, Told, n);
        for (uint32_t i = 0; i < n; i++)
        {
            const uint32_t f = l->made[from + i];
            was[i] = told(x, f);
            x->val[f] = x->kfx[f] = x->panics[f] = 0;
        }
        for (int more = 1; more;)
        {
            more = 0;
            for (uint32_t i = 0; i < n; i++)
            {
                const uint32_t f = l->made[from + i];
                const Told before = told(x, f);
                answer(c, x, f);
                more |= n > 1 && differ(before, told(x, f));
            }
        }
        for (uint32_t i = 0; i < n; i++)
        {
            const uint32_t f = l->made[from + i];
            for (uint32_t e = differ(was[i], told(x, f)) ? l->last[f] : FX_NONE; e != FX_NONE;
                 e = l->in[e].next)
            {
                const uint32_t by = x->comp[l->in[e].from];
                looked++;
                if (by != group)
                {
                    heap_put(l, &nheap, by);
                }
            }
        }
        if (n > 1)
        {
            region_release(&l->mem, (RegionMark){(size_t)((char *)was - l->mem.base)});
        }
    }
    x->closed = x->facts;
    return 1;
}

uint32_t fx_made(const Ck *c, const uint32_t **which)
{
    const Fx *x = c->fx;
    const int all = x->live.nmade == FX_NONE;
    *which = all ? NULL : x->live.made;
    return all ? x->n : x->live.nmade;
}

// ---- a check: is it what effects.c makes of the lists?
// -------------------------------------------

const char *fx_graph_wrong(Ck *c)
{
    Fx *x = c->fx;
    if (x->closed == UINT32_MAX || !x->live.room)
    {
        return NULL;
    }
    const Fx is = *x;
    struct Open *open = c->open;
    Region mine = *CHECK;
    *CHECK = region_own();
    c->open = NULL;
    x->closed = UINT32_MAX;
    fx_close(c);
    const char *wrong = x->n == is.n ? NULL : "how many functions";
    uint32_t *group = REGION_NEW(CHECK, uint32_t, x->n + 1),
             *back = REGION_NEW(CHECK, uint32_t, is.live.room + 1);
    memset(group, 0xff, (x->n + 1) * sizeof(uint32_t));
    memset(back, 0xff, (is.live.room + 1) * sizeof(uint32_t));
    for (uint32_t f = 0; !wrong && f < x->n; f++)
    {
        const uint32_t calls = x->end[f] - x->adj[f], ids = x->idx_end[f] - x->idx[f];
        wrong = x->val[f] != is.val[f]         ? "what is known of a function"
                : x->kfx[f] != is.kfx[f]       ? "the effects of a function"
                : x->panics[f] != is.panics[f] ? "the panics of a function"
                : calls != is.end[f] - is.adj[f] ||
                        memcmp(x->to + x->adj[f], is.to + is.adj[f], calls * 4) ||
                        memcmp(x->fl + x->adj[f], is.fl + is.adj[f], calls)
                    ? "the calls of a function"
                : ids != is.idx_end[f] - is.idx[f] ? "the errors of a function"
                                                   : NULL;
        for (uint32_t i = 0; !wrong && i < ids; i++)
        {
            const FxId *a = &x->sorted[x->idx[f] + i], *b = &is.sorted[is.idx[f] + i];
            wrong = a->id != b->id || a->name != b->name ? "an error of a function" : NULL;
        }
        for (uint32_t e = is.adj[f]; !wrong && e < is.end[f]; e++)
        {
            wrong = is.comp[is.to[e]] > is.comp[f] ? "the order of the groups"
                    : is.live.in[e].from != f      ? "who calls a function"
                                                   : NULL;
        }
        uint32_t *g = &group[x->comp[f]], *b = &back[is.comp[f]];
        *g = *g == FX_NONE ? is.comp[f] : *g, *b = *b == FX_NONE ? x->comp[f] : *b;
        wrong = wrong || (*g == is.comp[f] && *b == x->comp[f]) ? wrong : "the groups";
    }
    *x = is;
    c->open = open;
    region_end(CHECK);
    *CHECK = mine;
    return wrong;
}
