// backward.c (v3): see backward.h.
#include "v3/mir/backward.h"

#include <stdlib.h>
#include <string.h>

enum
{
    CALLS = 1,
    COMPARES = 2,
    TAKES = 4,   // the values given before it are its own
    IN_LOOP = 8, // how much more a read in a loop weighs
    ROOM = 4,    // registers a loop is to find for what it makes itself
};
static const uint8_t asked[MIR__COUNT] = {
    [MIR_call] = CALLS | TAKES,
    [MIR_callg] = CALLS | TAKES,
    [MIR_callf] = CALLS | TAKES,
    [MIR_sys] = CALLS | TAKES,
    [MIR_hold_str] = CALLS | TAKES,
    [MIR_trap_str] = TAKES, // (a stop never comes back)
    [MIR_copy] = CALLS,
    [MIR_zero] = CALLS,
    [MIR_err_name] = CALLS,
    [MIR_hold] = CALLS,
    [MIR_wr_uint] = CALLS,
    [MIR_wr_int] = CALLS,
    [MIR_wr_bool] = CALLS,
    [MIR_wr_str] = CALLS,
    [MIR_wr_ch] = CALLS,
    [MIR_wr_byte] = CALLS,
    [MIR_sk_ch] = CALLS,
    [MIR_sk_uint] = CALLS,
    [MIR_sk_int] = CALLS,
    [MIR_sk_bool] = CALLS,
    [MIR_sk_str] = CALLS,
    [MIR_eq] = COMPARES,
    [MIR_ne] = COMPARES,
    [MIR_lts] = COMPARES,
    [MIR_ltu] = COMPARES,
    [MIR_les] = COMPARES,
    [MIR_leu] = COMPARES,
    [MIR_not] = COMPARES,
};

int back_is_call(const MirInst *i)
{
    const int small = (i->op == MIR_copy || i->op == MIR_zero) && i->k >= 0 && i->k <= COPY_SMALL;
    return !small && asked[i->op] & CALLS;
}

int back_compares(int op)
{
    return asked[op] & COMPARES;
}

static void *room(void *p, uint32_t *have, uint32_t need, size_t size)
{
    if (*have >= need)
    {
        return p;
    }
    *have = 2 * need;
    p = realloc(p, (size_t)*have * size);
    if (!p)
    {
        fprintf(stderr, "modal3: no memory for the registers of a function\n");
        exit(70);
    }
    return p;
}

void back_end(Back *b)
{
    free(b->val), free(b->at), free(b->loop), free(b->state), free(b->keep);
    *b = (Back){0};
}

// ---- forward ------------------------------------------------------------------------------------

static void crossing(Back *b, BackVal *x)
{
    if (!x->crosses)
    {
        x->crosses = 1;
        const int op = x->def == NOWHERE ? MIR_move : b->f->code[x->def].op;
        b->ncross += op != MIR_const && op != MIR_data && op != MIR_bss;
    }
}

static void read_at(Back *b, uint32_t v, uint32_t calls)
{
    BackVal *x = &b->val[v];
    x->reads++, x->weight++;
    if (calls > x->calls)
    {
        crossing(b, x);
    }
}

// Instruction pc jumps back to `top`.
static void closed(Back *b, uint32_t top, uint32_t pc)
{
    const MirFunc *f = b->f;
    for (uint32_t l = b->nloop; l-- > 0;)
    {
        BackLoop *in = &b->loop[l];
        if (in->end == NOWHERE)
        {
            continue;
        }
        if (in->end < top)
        {
            break;
        }
        b->plain |= in->top < top; // (they cross)
        in->end = in->top == top ? NOWHERE : in->end;
    }
    b->loop = room(b->loop, &b->loops, b->nloop + 1, sizeof(BackLoop));
    BackLoop *l = &b->loop[b->nloop++];
    *l = (BackLoop){.top = top, .end = pc, .keep = b->nkeep, .parent = NOWHERE};
    b->at[top].top = 1;
    b->keep = room(b->keep, &b->keeps, b->nkeep + 2 * (pc - top + 1), sizeof(uint32_t));
    b->stamp++;
    const int calls = b->calls > b->at[top].calls;
    for (uint32_t at = top; at <= pc; at++)
    {
        const MirInst *i = &f->code[at];
        const MirInfo *info = &mir_info[i->op];
        const int32_t of[2] = {info->role[1] == MIR_ROLE_R ? i->a : 0,
                               info->role[2] == MIR_ROLE_R ? i->b : 0};
        for (int n = 0; n < 2; n++)
        {
            BackVal *x = &b->val[of[n]];
            if (!of[n] || x->stamp == b->stamp)
            {
                continue;
            }
            x->stamp = b->stamp;
            x->weight = x->weight < 1u << 24 ? x->weight * IN_LOOP : x->weight;
            if (x->first <= top)
            {
                b->keep[b->nkeep++] = (uint32_t)of[n];
                if (calls)
                {
                    crossing(b, x);
                }
            }
        }
    }
    l->keeps = b->nkeep - l->keep;
}

void back_read(Back *b, const BackMachine *m, const MirFunc *f, int plain, int tails)
{
    b->val = room(b->val, &b->vals, f->nregs + 1, sizeof(BackVal));
    b->at = room(b->at, &b->ats, f->len + 2, sizeof(BackAt));
    b->machine = m, b->f = f;
    b->nloop = b->nstate = b->nkeep = b->stamp = b->ncross = b->calls = b->to_end = 0;
    b->plain = (uint8_t)plain, b->result = 1, b->guards = 0, b->lost = 0;
    b->stack_at = b->jump_at = NOWHERE;
    for (uint32_t v = 0; v <= f->nregs; v++)
    {
        b->val[v] = (BackVal){.def = v <= f->nargs ? NOWHERE : 0,
                              .kind = v <= f->nargs ? VAL_VAR : VAL_ASK,
                              .slot = NOWHERE,
                              .reg = REG_NONE};
    }
    for (uint32_t pc = 0; pc <= f->len + 1; pc++)
    {
        b->at[pc] = (BackAt){.from = NOWHERE};
    }
    if (f->nframe || f->fp > f->nargs) // (what has no bytes has an address too)
    {
        b->val[f->fp] =
            (BackVal){.def = NOWHERE, .kind = VAL_FRAME, .slot = NOWHERE, .reg = REG_NONE};
    }
    b->val[0].many = 1;
    uint32_t args = 0;
    int after = 0; // register 0 was just written
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *i = &f->code[pc];
        const MirInfo *info = &mir_info[i->op];
        BackAt *at = &b->at[pc];
        at->calls = b->calls;
        if (at->skip)
        {
            after = 0;
            continue;
        }
        if (info->role[1] == MIR_ROLE_R)
        {
            read_at(b, (uint32_t)i->a, b->calls);
            b->result &= i->a != 0;
        }
        if (info->role[2] == MIR_ROLE_R)
        {
            read_at(b, (uint32_t)i->b, b->calls);
            b->result &= i->b != 0;
        }
        uint32_t end;
        if (i->op == MIR_call && i->b == 1 && tails && mir_tail_at(f, pc, &end) &&
            b->at[pc + 1].from == NOWHERE && (end == f->len || b->at[end].from == NOWHERE))
        {
            at->tail = 1;
            for (uint32_t n = pc + 1; n <= end && n < f->len; n++)
            {
                b->at[n].skip = 1;
            }
        }
        if (b->jump_at == NOWHERE && (i->op == MIR_jump || at->tail))
        {
            b->jump_at = pc;
        }
        b->calls += back_is_call(i) && !at->tail; // (nobody comes back from that one)
        args += i->op == MIR_arg;
        b->guards |= i->op == MIR_callg || i->op == MIR_callf;
        b->lost |= i->op == MIR_stack && b->stack_at != NOWHERE;
        b->stack_at = i->op == MIR_stack ? pc : b->stack_at;
        if (asked[i->op] & TAKES)
        {
            at->args = args & 0xfffffff, args = 0;
        }
        if (info->role[3] == MIR_ROLE_T)
        {
            const uint32_t to = (uint32_t)i->k;
            // (nobody else may come to the jump that follows a write of the result)
            b->result &= !(to <= pc && to && mir_info[f->code[to - 1].op].role[0] == MIR_ROLE_W &&
                           f->code[to - 1].d == 0);
            if (to <= pc)
            {
                b->lost |= b->at[to].skip; // (into the end of a tail call)
                closed(b, to, pc);
                at = &b->at[pc];
            }
            else
            {
                b->at[to].from = b->at[to].from < pc ? b->at[to].from : pc;
                b->to_end += to == f->len && (i->op != MIR_jump || !after);
            }
        }
        after = 0;
        if (info->role[0] != MIR_ROLE_W)
        {
            continue;
        }
        BackVal *d = &b->val[i->d];
        if (i->d == 0)
        {
            const MirInst *next = i + 1;
            b->result &= pc + 1 == f->len || (next->op == MIR_jump && (uint32_t)next->k == f->len &&
                                              b->at[pc + 1].from == NOWHERE);
            after = 1;
            continue;
        }
        d->last_def = pc + 1;
        if (d->first || d->def == NOWHERE)
        {
            d->many = 1, d->weight++; // (in the frame, a write costs what a read does)
            d->kind = VAL_VAR;
        }
        else
        {
            d->def = pc, d->first = pc + 1, d->calls = b->calls;
        }
    }
    b->at[f->len].calls = b->calls;
    b->stack_at = b->calls ? b->stack_at : NOWHERE; // (a function that calls nobody is on it once)
    // now, at the end
    memset(b->has, 0xff, sizeof(b->has));
    b->in_loop = NOWHERE, b->next_loop = b->nloop;
    b->nslots = 0, b->used = b->nload = b->locked = 0;
    b->budget = b->nloop && f->nregs > m->nfree ? m->nsaved : b->ncross;
    b->budget = b->budget < m->nsaved && !b->guards ? b->budget : m->nsaved;
    b->used = b->guards ? m->nsaved : 0;
}

// What v is, when that is the same number or place in the frame every time.
static ValKind settled(Back *b, uint32_t v, int depth)
{
    BackVal *x = &b->val[v];
    if (x->kind != VAL_ASK)
    {
        return (ValKind)x->kind;
    }
    x->kind = VAL_VAR;
    if (x->many || !x->first || depth > 12)
    {
        return VAL_VAR;
    }
    const MirInst *i = &b->f->code[x->def];
    ValKind of, and;
    switch ((MirOp)i->op)
    {
    case MIR_const:
        x->kind = VAL_NUMBER, x->k = i->k;
        break;
    case MIR_data:
        x->kind = VAL_NUMBER, x->k = (int64_t)(b->machine->data + (uint64_t)i->k);
        break;
    case MIR_bss:
        x->kind = VAL_NUMBER, x->k = (int64_t)(b->machine->bss + (uint64_t)i->k);
        break;
    case MIR_move:
    case MIR_addi:
        of = settled(b, (uint32_t)i->a, depth + 1);
        x->kind = (uint8_t)of;
        x->k = (int64_t)((uint64_t)b->val[i->a].k + (i->op == MIR_addi ? (uint64_t)i->k : 0));
        break;
    case MIR_add:
        of = settled(b, (uint32_t)i->a, depth + 1), and = settled(b, (uint32_t)i->b, depth + 1);
        if (of != VAL_VAR && and != VAL_VAR && (of == VAL_NUMBER || and == VAL_NUMBER))
        {
            x->kind = of == VAL_FRAME || and == VAL_FRAME ? VAL_FRAME : VAL_NUMBER;
            x->k = (int64_t)((uint64_t)b->val[i->a].k + (uint64_t)b->val[i->b].k);
        }
        break;
    default:
        break;
    }
    return (ValKind)x->kind;
}

ValKind back_kind(Back *b, uint32_t v)
{
    return settled(b, v, 0);
}

// ---- backward -----------------------------------------------------------------------------------

static void keep(Back *b, BackVal *x)
{
    x->kept = 1;
    if (x->slot == NOWHERE)
    {
        x->slot = b->nslots++;
    }
}

void back_keep(Back *b, uint32_t v)
{
    keep(b, &b->val[v]);
}

void back_leave(Back *b, uint32_t reg)
{
    const uint32_t v = b->has[reg];
    keep(b, &b->val[v]);
    b->load[b->nload++] = (BackLoad){(uint8_t)reg, v};
    b->val[v].reg = REG_NONE, b->has[reg] = NOWHERE;
}

void back_free(Back *b, uint32_t v)
{
    BackVal *x = &b->val[v];
    if (x->reg < REG_MOST && b->has[x->reg] == v)
    {
        b->has[x->reg] = NOWHERE;
    }
    x->reg = REG_NONE;
}

// May what is in reg leave it at pc? Every write of it from here on would have to go to its home.
static int may_leave(const Back *b, uint32_t reg, uint32_t pc)
{
    const BackVal *x = &b->val[b->has[reg]];
    return !(b->locked >> reg & 1) && (x->kept || x->last_def <= pc) &&
           b->nload < sizeof(b->load) / sizeof(*b->load);
}

static int is_saved(const Back *b, uint32_t reg)
{
    for (uint32_t n = 0; n < b->budget; n++)
    {
        if (b->machine->saved[n] == reg)
        {
            return 1;
        }
    }
    return 0;
}

static uint8_t empty(const Back *b, const uint8_t *of, uint32_t n, uint32_t from)
{
    for (uint32_t k = 0; k < n; k++)
    {
        const uint32_t r = (from + k) % n;
        if (b->has[of[r]] == NOWHERE && !(b->locked >> of[r] & 1))
        {
            return of[r];
        }
    }
    return REG_NONE;
}

// The one of least weight that may leave, if it is less than `weight`.
static uint8_t least(const Back *b, const uint8_t *of, uint32_t n, uint32_t pc, uint32_t weight)
{
    uint8_t found = REG_NONE;
    for (uint32_t r = 0; r < n; r++)
    {
        const uint32_t v = b->has[of[r]];
        if (v != NOWHERE && b->val[v].weight < weight && may_leave(b, of[r], pc))
        {
            found = of[r], weight = b->val[v].weight;
        }
    }
    return found;
}

// The one of least weight among those whose home has them.
static uint8_t at_home(const Back *b, const uint8_t *of, uint32_t n)
{
    uint8_t found = REG_NONE;
    uint32_t weight = NOWHERE;
    for (uint32_t r = 0; r < n; r++)
    {
        const uint32_t v = b->has[of[r]];
        if (v != NOWHERE && b->val[v].kept && b->val[v].weight < weight &&
            !(b->locked >> of[r] & 1) && b->nload < sizeof(b->load) / sizeof(*b->load))
        {
            found = of[r], weight = b->val[v].weight;
        }
    }
    return found;
}

uint8_t back_need(Back *b, uint32_t v, uint32_t pc, uint8_t hint)
{
    BackVal *x = &b->val[v];
    const BackMachine *m = b->machine;
    if (x->reg != REG_NONE)
    {
        b->locked |= x->reg < REG_MOST ? 1u << x->reg : 0;
        return x->reg;
    }
    if (b->plain || v == 0)
    {
        keep(b, x);
        return REG_NONE;
    }
    // (a call between its first write and here: only what is given back will do, or a home)
    const int across = b->at[pc].calls > x->calls;
    if (across &&
        b->guards) // (a boundary may be one of them, and nothing outlives a stop but in the frame)
    {
        keep(b, x);
    }
    uint8_t r = REG_NONE;
    if ((hint >= REG_MOST || b->has[hint] != NOWHERE) && x->def == NOWHERE && v <= m->nargs)
    {
        hint = m->args[v - 1]; // (where it comes in)
    }
    if (hint < REG_MOST && b->has[hint] == NOWHERE && !(b->locked >> hint & 1) &&
        (!across || x->kept || is_saved(b, hint)))
    {
        r = hint;
    }
    if (across)
    {
        r = r != REG_NONE && is_saved(b, r) ? r : empty(b, m->saved, b->budget, 0);
        if (r == REG_NONE && !x->kept)
        {
            r = least(b, m->saved, b->budget, pc, x->weight);
        }
        if (r == REG_NONE)
        {
            keep(b, x);
        }
    }
    r = r != REG_NONE ? r : empty(b, m->free, m->nfree, b->f->nargs % m->nfree);
    r = r != REG_NONE ? r : empty(b, m->saved, b->budget, 0);
    if (r == REG_NONE &&
        !x->kept) // (one that is at home already costs a load, and this one a store too)
    {
        r = at_home(b, m->free, m->nfree);
        r = r != REG_NONE ? r : at_home(b, m->saved, b->budget);
    }
    if (r == REG_NONE)
    {
        const uint8_t f = least(b, m->free, m->nfree, pc, x->weight);
        const uint8_t s =
            least(b, m->saved, b->budget, pc, f == REG_NONE ? x->weight : b->val[b->has[f]].weight);
        r = s != REG_NONE ? s : f;
    }
    if (r == REG_NONE)
    {
        keep(b, x);
        return REG_NONE;
    }
    if (b->has[r] != NOWHERE)
    {
        back_leave(b, r);
    }
    b->has[r] = v, x->reg = r, b->locked |= 1u << r;
    for (uint32_t n = b->used; n < b->budget; n++)
    {
        b->used = m->saved[n] == r ? n + 1 : b->used;
    }
    return r;
}

// ---- loops and jumps ----------------------------------------------------------------------------

void back_enter_loop(Back *b, uint32_t pc)
{
    while (b->next_loop && b->loop[b->next_loop - 1].end == NOWHERE)
    {
        b->next_loop--;
    }
    if (b->plain || !b->next_loop || b->loop[b->next_loop - 1].end != pc)
    {
        return;
    }
    BackLoop *l = &b->loop[b->next_loop - 1];
    l->parent = b->in_loop, b->in_loop = --b->next_loop;
    uint32_t *vals = &b->keep[l->keep], n = 0;
    b->stamp++;
    for (uint32_t k = 0; k < l->keeps; k++) // (the heaviest first)
    {
        const uint32_t v = vals[k];
        if (back_kind(b, v) != VAL_VAR)
        {
            continue;
        }
        b->val[v].stamp = b->stamp;
        uint32_t at = n++;
        if (at >= REG_MOST) // (of the others the order says nothing: there is no register for them)
        {
            vals[at] = v, at = REG_MOST - 1;
            if (b->val[v].weight <= b->val[vals[at]].weight)
            {
                continue;
            }
            vals[n - 1] = vals[at];
        }
        for (; at > 0 && b->val[vals[at - 1]].weight < b->val[v].weight; at--)
        {
            vals[at] = vals[at - 1];
        }
        vals[at] = v;
    }
    uint32_t used = 0, held = 0;
    for (uint32_t r = 0; r < REG_MOST; r++)
    {
        used += b->has[r] != NOWHERE;
        held += b->has[r] != NOWHERE && b->val[b->has[r]].stamp == b->stamp;
    }
    // What only goes through the loop leaves its register to who works in it.
    const uint32_t most = b->machine->nfree + b->budget;
    while (used + (n - held) + ROOM > most)
    {
        uint8_t out = REG_NONE;
        uint32_t weight = NOWHERE;
        for (uint32_t r = 0; r < REG_MOST; r++)
        {
            const uint32_t v = b->has[r];
            if (v != NOWHERE && b->val[v].stamp != b->stamp && b->val[v].first <= l->top &&
                b->val[v].weight < weight && may_leave(b, r, pc))
            {
                out = (uint8_t)r, weight = b->val[v].weight;
            }
        }
        if (out == REG_NONE)
        {
            break;
        }
        back_leave(b, out);
        used--;
    }
    for (uint32_t k = 0; k < n; k++)
    {
        back_need(b, vals[k], pc, REG_NONE);
    }
    b->locked = 0;
    memcpy(l->has, b->has, sizeof(l->has));
}

void back_loop_top(Back *b, uint32_t pc)
{
    while (b->in_loop != NOWHERE && b->loop[b->in_loop].top == pc)
    {
        const BackLoop *l = &b->loop[b->in_loop];
        for (uint32_t r = 0; r < REG_MOST; r++)
        {
            const uint32_t v = b->has[r], u = l->has[r];
            if (u != NOWHERE && u != v && b->val[u].first <= pc && !b->val[u].kept)
            {
                b->lost = 1;
            }
            if (v != NOWHERE && v != u)
            {
                b->lost |= !b->val[v].kept;
                back_leave(b, r);
            }
        }
        b->in_loop = l->parent;
    }
}

int back_state(Back *b, uint32_t pc)
{
    BackAt *at = &b->at[pc];
    if (b->plain)
    {
        return 1;
    }
    if (b->in_loop != NOWHERE && at->from < b->loop[b->in_loop].top)
    {
        return 0;
    }
    b->state = room(b->state, &b->states, b->nstate + 1, sizeof(BackState));
    memcpy(b->state[b->nstate].has, b->has, sizeof(b->has));
    at->state = b->nstate++;
    return 1;
}

uint32_t back_edge(Back *b, uint32_t pc, uint32_t to, BackLoad out[REG_MOST])
{
    if (to == b->f->len || b->plain)
    {
        return 0;
    }
    const uint32_t *has = b->state ? b->state[b->at[to].state].has : NULL;
    for (uint32_t l = b->in_loop; to <= pc && l != NOWHERE; l = b->loop[l].parent)
    {
        has = b->loop[l].top == to ? b->loop[l].has : has;
    }
    uint32_t n = 0;
    for (uint32_t r = 0; r < REG_MOST; r++)
    {
        const uint32_t v = has[r];
        if (v == NOWHERE || b->val[v].reg == r || b->val[v].first > pc)
        {
            continue; // (one that is written further on is not read there)
        }
        b->lost |= !b->val[v].kept;
        out[n++] = (BackLoad){(uint8_t)r, v};
    }
    return n;
}
