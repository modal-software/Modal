// stack_plan.c (v2): which functions check the stack before they run (panic.stack, guards.md §5).
//
// The stack of a program without recursion is known while compiling. A recursion through tail
// calls only (Modal's loops) runs in one frame. What is left is a cycle with a call that stays a
// call: the functions such a call enters, inside its strongly connected component, check the
// stack. Every turn of the cycle passes through one of them, and nothing else pays. A check
// inside a body is of the function that makes the call: a turn that ends before it pays nothing.
//
// Every cycle also has an edge that goes back, in a walk from its first function, to one the walk
// is still in. The functions those edges enter cover every turn too, and may be fewer (`few`): of
// two functions that call each other, one checks.
#include "v2/compiler/backend/stack_plan.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum
{
    ON_PATH = 1,
    GOES_BACK = 2,
};

size_t stack_plan(StackPlan *p, uint32_t root)
{
    size_t n = p->n;
    // Tarjan's components, iterative: a chain of calls is as long as the program has functions.
    uint32_t *mem = calloc(n ? n : 1, 9 * sizeof(uint32_t));
    if (!mem)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    uint32_t *seen = mem, *low = mem + n, *comp = mem + 2 * n; // (seen, comp: 0 until known)
    uint32_t *open = mem + 3 * n, *path = mem + 4 * n, *next = mem + 5 * n;
    // per function: the walk is in it, and an edge goes back to it; per component: how many check,
    // and how many would by the edges that go back
    uint32_t *state = mem + 6 * n, *checks = mem + 7 * n, *backs = mem + 8 * n;
    uint32_t counter = 0, nopen = 0, npath = 0;
    memset(p->guard, 0, n);
    if (p->group)
    {
        memset(p->group, 0, n * sizeof(uint32_t));
    }
    p->norder = 0;
    seen[root] = low[root] = ++counter;
    open[nopen++] = root;
    path[npath] = root;
    next[npath++] = p->first[root];
    state[root] = ON_PATH;
    while (npath)
    {
        uint32_t f = path[npath - 1];
        if (next[npath - 1] < p->first[f + 1])
        {
            uint32_t g = p->edges[next[npath - 1]++].to;
            if (!seen[g])
            {
                seen[g] = low[g] = ++counter;
                open[nopen++] = g;
                path[npath] = g;
                next[npath++] = p->first[g];
                state[g] = ON_PATH;
            }
            else
            {
                low[f] = !comp[g] && seen[g] < low[f] ? seen[g] : low[f];
                state[g] |= state[g] & ON_PATH ? GOES_BACK : 0;
            }
            continue;
        }
        npath--;
        state[f] &= ~(uint32_t)ON_PATH;
        p->order[p->norder++] = f;
        if (npath && low[f] < low[path[npath - 1]])
        {
            low[path[npath - 1]] = low[f];
        }
        if (low[f] == seen[f])
        {
            uint32_t m;
            do
            {
                m = open[--nopen];
                comp[m] = f + 1;
            } while (m != f);
        }
    }
    size_t guarded = 0;
    for (size_t i = 0; i < p->norder; i++)
    {
        uint32_t f = p->order[i];
        for (uint32_t e = p->first[f]; e < p->first[f + 1]; e++)
        {
            uint32_t g = p->edges[e].to;
            uint32_t at = p->inside ? f : g;
            if (!p->edges[e].tail && comp[g] == comp[f] && !p->guard[at])
            {
                p->guard[at] = 1;
                checks[comp[f] - 1]++;
                guarded++;
            }
        }
    }
    for (size_t i = 0; i < p->norder; i++)
    {
        uint32_t f = p->order[i], c = comp[f] - 1;
        backs[c] += (state[f] & GOES_BACK) != 0;
    }
    for (size_t i = 0; i < p->norder; i++)
    {
        uint32_t f = p->order[i], c = comp[f] - 1;
        if (p->group && checks[c])
        {
            p->group[f] = comp[f];
        }
        if (p->few && checks[c] && backs[c] < checks[c])
        {
            uint8_t is = (state[f] & GOES_BACK) != 0;
            guarded = guarded + is - p->guard[f];
            p->guard[f] = is;
        }
    }
    free(mem);
    return guarded;
}

void stack_plan_needs(const StackPlan *p, const uint64_t *own, const uint64_t *call, uint64_t *need)
{
    for (size_t i = 0; i < p->norder; i++)
    {
        need[p->order[i]] = own[p->order[i]];
    }
    // Callees first: one pass, but for a loop of tail calls, whose functions share the largest
    // need among them (it adds nothing per turn, so this ends).
    for (int changed = 1; changed;)
    {
        changed = 0;
        for (size_t i = 0; i < p->norder; i++)
        {
            uint32_t f = p->order[i];
            uint64_t most = need[f];
            for (uint32_t e = p->first[f]; e < p->first[f + 1]; e++)
            {
                const StackEdge *c = &p->edges[e];
                uint64_t below = need[c->to];
                if (p->guard[c->to])
                {
                    // (a check inside the body comes after the callee's own frame, and on a tail call too)
                    below = p->inside ? own[c->to] : c->tail ? below : 0;
                }
                uint64_t w = c->tail ? below : call[f] + below;
                most = w > most ? w : most;
            }
            changed |= most != need[f];
            need[f] = most;
        }
    }
}
