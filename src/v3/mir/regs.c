// regs.c (v3): where each value of a function is while it runs (regs.h).
#include "v3/mir/regs.h"

#include <stdlib.h>
#include <string.h>

enum // what the plan asks of an instruction, by its operation
{
    LEAVES = 3,    // (RegLeaves)
    SETTLES = 4,   // what it gives may be the same every time
    COMPARES = 8,  // it can be one with the branch that reads it
    ADDRESSES = 16 // a is an address, with k more
};
static const uint8_t asked[MIR__COUNT] = {
    [MIR_call] = LEAVES_NONE,     [MIR_callg] = LEAVES_NONE,     [MIR_callf] = LEAVES_NONE,
    [MIR_copy] = LEAVES_SAVED,    [MIR_zero] = LEAVES_SAVED,     [MIR_err_name] = LEAVES_SAVED,
    [MIR_divs] = LEAVES_SAVED, // (by its stencil: x64.c)
    [MIR_hold] = LEAVES_SAVED,    [MIR_hold_str] = LEAVES_SAVED, [MIR_sys] = LEAVES_SAVED,
    [MIR_wr_uint] = LEAVES_SAVED, [MIR_wr_int] = LEAVES_SAVED,   [MIR_wr_bool] = LEAVES_SAVED,
    [MIR_wr_str] = LEAVES_SAVED,  [MIR_wr_ch] = LEAVES_SAVED,    [MIR_wr_byte] = LEAVES_SAVED,
    [MIR_sk_ch] = LEAVES_SAVED,   [MIR_sk_uint] = LEAVES_SAVED,  [MIR_sk_int] = LEAVES_SAVED,
    [MIR_sk_bool] = LEAVES_SAVED, [MIR_sk_str] = LEAVES_SAVED, // (a stop never comes back)
    [MIR_const] = SETTLES,        [MIR_data] = SETTLES,          [MIR_bss] = SETTLES,
    [MIR_move] = SETTLES,         [MIR_add] = SETTLES,           [MIR_addi] = SETTLES,
    [MIR_eq] = COMPARES,          [MIR_ne] = COMPARES,           [MIR_lts] = COMPARES,
    [MIR_ltu] = COMPARES,         [MIR_les] = COMPARES,          [MIR_leu] = COMPARES,
    [MIR_not] = COMPARES,         [MIR_load] = ADDRESSES,        [MIR_store] = ADDRESSES,
    [MIR_ld8u] = ADDRESSES,       [MIR_ld8s] = ADDRESSES,        [MIR_ld16u] = ADDRESSES,
    [MIR_ld16s] = ADDRESSES,      [MIR_ld32u] = ADDRESSES,       [MIR_ld32s] = ADDRESSES,
    [MIR_st8] = ADDRESSES,        [MIR_st16] = ADDRESSES,        [MIR_st32] = ADDRESSES,
};

RegLeaves regs_after(const MirInst *i)
{
    const int small = (i->op == MIR_copy || i->op == MIR_zero) && i->k >= 0 && i->k <= COPY_SMALL;
    return small ? LEAVES_ALL : (RegLeaves)(asked[i->op] & LEAVES);
}

static void *room(void *p, uint32_t *have, uint32_t need, size_t size)
{
    if (*have >= need)
    {
        return p;
    }
    free(p);
    *have = 2 * need;
    p = malloc((size_t)*have * size);
    if (!p)
    {
        fprintf(stderr, "modal3: no memory for the registers of a function\n");
        exit(70);
    }
    return p;
}

void regs_end(Regs *r)
{
    free(r->val), free(r->at), free(r->span), free(r->loop);
    *r = (Regs){0};
}

// ---- forward: who is written once, what is always the same, where the loops are
// ------------------

// What the instruction gives, when that is the same number or place in the frame every time.
static void settle(Regs *r, const RegMachine *m, const MirInst *i)
{
    RegVal *d = &r->val[i->d];
    const RegVal *a = &r->val[i->a], *b = &r->val[i->b];
    switch ((MirOp)i->op)
    {
    case MIR_const:
        d->kind = VAL_NUMBER, d->k = i->k;
        break;
    case MIR_data:
        d->kind = VAL_NUMBER, d->k = (int64_t)(m->data + (uint64_t)i->k);
        break;
    case MIR_bss:
        d->kind = VAL_NUMBER, d->k = (int64_t)(m->bss + (uint64_t)i->k);
        break;
    case MIR_move:
        d->kind = a->kind, d->k = a->k;
        break;
    case MIR_addi:
        d->kind = a->kind, d->k = (int64_t)((uint64_t)a->k + (uint64_t)i->k);
        break;
    case MIR_add:
        if (a->kind != VAL_VAR && b->kind != VAL_VAR && a->kind + b->kind < 2 * VAL_FRAME)
        {
            d->kind = a->kind > b->kind ? a->kind : b->kind;
            d->k = (int64_t)((uint64_t)a->k + (uint64_t)b->k);
        }
        break;
    default:
        break;
    }
}

static void forward(Regs *r, const RegMachine *m, const MirFunc *f)
{
    for (uint32_t pc = 0; pc <= f->len; pc++)
    {
        r->at[pc] = (RegAt){.spans = NOWHERE, .jump_from = NOWHERE};
    }
    for (uint32_t v = 0; v < f->nregs; v++)
    {
        r->val[v] = (RegVal){.def = NOWHERE,
                             .next_def = NOWHERE,
                             .slot = NOWHERE,
                             .span_run = NOWHERE,
                             .first = NOWHERE};
    }
    for (uint32_t v = 0; v <= f->nargs; v++)
    {
        r->val[v].ndef = 1, r->val[v].slot = v;
    }
    if (f->nframe || f->fp > f->nargs) // (what has no bytes has an address too)
    {
        r->val[f->fp].ndef = 1, r->val[f->fp].kind = VAL_FRAME;
    }
    uint32_t run = 0, helps = 0;
    int again = 0;
    r->result = 1;
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *i = &f->code[pc];
        const MirInfo *info = &mir_info[i->op];
        RegAt *at = &r->at[pc];
        at->run = run, at->helps = helps;
        const RegLeaves leaves = regs_after(i);
        run += leaves == LEAVES_NONE, helps += leaves == LEAVES_SAVED;
        if (info->role[3] == MIR_ROLE_T)
        {
            RegAt *to = &r->at[i->k];
            to->jump_from = to->jump_from < pc ? to->jump_from : pc;
            to->jump_to = pc;
            r->result &= !to->after_result;
            if ((uint32_t)i->k <= pc)
            {
                to->loop_end = pc;
            }
        }
        if ((info->role[1] == MIR_ROLE_R && i->a == 0) ||
            (info->role[2] == MIR_ROLE_R && i->b == 0))
        {
            r->result = 0;
        }
        if (info->role[0] != MIR_ROLE_W)
        {
            continue;
        }
        RegVal *d = &r->val[i->d];
        if (i->d == 0)
        {
            const MirInst *next = i + 1; // (nobody else may come to that jump)
            r->result &= pc + 1 == f->len || (next->op == MIR_jump && (uint32_t)next->k == f->len &&
                                              at[1].jump_from == NOWHERE);
            at[1].after_result = pc + 1 < f->len;
            d->ndef = 2;
            continue;
        }
        if (d->ndef)
        {
            again |= d->kind != VAL_VAR; // (what was made of it is not what it seemed)
            d->ndef = 2, d->kind = VAL_VAR;
            continue;
        }
        d->ndef = 1, d->def = pc;
        if (asked[i->op] & SETTLES)
        {
            settle(r, m, i);
        }
    }
    r->at[f->len].run = run, r->at[f->len].helps = helps;
    for (uint32_t pc = 0; again && pc < f->len; pc++)
    {
        const MirInst *i = &f->code[pc];
        if (mir_info[i->op].role[0] == MIR_ROLE_W && r->val[i->d].ndef == 1)
        {
            r->val[i->d].kind = VAL_VAR;
            settle(r, m, i);
        }
    }
}

// ---- backward: who reads what, and from where to where
// -------------------------------------------

typedef struct
{
    Regs *r;
    const MirFunc *f;
    uint32_t loop;      // the innermost loop around here (NOWHERE: none)
    uint32_t block_end; // the last instruction that runs whenever this one does
} Walk;

static uint32_t weight(const Regs *r, uint32_t loop)
{
    uint32_t depth = loop == NOWHERE ? 0 : r->loop[loop].depth;
    return 1u << 3 * (depth < 6 ? depth : 6);
}

// Value v is needed at instruction pc, in the stretch `run`.
static RegSpan *needed(const Walk *w, uint32_t v, uint32_t pc, uint32_t run)
{
    Regs *r = w->r;
    RegVal *x = &r->val[v];
    if (x->span_run != run)
    {
        x->span_run = run, x->span = r->nspan++;
        r->span[x->span] = (RegSpan){.val = v,
                                     .from = pc,
                                     .to = pc,
                                     .from_loop = w->loop,
                                     .to_loop = w->loop,
                                     .reg = REG_NONE};
    }
    RegSpan *s = &r->span[x->span];
    if (x->first == NOWHERE)
    {
        x->last = pc + 1, x->last_loop = w->loop;
    }
    if (pc < s->from)
    {
        s->from = pc, s->from_loop = w->loop;
    }
    if (pc > s->to)
    {
        s->to = pc, s->to_loop = w->loop;
    }
    if (pc + 1 > x->last)
    {
        x->last = pc + 1, x->last_loop = w->loop;
    }
    if (pc + 1 < x->first)
    {
        x->first = pc + 1, x->first_run = run;
    }
    return s;
}

// part: the reader can compute v itself.
static void reads(const Walk *w, uint32_t v, uint32_t pc, int part)
{
    RegVal *x = &w->r->val[v];
    if (x->kind != VAL_VAR)
    {
        return;
    }
    if (!x->read)
    {
        x->read_from = x->read_to = pc;
    }
    x->read_from = pc < x->read_from ? pc : x->read_from;
    x->read_to = pc > x->read_to ? pc : x->read_to;
    x->read = 1, x->whole |= !part;
    RegSpan *s = needed(w, v, pc, w->r->at[pc].run);
    s->reads += weight(w->r, w->loop);
    if (s->from == pc)
    {
        s->starts_written = 0;
    }
}

static void writes(const Walk *w, uint32_t v, uint32_t pc)
{
    const RegAt *at = &w->r->at[pc];
    RegSpan *s = needed(w, v, pc, at->run + (regs_after(&w->f->code[pc]) == LEAVES_NONE));
    s->weight += weight(w->r, w->loop);
    s->starts_written = s->from == pc;
    w->r->val[v].next_def = pc;
}

static const MirInst *made_by(const Regs *r, const MirFunc *f, uint32_t v)
{
    const RegVal *x = &r->val[v];
    return x->ndef == 1 && x->def != NOWHERE ? &f->code[x->def] : NULL;
}

int regs_scaled(const Regs *r, const MirFunc *f, uint32_t v, uint32_t *of, uint32_t *power)
{
    const MirInst *i = made_by(r, f, v);
    if (!i || i->op != MIR_mul || regs_is_number(r, i->a) == regs_is_number(r, i->b))
    {
        return 0;
    }
    const int64_t k = r->val[regs_is_number(r, i->a) ? i->a : i->b].k;
    *of = (uint32_t)(regs_is_number(r, i->a) ? i->b : i->a);
    *power = k == 2 ? 1 : k == 4 ? 2 : 3;
    return (k == 2 || k == 4 || k == 8) && r->val[*of].kind == VAL_VAR;
}

// Is v a value plus a number (so an address made of it has room for one value more)?
static int moved(const Regs *r, const MirFunc *f, uint32_t v)
{
    const MirInst *i = made_by(r, f, v);
    return i && (i->op == MIR_addi ||
                 (i->op == MIR_add && (regs_is_number(r, i->a) || regs_is_number(r, i->b))));
}

// The sum of a and b, read at pc. inside: as an address.
static void reads_sum(const Walk *w, uint32_t a, uint32_t b, uint32_t pc, int inside)
{
    uint32_t of, power;
    const int number_a = w->r->val[a].kind == VAL_NUMBER;
    if (number_a || w->r->val[b].kind == VAL_NUMBER)
    {
        const uint32_t v = number_a ? b : a;
        reads(w, v, pc,
              regs_fits(w->r->val[number_a ? a : b].k) && regs_scaled(w->r, w->f, v, &of, &power));
        return;
    }
    const int scaled_b = regs_scaled(w->r, w->f, b, &of, &power);
    const int scaled_a = !scaled_b && regs_scaled(w->r, w->f, a, &of, &power);
    const uint32_t base = scaled_a ? b : a;
    w->r->val[base].indexed |= inside;
    reads(w, b, pc, scaled_b || (scaled_a && inside && moved(w->r, w->f, b)));
    reads(w, a, pc, scaled_a || (inside && moved(w->r, w->f, a) && w->r->val[b].kind != VAL_FRAME));
}

// Is u at `to` what it is here?
static int steady(const Regs *r, uint32_t u, uint32_t to)
{
    return r->val[u].ndef == 1 || r->val[u].next_def >= to;
}

// Can every reader of the value that instruction pc writes compute it itself? Then they read what
// it reads.
static int in_parts(const Walk *w, uint32_t pc)
{
    Regs *r = w->r;
    const MirInst *i = &w->f->code[pc];
    RegVal *d = &r->val[i->d];
    const int add = i->op == MIR_add || i->op == MIR_addi;
    if (d->ndef != 1 || d->kind != VAL_VAR || !d->read || d->whole || d->read_to > w->block_end ||
        r->at[d->read_to].run != r->at[pc].run)
    {
        return 0;
    }
    uint32_t index, power;
    if (i->op == MIR_mul && regs_scaled(r, w->f, (uint32_t)i->d, &index, &power) &&
        steady(r, index, d->read_to))
    {
        reads(w, index, d->read_to, 0);
        reads(w, index, d->read_from, 0);
    }
    else if (add && steady(r, (uint32_t)i->a, d->read_to) &&
             (i->op == MIR_addi || steady(r, (uint32_t)i->b, d->read_to)))
    {
        const uint32_t at[2] = {d->read_to, d->read_from};
        const int sum = i->op == MIR_add && !regs_is_number(r, i->a) && !regs_is_number(r, i->b);
        const uint32_t of = (uint32_t)(i->op == MIR_add && regs_is_number(r, i->a) ? i->b : i->a);
        for (int e = 0; e < 2; e++)
        {
            if (sum)
            {
                reads_sum(w, (uint32_t)i->a, (uint32_t)i->b, at[e], 1);
                continue;
            }
            r->val[of].indexed |= d->indexed; // (an address has room for one such value)
            reads(w, of, at[e], !d->indexed || moved(r, w->f, of));
        }
    }
    else
    {
        return 0;
    }
    d->kind = VAL_PART;
    return 1;
}

// Returns 0 when a loop is entered in the middle, or two of them cross.
static int backward(Regs *r, const MirFunc *f)
{
    Walk w = {r, f, NOWHERE, f->len};
    for (uint32_t pc = f->len; pc-- > 0;)
    {
        const MirInst *i = &f->code[pc];
        const MirInfo *info = &mir_info[i->op];
        RegAt *at = &r->at[pc];
        if (info->kind == MIR_KIND_CTL || at[1].jump_from != NOWHERE)
        {
            w.block_end = pc;
        }
        if (info->role[3] == MIR_ROLE_T && r->at[i->k].loop_end == pc && (uint32_t)i->k <= pc)
        {
            const uint32_t up = w.loop;
            if (up != NOWHERE && (uint32_t)i->k < r->loop[up].top)
            {
                return 0;
            }
            r->loop[r->nloop] =
                (RegLoop){(uint32_t)i->k, pc, up, up == NOWHERE ? 1 : r->loop[up].depth + 1,
                          r->at[pc].run != r->at[i->k].run};
            w.loop = r->nloop++;
        }
        if (at->jump_from != NOWHERE && w.loop != NOWHERE)
        {
            const RegLoop *in = &r->loop[w.loop];
            in = in->top != pc ? in : in->parent == NOWHERE ? NULL : &r->loop[in->parent];
            if (in && (at->jump_from < in->top || at->jump_to > in->end))
            {
                return 0;
            }
        }
        if (!at->skip)
        {
            RegVal *d = info->role[0] == MIR_ROLE_W ? &r->val[i->d] : NULL;
            const int needless = !(info->fx & ~MIR_FX_MEMR);
            if (d && ((d->kind == VAL_NUMBER || d->kind == VAL_FRAME) ||
                      (needless && d->ndef == 1 && !d->read && d->kind == VAL_VAR && !at->fused) ||
                      in_parts(&w, pc)))
            {
                at->skip = 1;
            }
            else
            {
                if (d && d->kind == VAL_VAR && !at->fused && !(i->d == 0 && r->result))
                {
                    writes(&w, (uint32_t)i->d, pc);
                }
                const RegVal *a = info->role[1] == MIR_ROLE_R ? &r->val[i->a] : NULL;
                const int before = pc > 0 && at->jump_from == NOWHERE && a && a->ndef == 1 &&
                                   a->kind == VAL_VAR && a->def == pc - 1 && !a->read;
                if (before && (i->op == MIR_br_if || i->op == MIR_br_ifz) &&
                    asked[i[-1].op] & COMPARES)
                {
                    at[-1].fused = 1, at->skip = 1;
                }
                else if (before && i->op == MIR_move && i->d == 0 && r->result)
                {
                    r->val[i->a].kind = VAL_RESULT, r->val[i->a].read = 1, at->skip = 1;
                }
                else if (i->op == MIR_add)
                {
                    reads_sum(&w, (uint32_t)i->a, (uint32_t)i->b, pc, 0);
                }
                else
                {
                    if (info->role[2] == MIR_ROLE_R)
                    {
                        reads(&w, (uint32_t)i->b, pc, 0);
                    }
                    if (a)
                    {
                        reads(&w, (uint32_t)i->a, pc, asked[i->op] & ADDRESSES);
                    }
                }
            }
        }
        while (w.loop != NOWHERE && r->loop[w.loop].top == pc)
        {
            w.loop = r->loop[w.loop].parent;
        }
    }
    return 1;
}

// ---- who gets a register ------------------------------------------------------------------------

// From where to where the value needs its register, now that the loops are known: alive where a
// loop starts, it is alive in all of it.
static void widen(Regs *r, const MirFunc *f, RegSpan *s)
{
    RegVal *x = &r->val[s->val];
    const int given = s->val <= f->nargs; // (by who calls: it has a home from the start)
    if (given)
    {
        x->first = 0, x->first_run = 0;
    }
    uint32_t end = x->last - 1, run = x->last == x->first ? x->first_run : r->at[end].run;
    for (uint32_t l = x->last_loop; l != NOWHERE && r->loop[l].top + 1 > x->first;
         l = r->loop[l].parent)
    {
        end = r->loop[l].end, run = r->at[end].run;
    }
    x->kept = run > x->first_run || s->val == 0;
    if (!x->kept && !given)
    {
        s->to = end;
        return;
    }
    if (x->slot == NOWHERE)
    {
        x->slot = r->nslots++;
    }
    s->load = !s->starts_written;
    uint32_t before = s->from_loop;
    for (uint32_t l = s->from_loop;
         l != NOWHERE && !r->loop[l].calls && r->loop[l].top + 1 > x->first; l = r->loop[l].parent)
    {
        s->from = r->loop[l].top, s->load = 1, before = r->loop[l].parent;
        s->to = s->to > r->loop[l].end ? s->to : r->loop[l].end;
    }
    for (uint32_t l = s->to_loop;
         l != NOWHERE && !r->loop[l].calls && r->loop[l].top + 1 > x->first; l = r->loop[l].parent)
    {
        s->to = s->to > r->loop[l].end ? s->to : r->loop[l].end;
    }
    if (s->reads <= (s->load ? weight(r, before) : 0))
    {
        s->reg = REG_MANY; // (reading it where it lives costs no more)
    }
}

typedef struct
{
    Regs *r;
    const RegMachine *m;
    uint32_t in[REG_MANY]; // by turn: the span that has each register
} Giving;

static uint32_t worth(const RegSpan *s)
{
    return s->reads + s->weight;
}

// Span n starts at pc. near: the value whose register is the best one, if this is the last place
// that reads it (-1: none).
static void give_one(Giving *g, uint32_t n, uint32_t pc, int32_t near)
{
    Regs *r = g->r;
    RegSpan *s = &r->span[n];
    // (what is read for the last time here gives its register to what is written here)
    const uint32_t since = pc + !s->load;
    const uint32_t helps = r->at[s->to].helps - r->at[since < s->to ? since : s->to].helps;
    const uint32_t from = helps ? g->m->n - g->m->saved : 0;
    uint32_t turn = NOWHERE;
    if (near >= 0 && r->val[near].kind == VAL_VAR)
    {
        const uint32_t e = r->val[near].span;
        const RegSpan *has = &r->span[e];
        if (has->reg < REG_MANY && has->to == pc && g->in[g->m->turn[has->reg]] == e &&
            g->m->turn[has->reg] >= from)
        {
            turn = g->m->turn[has->reg];
        }
    }
    for (uint32_t t = from; turn == NOWHERE && t < g->m->n; t++)
    {
        turn = g->in[t] == NOWHERE || r->span[g->in[t]].to < since ? t : NOWHERE;
    }
    if (turn == NOWHERE)
    {
        turn = from;
        for (uint32_t t = from + 1; t < g->m->n; t++)
        {
            turn = worth(&r->span[g->in[t]]) < worth(&r->span[g->in[turn]]) ? t : turn;
        }
        if (worth(&r->span[g->in[turn]]) >= worth(s))
        {
            return;
        }
        r->span[g->in[turn]].reg = REG_NONE;
    }
    g->in[turn] = n, s->reg = g->m->order[turn];
    r->val[s->val].span = n;
}

static void give(Regs *r, const RegMachine *m, const MirFunc *f)
{
    Giving g = {.r = r, .m = m};
    memset(g.in, 0xff, sizeof(g.in));
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        uint32_t written = NOWHERE; // (one at most: after those that are only loaded)
        for (uint32_t n = r->at[pc].spans; n != NOWHERE; n = r->span[n].next)
        {
            if (r->span[n].reg == REG_MANY)
            {
                continue;
            }
            if (r->span[n].load)
            {
                give_one(&g, n, pc, -1);
            }
            else
            {
                written = n;
            }
        }
        if (written != NOWHERE)
        {
            give_one(&g, written, pc,
                     mir_info[f->code[pc].op].role[1] == MIR_ROLE_R ? f->code[pc].a : -1);
        }
    }
}

void regs_plan(Regs *r, const RegMachine *m, const MirFunc *f)
{
    r->val = room(r->val, &r->vals, f->nregs + 1, sizeof(RegVal));
    r->at = room(r->at, &r->ats, f->len + 2, sizeof(RegAt));
    r->span =
        room(r->span, &r->spans, 5 * f->len + 1, sizeof(RegSpan)); // (none needs more than five)
    r->loop = room(r->loop, &r->loops, f->len + 1, sizeof(RegLoop));
    r->nspan = r->nloop = 0;
    r->nslots = f->nargs + 1;
    forward(r, m, f);
    r->plain = !backward(r, f);
    if (!r->plain)
    {
        for (uint32_t n = 0; n < r->nspan; n++)
        {
            RegSpan *s = &r->span[n];
            if (r->val[s->val].kind != VAL_VAR)
            {
                continue;
            }
            widen(r, f, s);
            s->next = r->at[s->from].spans, r->at[s->from].spans = n;
        }
        give(r, m, f);
    }
    for (uint32_t v = 0; r->plain && v < f->nregs; v++)
    {
        r->val[v].slot = v;
    }
    r->nslots = r->plain ? f->nregs : r->nslots;
    for (uint32_t n = 0; n < r->nspan; n++)
    {
        RegSpan *s = &r->span[n];
        RegVal *x = &r->val[s->val];
        s->reg = s->reg == REG_MANY ? REG_NONE : s->reg;
        if (s->reg == REG_NONE && x->kind == VAL_VAR && x->slot == NOWHERE && x->read)
        {
            x->slot = r->nslots++;
        }
    }
}
