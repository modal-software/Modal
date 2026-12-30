// backward.c: see back.h. The walk from the last line to the first, for x86-64. rax and rdx are for
// the work of one line; every other register but the stack's may be the place of a value.
//
// The frame, from its end up: what is given to calls beyond six values, the areas, and a word for
// each value that has no register. Above it are the registers to give back and the way back, and
// above those what the caller gave beyond six values.
#include "tear/back/inside.h"

static const uint8_t system_reg[] = {RAX, RDI, RSI, RDX, R10, R8, R9};
static const uint8_t saves[] = {RBX, RBP, R12, R13, R14, R15};

// ---- loops --------------------------------------------------------------------------------------

static void loop_end(Back *b, uint32_t i)
{
    const TearTape *t = b->t;
    const TearLine *d = &t->line[i];
    uint32_t nk = (uint32_t)d->b, head = d->a;
    BACK_ROOM(b, InLoop, b->loop, b->nloop, b->loop_cap);
    InLoop *l = &b->loop[b->nloop++];
    l->npull = l->npush = l->npatch = 0;
    l->near = !b->far && i - nk - head < NEAR_LINES;
    uint32_t pool = ANY;
    for (uint32_t k = b->calls; k-- && t->call[k] > head;)
    {
        pool = t->line[t->call[k]].op == OP_WAIT ? 0 : pool & SAVED;
    }
    for (uint32_t k = 0; k < nk; k++) // the most used first
    {
        TearRef r = t->line[i - 1 - k].a;
        int *p = place_of(b, r);
        if (*p == NONE)
        {
            back_touch(b, r, NONE, 0);
        }
        if (*p < WORD || b->plain || !pool)
        {
            continue;
        }
        // It lives in the frame: for this loop it may have a register, if two are left for what the
        // body makes, or the register of something this loop never reads.
        uint32_t f = b->free & pool;
        int reg = NONE;
        if (__builtin_popcount(b->free & ANY) > 2 && f)
        {
            reg = __builtin_ctz(f);
        }
        for (int q = 0; q < PLACES && reg == NONE; q++)
        {
            int c = back_order[q], kept = !(pool >> c & 1) || (b->free >> c & 1);
            for (uint32_t j = 0; j < nk && !kept; j++)
            {
                kept = t->line[i - 1 - j].a == b->owner[c];
            }
            for (int j = 0; j < l->npull && !kept; j++)
            {
                kept = l->pull[j].reg == c;
            }
            if (!kept && l->npush < PLACES)
            {
                l->push[l->npush++] = (Moved){b->owner[c], c, new_word(b)};
                *place_of(b, b->owner[c]) = l->push[l->npush - 1].home;
                b->free |= BIT(c);
                reg = c;
            }
        }
        if (reg == NONE || l->npull == PLACES)
        {
            continue;
        }
        l->pull[l->npull++] = (Moved){r, reg, *p};
        own(b, reg, r);
    }
    for (int k = 0; k < l->npush; k++)
    {
        back_move(b, l->push[k].reg, l->push[k].home);
    }
    for (int k = 0; k < l->npull; k++)
    {
        if (ref_is_var(l->pull[k].ref))
        {
            back_move(b, l->pull[k].home, l->pull[k].reg);
        }
    }
    // Who leaves by the condition passes here; who never went in does not.
    if (!d->cc && i + 1 < t->n && t->line[i + 1].op == OP_LABEL)
    {
        b->label[t->line[i + 1].a] = code_done(&b->c);
    }
}

static void loop_begin(Back *b)
{
    InLoop *l = &b->loop[--b->nloop];
    for (int k = l->npull; k--;)
    {
        Moved *m = &l->pull[k];
        back_move(b, m->reg, m->home);
        b->free |= BIT(m->reg);
        b->owner[m->reg] = NOBODY;
        *place_of(b, m->ref) = m->home;
    }
    for (int k = l->npush; k--;)
    {
        Moved *m = &l->push[k];
        back_move(b, m->home, m->reg);
        own(b, m->reg, m->ref);
    }
}

static void jump_to_top(Back *b, int cc)
{
    InLoop *l = &b->loop[b->nloop - 1];
    l->patch[l->npatch++] = jump_up(&b->c, cc, l->near);
}

// ---- calls, the entry and the ways out ----------------------------------------------------------

static int argument_place(const TearLine *call, uint32_t k)
{
    if (call->op == OP_SYSCALL)
    {
        return system_reg[k];
    }
    return k < ARG_REGS ? back_args[k] : WORD + (int)(k - ARG_REGS);
}

static void arguments(Back *b, uint32_t i) // the ARG lines above the call i
{
    const TearLine *call = &b->t->line[i];
    uint32_t n = call->a, last = call->op == OP_SYSCALL; // (rax is given last, by itself)
    if (last)
    {
        back_number(b, RAX, call[-(ptrdiff_t)n].b);
    }
    Move *m = TEAR_TEMP(b->at, Move, n + 1);
    for (uint32_t k = last; k < n; k++)
    {
        const TearLine *g = call - n + k;
        int to = argument_place(call, k);
        m[k - last] = g->imm ? (Move){to, NONE, g->b}
                             : (Move){to, back_touch(b, line_low(g), to < WORD ? to : NONE, 0), 0};
    }
    back_moves(b, m, (int)(n - last));
}

static void call(Back *b, uint32_t i)
{
    const TearLine *d = &b->t->line[i];
    Code *c = &b->c;
    int D = b->line[i];
    if (D != NONE)
    {
        back_leave(b, i);
        back_move(b, D, RAX);
    }
    b->calls--;
    if (d->op == OP_SYSCALL)
    {
        byte(c, 0x05);
        byte(c, 0x0f);
    }
    else if (i != b->tail)
    {
        four(c, 0);
        code_hole(c, HOLE_CALL, (uint64_t)d->b, 0);
        byte(c, 0xe8);
    }
    arguments(b, i);
}

static void leave(Back *b) // the registers as they were; the return, or the jump, is below
{
    for (int i = 0; i < 6; i++)
    {
        if (b->saved >> saves[i] & 1)
        {
            byte(&b->c, 0x58 | (saves[i] & 7));
            rex(&b->c, 0, 0, 0, saves[i], 0);
        }
    }
    if (b->frame)
    {
        back_op_number(b, 1, K_ADD, RSP, (int64_t)b->frame * 8);
    }
}

static void enter(Back *b)
{
    if (b->frame)
    {
        back_op_number(b, 1, K_SUB, RSP, (int64_t)b->frame * 8);
    }
    for (int i = 6; i--;)
    {
        if (b->saved >> saves[i] & 1)
        {
            byte(&b->c, 0x50 | (saves[i] & 7));
            rex(&b->c, 0, 0, 0, saves[i], 0);
        }
    }
}

static void give(Back *b, uint32_t i) // RET
{
    const TearLine *d = &b->t->line[i];
    TearRef r = line_low(d);
    if (d->cc && !d->imm && i && r == i - 1 && d[-1].op == OP_CALL && d[-1].a <= ARG_REGS &&
        !b->t->escapes) // the last thing it does is the work of another
    {
        four(&b->c, 0);
        code_hole(&b->c, HOLE_JUMP, (uint64_t)d[-1].b, 0);
        byte(&b->c, 0xe9);
        leave(b);
        b->tail = i - 1;
        return;
    }
    byte(&b->c, 0xc3);
    leave(b);
    if (!d->cc)
    {
        return;
    }
    if (d->imm)
    {
        number_to(&b->c, RAX, d->b);
        return;
    }
    int *p = place_of(b, r);
    if (*p == NONE && r == i - 1 && b->t->line[r].op != OP_PARAM)
    {
        *p = RAX;
        b->full[r] = 1;
        return;
    }
    back_move(b, RAX, back_touch(b, r, NONE, 0));
}

// The parameters change and the body begins again. They are read by whoever comes in up there, so
// they have their places from here on up.
static void again(Back *b, uint32_t i)
{
    const TearLine *d = &b->t->line[i];
    int n = 0, *to = TEAR_TEMP(b->at, int, d->a + 1);
    Move *m = TEAR_TEMP(b->at, Move, d->a + 1);
    for (uint32_t k = 0; k < d->a; k++)
    {
        to[k] = b->t->weight[k] ? back_touch(b, k, NONE, 0) : NONE;
    }
    BACK_ROOM(b, uint32_t, b->again, b->nagain, b->again_cap);
    four(&b->c, 0);
    b->again[b->nagain++] = code_done(&b->c);
    byte(&b->c, 0xe9);
    for (uint32_t k = 0; k < d->a; k++)
    {
        const TearLine *g = d - d->a + k;
        if (to[k] != NONE)
        {
            m[n++] = g->imm ? (Move){to[k], NONE, g->b}
                            : (Move){to[k], back_touch(b, line_low(g), NONE, 0), 0};
        }
    }
    back_moves(b, m, n);
}

static int parameter_place(uint32_t k)
{
    return k < ARG_REGS ? back_args[k] : GIVEN + (int)(k - ARG_REGS);
}

// Above this line the frame does not exist, and what came in is where it came.
static void frame_begins(Back *b, uint32_t i)
{
    uint32_t np = b->t->params, spare = ANY & ~SAVED, n = 0;
    Move *m = TEAR_TEMP(b->at, Move, i);
    uint32_t *of = TEAR_TEMP(b->at, uint32_t, i);
    int *at = TEAR_TEMP(b->at, int, i);
    for (uint32_t k = 0; k < np && k < ARG_REGS; k++)
    {
        spare &= ~BIT(back_args[k]);
    }
    for (uint32_t k = 0; k < i; k++) // made above, and still wanted below
    {
        if (b->line[k] == NONE || b->line[k] == parameter_place(k < np ? k : NOBODY / 4))
        {
            continue;
        }
        int from = k < np ? parameter_place(k) : spare ? __builtin_ctz(spare) : NONE;
        if (from == NONE)
        {
            b->no_wrap = 1;
            break;
        }
        spare &= in_register(from) ? ~BIT(from) : ~0u;
        of[n] = k;
        at[n] = from;
        m[n++] = (Move){b->line[k], from, 0};
    }
    for (uint32_t k = 0; k < n; k++)
    {
        back_leave(b, of[k]);
    }
    back_moves(b, m, (int)n);
    enter(b);
    b->above = 1;
    for (uint32_t k = 0; k < np; k++)
    {
        b->line[k] = parameter_place(k);
        if (k < ARG_REGS)
        {
            own(b, back_args[k], k);
        }
    }
    for (uint32_t k = 0; k < n; k++)
    {
        if (in_register(at[k]))
        {
            own(b, at[k], of[k]);
        }
    }
    b->free &= ~SAVED;
    b->saved = b->frame = 0;
}

static void entry(Back *b)
{
    uint32_t np = b->t->params;
    int n = 0;
    Move *m = TEAR_TEMP(b->at, Move, np + 1);
    for (uint32_t k = 0; k < np && !b->above; k++)
    {
        if (b->line[k] != NONE)
        {
            m[n++] = (Move){b->line[k], parameter_place(k), 0};
        }
    }
    for (uint32_t k = 0; k < b->nagain; k++)
    {
        code_patch(&b->c, b->again[k], code_done(&b->c));
    }
    if (!b->above)
    {
        back_moves(b, m, n);
        enter(b);
    }
}

// ---- the lines, from hi - 1 down to lo. `bottom`: they are the condition of a loop, at its end. -

static void address(Back *b, uint32_t i)
{
    const TearLine *d = &b->t->line[i];
    Code *c = &b->c;
    int D = b->line[i], S = NONE;
    if (D == NONE)
    {
        return;
    }
    back_leave(b, i);
    int Q = D < WORD ? D : RAX;
    back_move(b, D, Q);
    if (d->op == OP_ADDR)
    {
        op_mem(c, 1, X_LEA, Q, back_base(b, d->a, d->b, RAX, &S), 0, 0);
        if (S != NONE)
        {
            back_move(b, RAX, S);
        }
        return;
    }
    if (d->op == OP_FUNC)
    {
        op_mem(c, 1, X_LEA, Q, (Mem){RIP, NO_REG, 0, 0, HOLE_FUNC, (uint64_t)d->b}, 0, 0);
        return;
    }
    BACK_ROOM(b, Said, b->said, b->nsaid, b->said_cap);
    four(c, 0);
    b->said[b->nsaid++] = (Said){code_done(c), d->a, (uint32_t)d->b};
    byte(c, (Q & 7) << 3 | 5);
    opcode(c, X_LEA);
    rex(c, 1, Q, 0, 0, 0);
}

static void set(Back *b, uint32_t i)
{
    const TearLine *d = &b->t->line[i];
    int V = b->var[d->a];
    if (V == NONE)
    {
        return; // nobody reads it again
    }
    if (d->cc)
    {
        back_leave(b, d->a | REF_VAR);
    }
    if (d->imm)
    {
        back_number(b, V, d->b);
        return;
    }
    TearRef r = line_low(d);
    int *p = place_of(b, r);
    if (*p == NONE && !d->cc && r == i - 1 && b->t->line[r].op != OP_PARAM && V < GIVEN)
    {
        *p = V; // made just above, for this: in its place
        b->full[r] = 1;
        return;
    }
    back_move(b, V, back_touch(b, r, d->cc ? V : NONE, 0));
}

static void next_turn(Back *b, const TearLine *d)
{
    jump_to_top(b, IF_NOT_EQUAL);
    int I = back_touch(b, d->a | REF_VAR, NONE, 0), R = I < WORD ? I : RAX;
    // Where the first one that is not wanted is known, the comparison is next to its jump, and the
    // processor makes the two as one.
    const int ends = d->cc || (d->imm && d->b < INT32_MAX);
    if (!ends)
    {
        back_move(b, I, R);
        lea(&b->c, 1, R, R, NO_REG, 0, 1);
    }
    if (d->imm)
    {
        back_op_number(b, 1, K_CMP, R, d->b + ends);
    }
    else
    {
        op_at(b, 1, X_CMP, R, back_touch(b, line_low(d), NONE, 0));
    }
    if (ends)
    {
        back_move(b, I, R);
        back_op_number(b, 1, K_ADD, R, 1);
    }
    back_move(b, R, I);
}

// `if c { x = x + 1 }` in a loop: the sum is made anyway, and x takes it if c holds. Whether c does
// is what the processor guesses, and in a loop over data it guesses wrong. Gives the JF that would
// go to the label i (0: it is not that).
static uint32_t choice(const Back *b, uint32_t i)
{
    const TearLine *l = b->t->line;
    if (b->plain || !b->nloop || l[i].b != 1 || i < 4 || l[i - 1].op != OP_SET || l[i - 1].cc ||
        l[i - 1].imm)
    {
        return 0;
    }
    uint32_t k = i - 2;
    for (; k > 1 && i - k < 4 && l[k].op < OP_PURE && l[k].op != OP_DIV && l[k].op != OP_MUL; k--)
    {
    }
    // (`if x > most { most = x }` is almost always no: that one it guesses well.)
    const TearLine *cmp = &l[k - 1];
    const uint32_t x = l[i - 1].a | REF_VAR;
    return k < i - 2 && l[k].op == OP_JF && l[k].a == l[i].a && cmp->op == OP_CMP && cmp->a != x &&
                   (cmp->imm || line_low(cmp) != x)
               ? k
               : 0;
}

static void lines(Back *b, uint32_t hi, uint32_t lo, int bottom);
static int is_idle(const Back *b, TearRef r);

static void choose(Back *b, uint32_t jf, uint32_t i)
{
    const TearLine *l = b->t->line, *set = &l[i - 1];
    const int V = b->var[set->a];
    if (V != NONE)
    {
        const int X = back_touch(b, line_low(set), NONE, 0), R = V < WORD ? V : RAX;
        back_move(b, V, R);
        op_at(b, 1, X_CMOV + back_condition(l[jf].cc, l[jf].ty), R, X);
        back_move(b, R, V);
        back_compare(b, &l[jf - 1], NONE);
    }
    lines(b, i - 1, jf + 1, 0);
    for (uint32_t k = jf - 1; b->mark && k < i; k = k == jf ? i - 1 : k + 1)
    {
        b->mark[k] = (TearMark){code_done(&b->c), NONE};
    }
}

static void lines(Back *b, uint32_t hi, uint32_t lo, int bottom)
{
    const TearTape *t = b->t;
    Code *c = &b->c;
    for (uint32_t i = hi; i-- > lo;)
    {
        const TearLine *d = &t->line[i];
        int was = b->line[i];
        code_room(c);
        b->here = i;
        switch (d->op)
        {
        case OP_SITE:  // the line above reads it
        case OP_PARAM: // all together, at the entry
        case OP_KEEP:
        case OP_ARG:
        case OP_LANE:
            break;
        case OP_VAR:
            back_leave(b, d->a | REF_VAR);
            break;
        case OP_SET:
            set(b, i);
            break;
        case OP_CONST:
            if (was != NONE)
            {
                back_leave(b, i);
                back_move(b, was, was < WORD ? was : RAX);
                number_to(c, was < WORD ? was : RAX, d->b);
            }
            break;
        case OP_LOAD:
        case OP_LOADX:
            back_load(b, i);
            break;
        case OP_STORE:
            if (!is_idle(b, d->a))
            {
                back_store(b, d);
            }
            break;
        case OP_STOREX:
            if (!is_idle(b, line_high(d)))
            {
                back_store_at(b, d);
            }
            break;
        case OP_ADDR:
        case OP_TEXT:
        case OP_FUNC:
            address(b, i);
            break;
        case OP_BOUND:
        {
            int A = back_touch(b, d->a, NONE, 0);
            back_stop_if(b, IF_ABOVE_EQUAL, site_of(d + 1));
            if (d->imm)
            {
                back_op_number(b, 1, K_CMP, A, d->b);
                break;
            }
            int B = back_touch(b, line_low(d), NONE, 0), R = A < WORD ? A : RAX;
            op_at(b, 1, X_CMP, R, B);
            back_move(b, R, A);
            break;
        }
        case OP_CMP:
            back_compare(b, d, NONE);
            break;
        case OP_CSET: // only moves are between the comparison and here: they leave the flags alone
        {
            int V = b->var[d->a & ~REF_VAR];
            if (V != NONE)
            {
                int X = back_touch(b, line_low(d), NONE, 0), R = V < WORD ? V : RAX;
                back_move(b, V, R);
                op_at(b, 1, X_CMOV + back_condition(d->cc, d->ty), R, X);
                back_move(b, R, V);
            }
            break;
        }
        case OP_JF:
            if (bottom && i == hi - 1)
            {
                jump_to_top(b, back_condition(d->cc, d->ty));
            }
            else
            {
                jump_to(c, back_condition(tear_negate(d->cc), d->ty), b->label[d->a]);
            }
            break;
        case OP_JUMP:
            jump_to(c, ALWAYS, b->label[d->a]);
            break;
        case OP_LABEL:
            if (i == b->wrap && i)
            {
                frame_begins(b, i);
            }
            b->label[d->a] = code_done(c);
            {
                const uint32_t jf = choice(b, i);
                if (jf)
                {
                    choose(b, jf, i);
                    i = jf - 1;
                    continue;
                }
            }
            break;
        case OP_HEAD:
            loop_begin(b);
            break;
        case OP_TOP:
        {
            InLoop *l = &b->loop[b->nloop - 1];
            while (l->npatch)
            {
                const uint32_t field = l->patch[--l->npatch], top_is = code_done(c);
                if (l->near)
                {
                    b->missed |= !code_reaches(field, top_is);
                    code_patch_near(c, field, top_is);
                    continue;
                }
                code_patch(c, field, top_is);
            }
            break;
        }
        case OP_NEXT:
            next_turn(b, d);
            break;
        case OP_BACK:
            loop_end(b, i);
            if (!d->cc) // the condition, read a second time: the test at the end of the loop
            {
                uint32_t top = (uint32_t)t->line[d->a].b, calls = b->calls;
                while (b->calls && t->call[b->calls - 1] >= top)
                {
                    b->calls--;
                }
                if (t->line[top - 1].op != OP_JF)
                {
                    jump_to_top(b, ALWAYS);
                }
                lines(b, top, d->a + 1, 1);
                b->calls = calls;
            }
            break;
        case OP_ZERO:
            if (!is_idle(b, d->a))
            {
                back_zero(b, d);
            }
            break;
        case OP_AGAIN:
            again(b, i);
            break;
        case OP_CALL:
        case OP_SYSCALL:
        case OP_WAIT:
            call(b, i);
            break;
        case OP_LANES:
            if (d->ty)
            {
                if (was == NONE)
                {
                    break;
                }
                back_leave(b, i);
                back_move(b, was, RAX);
            }
            back_lanes(b, i);
            break;
        case OP_RET:
            give(b, i);
            break;
        default:
            back_operation(b, i);
        }
        if (b->mark)
        {
            b->mark[i] = (TearMark){code_done(c), was};
        }
    }
}

// ---- areas that nobody reads --------------------------------------------------------------------

static TearRef area_of(const TearTape *t, TearRef r) // whose address r is (0: of none)
{
    if (!ref_is_var(r) && !ref_is_place(r) && t->line[r].op == OP_ADDR)
    {
        r = t->line[r].a;
    }
    return ref_is_place(r) && (r & REF_FRAME) ? r : 0;
}

static int is_idle(const Back *b, TearRef r)
{
    const TearRef area = b->idle ? area_of(b->t, r) : 0;
    return area && b->idle[area & REF_MASK];
}

// A struct that a copied function gave back was written in an area, and its values are known here:
// who reads them does not go there. Such an area is only written.
static void find_idle(Back *b)
{
    const TearTape *t = b->t;
    uint32_t left = t->narea;
    b->idle = memset(TEAR_TEMP(b->at, uint8_t, t->narea), 1, t->narea);
    for (uint32_t i = 0; i < t->n && left; i++)
    {
        TearLine d = t->line[i];
        uint32_t *at[3];
        // (the address of a place is not a reading of it; the address of an address is)
        int n = d.op == OP_ADDR && ref_is_place(d.a) ? 0 : tear_refs(&d, at);
        TearRef seen[4] = {0};
        for (int k = 0; k < n; k++)
        {
            const int writes = (d.op == OP_STORE && at[k] == &d.a) ||
                               (d.op == OP_STOREX && *at[k] == line_high(&d) && at[k] != &d.a &&
                                line_low(&d) != line_high(&d));
            seen[k] = writes ? 0 : area_of(t, *at[k]);
        }
        const TearRef place = d.op == OP_LOAD    ? d.a
                              : d.op == OP_LOADX ? line_low(&d)
                              : d.op == OP_LANE && (d.cc == OP_LOADX || d.cc == OP_STOREX)
                                  ? line_high(&d)
                                  : REF_VAR;
        seen[3] = ref_is_place(place) ? area_of(t, place) : 0;
        for (int k = 0; k < 4; k++)
        {
            if (seen[k] && b->idle[seen[k] & REF_MASK])
            {
                b->idle[seen[k] & REF_MASK] = 0;
                left--;
            }
        }
    }
    b->idle = left ? b->idle : NULL;
}

// ---- the piece ----------------------------------------------------------------------------------

static void begin(Back *b)
{
    const TearTape *t = b->t;
    memset(b->line, 0xff, t->n * sizeof *b->line);
    memset(b->var, 0xff, t->nvar * sizeof *b->var);
    memset(b->full, 0, t->n);
    b->c.now = b->c.end;
    b->c.nhole = 0;
    b->free = ANY;
    b->used = 0;
    b->words = b->area;
    b->calls = t->ncall;
    b->nloop = b->ncold = b->nstop = b->nsaid = b->nagain = 0;
    b->above = b->no_wrap = b->missed = 0;
    b->tail = NOBODY;
}

// The instructions that stop go above the entry, two bytes each: does every jump to one reach it?
static int all_reach(const Back *b)
{
    for (uint32_t i = 0; i < b->ncold; i++)
    {
        if (b->cold[i].near && !code_reaches(b->cold[i].stop.at, code_done(&b->c) + 2 * i + 2))
        {
            return 0;
        }
    }
    return !b->missed;
}

static const TearPiece *finished(Back *b)
{
    const TearTape *t = b->t;
    Code *c = &b->c;
    uint32_t begins = code_done(c),
             stack = (b->words + (uint32_t)__builtin_popcount(b->used & SAVED) + 1) * 8;
    for (uint32_t i = 0; i < b->ncold; i++)
    {
        code_room(c);
        byte(c, 0x0b); // ud2
        byte(c, 0x0f);
        if (b->cold[i].near)
        {
            code_patch_near(c, b->cold[i].stop.at, code_done(c));
        }
        else
        {
            code_patch(c, b->cold[i].stop.at, code_done(c));
        }
        back_stops(b, b->cold[i].stop);
    }
    for (uint32_t i = 0; i < b->nsaid; i++)
    {
        const Said *s = &b->said[i];
        while ((size_t)(c->now - c->start) < s->n + CODE_ROOM)
        {
            code_grow(c);
        }
        c->now -= s->n;
        memcpy(c->now, t->text + s->a, s->n);
        code_patch(c, s->at, code_done(c));
    }
    TearPiece *p = TEAR_KEEP(b->at, TearPiece, 1);
    uint32_t size = code_done(c);
    TearHole *hole = TEAR_KEEP(b->at, TearHole, c->nhole);
    TearStop *stop = TEAR_KEEP(b->at, TearStop, b->nstop);
    for (uint32_t i = 0; i < c->nhole; i++)
    {
        hole[i] = c->hole[i];
        hole[i].at = size - hole[i].at;
    }
    for (uint32_t i = 0; i < b->nstop; i++)
    {
        stop[i] = b->stop[i];
        stop[i].at = size - stop[i].at;
    }
    TearMark *mark = NULL;
    if (b->mark)
    {
        mark = memcpy(TEAR_KEEP(b->at, TearMark, t->n + 1), b->mark, t->n * sizeof *mark);
        for (uint32_t i = 0; i < t->n; i++)
        {
            mark[i].at = size - mark[i].at;
        }
    }
    *p = (TearPiece){.code = memcpy(TEAR_KEEP(b->at, uint8_t, size), c->now, size),
                     .hole = hole,
                     .stop = stop,
                     .mark = mark,
                     .size = size,
                     .nhole = c->nhole,
                     .nstop = b->nstop,
                     .stack = stack,
                     .begin = size - begins};
    return p;
}

const TearPiece *tear_backward(TearAt *a, const TearTape *t, int how)
{
    Back b = {.at = a, .t = t, .plain = how & BACK_PLAIN, .c = {.at = a}};
    b.line = TEAR_TEMP(a, int, t->n + 1);
    b.var = TEAR_TEMP(a, int, t->nvar + 1);
    b.full = TEAR_TEMP(a, uint8_t, t->n + 1);
    b.label = TEAR_TEMP(a, uint32_t, t->nlabel + 1);
    b.area_at = TEAR_TEMP(a, uint32_t, t->narea + 1);
    b.mark = how & BACK_MARKS ? TEAR_TEMP(a, TearMark, t->n + 1) : NULL;
    if (t->narea && !b.plain)
    {
        find_idle(&b);
    }
    uint64_t bytes = t->given > ARG_REGS ? (t->given - ARG_REGS) * 8ull : 0;
    for (uint32_t i = 0; i < t->narea; i++)
    {
        b.area_at[i] = (uint32_t)bytes;
        bytes += b.idle && b.idle[i] ? 0 : t->area[i];
        if (bytes > INT32_MAX)
        {
            tear_fail(a, "a frame of 2 GB");
        }
    }
    b.area = (uint32_t)(bytes / 8);
    b.wrap = b.plain ? 0 : t->wrap;
    code_grow(&b.c);
    // The way out is written before it is known what the frame has. So it is guessed, and if that
    // was wrong everything is written again, knowing.
    uint32_t saved = 0, frame = b.area;
    for (uint32_t i = 0; i < t->crossing && i < 6 && !b.plain; i++)
    {
        saved |= BIT(saves[i]);
    }
    for (int turn = 0;; turn++)
    {
        begin(&b);
        b.saved = saved;
        b.frame = frame;
        lines(&b, t->n, 0, 0);
        code_room(&b.c);
        entry(&b);
        const int reach = all_reach(&b);
        if (reach && !b.no_wrap && (b.used & SAVED) == saved && b.words == frame)
        {
            return finished(&b);
        }
        b.far |= !reach;
        if (turn == 5)
        {
            tear_fail(a, "the frame of a function does not settle");
        }
        b.wrap = b.no_wrap ? 0 : b.wrap;
        saved = b.used & SAVED;
        frame = b.words;
    }
}
