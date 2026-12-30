// promise.c: an array made element by element from another is not written until somebody needs it
// in memory (gate.h). A loop that reads it makes each element as it goes: then the two are one
// loop, and between them there is no array.
#include "tear/tape/inside.h"

GateArray gate_promise(Gate *g, GateArray from, int ty, GatePromiseItem *item, const void *how,
                       int alone, int now)
{
    if (from.promise)
    {
        alone |= g->promise[from.promise - 1].alone;
    }
    now |= (g->without & GATE_NO_FUSE) != 0;
    if (!g->dead && now && from.promise) // all that it reads was made before
    {
        from = gate_kept(g, from);
    }
    GATE_ROOM(g, GatePromise, g->promise, g->npromise, g->promise_cap);
    g->promise[g->npromise++] = (GatePromise){.from = from,
                                              .item = item,
                                              .how = how,
                                              .count = from.count,
                                              .ty = (uint8_t)ty,
                                              .open = 1,
                                              .alone = (uint8_t)alone};
    GateArray a = {0, g->npromise, from.count, (uint8_t)ty};
    if (g->dead || !now)
    {
        g->stats.fused++;
        return a;
    }
    return gate_kept(g, a);
}

GateVal gate_element(Gate *g, const GateArray *from, GateVal index)
{
    if (!from->promise)
    {
        return gate_load_at(g, from->ty, from->place, index);
    }
    GatePromise p = g->promise[from->promise - 1];
    if (p.now.count)
    {
        return gate_load_at(g, p.now.ty, p.now.place, index);
    }
    GateVal x = gate_element(g, &p.from, index);
    return p.item(g->ctx, g, p.how, x);
}

GateArray gate_kept(Gate *g, GateArray a)
{
    if (!a.promise || g->dead)
    {
        return a;
    }
    uint32_t which = a.promise - 1;
    if (g->promise[which].now.count)
    {
        return g->promise[which].now;
    }
    g->promise[which].open = 0;
    if (g->promise[which].alone)
    {
        gate_keep_all(g); // the others first: not inside this loop
    }
    uint32_t bytes = a.count * (tear_bits[a.ty] / 8);
    GateArray now = {gate_area(g, bytes), 0, a.count, a.ty};
    GateCount c;
    g->stats.stored++;
    gate_count(g, &c, TY_U64, gate_number(TY_U64, 0), gate_number(TY_U64, a.count - 1));
    GateVal i = gate_get(g, c.var);
    gate_store_at(g, a.ty, now.place, i, gate_element(g, &a, i));
    gate_count_end(g, &c);
    g->promise[which].now = now;
    return now;
}

void gate_keep_all(Gate *g)
{
    for (uint32_t i = 0; i < g->npromise && !g->dead; i++)
    {
        if (g->promise[i].open)
        {
            GatePromise *p = &g->promise[i];
            gate_kept(g, (GateArray){0, i + 1, p->count, p->ty});
        }
    }
}

void gate_taken(Gate *g, GateArray a)
{
    if (a.promise)
    {
        g->promise[a.promise - 1].open = 0;
    }
}
