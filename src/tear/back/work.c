// work.c: what one line of the tape asks of the processor: where its values are, and the
// instructions of an operation, of a comparison and of what reads or writes memory. Everything here
// is written from its last instruction to its first.
#include "tear/back/inside.h"

const uint8_t back_args[ARG_REGS] = {RDI, RSI, RDX, RCX, R8, R9};
const uint8_t back_order[PLACES] = {RCX, RSI, RDI, R8, R9, R10, R11, RBX, RBP, R12, R13, R14, R15};

// ---- places -------------------------------------------------------------------------------------

static uint32_t born(const TearTape *t, TearRef r)
{
    return ref_is_var(r) ? t->var[r & ~REF_VAR].born : r;
}

void back_leave(Back *b, TearRef r)
{
    int *p = place_of(b, r);
    if (in_register(*p) && *p != RAX && b->owner[*p] == r)
    {
        b->free |= BIT(*p);
        b->owner[*p] = NOBODY;
    }
    *p = NONE;
}

// The registers a value may have: after a call only those it gives back are the same, and after a
// WAIT none is.
static uint32_t registers_for(const Back *b, TearRef r)
{
    const TearTape *t = b->t;
    uint32_t from = born(t, r), pool = ANY;
    for (uint32_t k = b->calls; k-- && t->call[k] > from;)
    {
        pool = SAVED;
        if (!t->waits)
        {
            break;
        }
        if (t->line[t->call[k]].op == OP_WAIT)
        {
            return 0;
        }
    }
    return pool;
}

int back_touch(Back *b, TearRef r, int want, uint32_t avoid)
{
    if (!ref_is_var(r))
    {
        b->full[r] = 1;
    }
    int *p = place_of(b, r);
    if (*p != NONE)
    {
        return *p;
    }
    const TearLine *d = ref_is_var(r) ? NULL : &b->t->line[r];
    uint32_t param = d && d->op == OP_PARAM ? d->a : NOBODY;
    uint32_t pool = b->plain ? 0 : b->free & ~avoid & registers_for(b, r);
    if (param < ARG_REGS && (pool >> back_args[param] & 1))
    {
        want = back_args[param]; // it is already there
    }
    if (in_register(want) && (pool >> want & 1))
    {
        own(b, want, r);
        return want;
    }
    for (int i = 0; i < PLACES && pool; i++)
    {
        if (pool >> back_order[i] & 1)
        {
            own(b, back_order[i], r);
            return back_order[i];
        }
    }
    if (param != NOBODY && param >= ARG_REGS)
    {
        return *p = GIVEN + (int)(param - ARG_REGS); // it stays where the caller put it
    }
    return *p = new_word(b);
}

// ---- instructions over places -------------------------------------------------------------------

static Mem word_at(const Back *b, int place)
{
    int64_t up = place < GIVEN
                     ? (int64_t)(place - WORD) * 8
                     : ((int64_t)b->frame + __builtin_popcount(b->saved) + 1 + place - GIVEN) * 8;
    if (up != (int32_t)up)
    {
        tear_fail(b->at, "a frame of 2 GB");
    }
    return (Mem){RSP, NO_REG, 0, (int32_t)up, -1, 0};
}

void op_at(Back *b, int wide, int op, int reg, int place)
{
    if (place < WORD)
    {
        op_reg(&b->c, wide, op, reg, place);
    }
    else
    {
        op_mem(&b->c, wide, op, reg, word_at(b, place), 0, 0);
    }
}

void back_op_number(Back *b, int wide, int which, int place, int64_t k) // add, and, sub, cmp
{
    Code *c = &b->c;
    int small = k == (int8_t)k;
    if (small)
    {
        byte(c, (int)k);
    }
    else
    {
        four(c, k);
    }
    op_at(b, wide, small ? X_ARITH_K8 : X_ARITH_K, which, place);
}

void back_move(Back *b, int to, int from)
{
    if (to == from)
    {
        return;
    }
    if (to >= WORD && from >= WORD)
    {
        op_at(b, 1, X_MOV_TO, RAX, to);
        op_at(b, 1, X_MOV, RAX, from);
    }
    else if (to >= WORD)
    {
        op_at(b, 1, X_MOV_TO, from, to);
    }
    else
    {
        op_at(b, 1, X_MOV, to, from);
    }
}

void back_number(Back *b, int to, int64_t k)
{
    if (to < WORD)
    {
        number_to(&b->c, to, k);
        return;
    }
    four(&b->c, k); // (who has a number of more than 32 bits gives it a line)
    op_at(b, 1, X_MOV_TO_K, 0, to);
}

Mem back_memory(Back *b, TearRef place, int64_t up)
{
    if (place & REF_FRAME)
    {
        b->no_wrap |= b->above;
        up += b->area_at[place & REF_MASK];
        if (up != (int32_t)up)
        {
            tear_fail(b->at, "a frame of 2 GB");
        }
        return (Mem){RSP, NO_REG, 0, (int32_t)up, -1, 0};
    }
    return (Mem){RIP, NO_REG, 0, (int32_t)up, HOLE_DATA, place & REF_MASK};
}

// All at once: in an order where nobody is written before it is read, with the circles broken by
// rax.
void back_moves(Back *b, Move *m, int n)
{
    Move *out = TEAR_TEMP(b->at, Move, n * 2 + 1);
    uint8_t *done = TEAR_TEMP(b->at, uint8_t, n + 1);
    int nout = 0, held = 0;
    memset(done, 0, (size_t)n + 1);
    for (int left = n; left;)
    {
        int found = 0;
        for (int i = 0; i < n; i++)
        {
            int blocked = done[i];
            for (int j = 0; j < n && !blocked; j++)
            {
                blocked = j != i && !done[j] && m[j].from == m[i].to;
            }
            if (!blocked)
            {
                if (m[i].to != m[i].from)
                {
                    out[nout++] = m[i];
                }
                done[i] = 1;
                left--;
                found = 1;
            }
        }
        for (int i = 0; i < n && !found; i++)
        {
            if (!done[i])
            {
                int from = m[i].from;
                held = found = 1;
                out[nout++] = (Move){RAX, from, 0};
                for (int j = 0; j < n; j++)
                {
                    m[j].from = m[j].from == from && !done[j] ? RAX : m[j].from;
                }
            }
        }
    }
    while (nout--)
    {
        Move o = out[nout];
        code_room(&b->c);
        if (o.from == NONE)
        {
            back_number(b, o.to, o.k);
        }
        else if (held && o.to >= WORD && o.from >= WORD) // rax has what broke a circle
        {
            op_at(b, 0, X_POP_TO, 0, o.to);
            op_at(b, 0, X_PUSH_FROM, K_PUSH, o.from);
        }
        else
        {
            back_move(b, o.to, o.from);
        }
    }
}

static void widen(Back *b, int ty, int d) // the result, cut to its type and as wide as 64 bits
{
    static const uint16_t op[] = {[TY_BOOL] = X_MOVZX8, [TY_U8] = X_MOVZX8,   [TY_U16] = X_MOVZX16,
                                  [TY_I8] = X_MOVSX8,   [TY_I16] = X_MOVSX16, [TY_I32] = X_MOVSXD};
    if (tear_bits[ty] < 64 && ty != TY_U32)
    {
        op_reg(&b->c, tear_signed[ty], op[ty], d, d);
    }
}

int back_condition(int cc, int ty)
{
    int s = tear_signed[ty];
    switch (cc)
    {
    case OP_EQ:
        return IF_EQUAL;
    case OP_NE:
        return IF_NOT_EQUAL;
    case OP_LT:
        return s ? IF_LESS : IF_BELOW;
    case OP_GE:
        return s ? IF_GREATER_EQUAL : IF_ABOVE_EQUAL;
    case OP_LE:
        return s ? IF_LESS_EQUAL : IF_BELOW_EQUAL;
    }
    return s ? IF_GREATER : IF_ABOVE;
}

void back_compare(Back *b, const TearLine *d, int borrowed)
{
    int A = back_touch(b, d->a, borrowed, 0);
    if (d->imm)
    {
        if (!d->b && A < WORD)
        {
            op_reg(&b->c, 1, X_TEST, A, A);
        }
        else
        {
            back_op_number(b, 1, K_CMP, A, d->b);
        }
        return;
    }
    int B = back_touch(b, line_low(d), NONE, 0);
    if (A >= WORD && B >= WORD)
    {
        op_at(b, 1, X_CMP, RAX, B);
        back_move(b, RAX, A);
    }
    else if (A >= WORD)
    {
        op_at(b, 1, X_CMP_TO, B, A);
    }
    else
    {
        op_at(b, 1, X_CMP, A, B);
    }
}

void back_stops(Back *b, TearStop s) // the processor may refuse the instruction just written
{
    BACK_ROOM(b, TearStop, b->stop, b->nstop, b->stop_cap);
    s.at = code_done(&b->c);
    b->stop[b->nstop++] = s;
}

// A jump to an instruction that stops, which goes above the entry when the body is done.
void back_stop_if(Back *b, int cc, TearStop s)
{
    BACK_ROOM(b, Cold, b->cold, b->ncold, b->cold_cap);
    const int near = !b->far && b->here < NEAR_LINES;
    s.at = jump_up(&b->c, cc, near);
    b->cold[b->ncold++] = (Cold){s, near};
}

// ---- operations ---------------------------------------------------------------------------------

static void sign_to_rdx(Back *b, int wide)
{
    byte(&b->c, 0x99);
    if (wide)
    {
        byte(&b->c, 0x48);
    }
}

static void divide(Back *b, const TearLine *d, int D, int borrowed)
{
    Code *c = &b->c;
    int wide = tear_bits[d->ty] == 64, sign = tear_signed[d->ty];
    back_move(b, D, RAX);
    if (d->imm) // by a power of two: only a number below zero needs a correction: its sign makes it
    {
        byte(c, __builtin_ctzll((uint64_t)d->b));
        op_reg(c, wide, X_SHIFT_K, K_SAR, RAX);
        op_reg(c, wide, X_ADD, RAX, RDX);
        back_op_number(b, wide, K_AND, RDX, d->b - 1);
        sign_to_rdx(b, wide);
        back_move(b, RAX, back_touch(b, d->a, borrowed ? NONE : D, 0));
        return;
    }
    int B = back_touch(b, line_low(d), NONE, 0);
    uint32_t after = code_done(c);
    op_at(b, wide, X_UNARY, sign ? K_IDIV : K_DIV, B);
    if (!d->cc)
    {
        back_stops(b, site_of(d + 1));
    }
    if (!sign)
    {
        op_reg(c, 0, X_XOR_TO, RDX, RDX);
    }
    else
    {
        sign_to_rdx(b, wide);
        if (d->cc != 2) // by -1 the processor would refuse the least number, and the tape does not
        {
            uint32_t go = code_done(c);
            jump_to(c, ALWAYS, after);
            op_reg(c, wide, X_UNARY, K_NEG, RAX);
            jump_to(c, IF_NOT_EQUAL, go);
            back_op_number(b, wide, K_CMP, B, -1);
        }
    }
    back_move(b, RAX, back_touch(b, d->a, borrowed ? NONE : D, 0));
}

static void with_number(Back *b, const TearLine *d, int D, int A)
{
    Code *c = &b->c;
    int wide = tear_bits[d->ty] == 64, in = A < WORD;
    int64_t k = d->b;
    if (d->op == OP_ADD && !k) // a change of type (the short form also cuts it to 32 bits)
    {
        if (d->ty == TY_U32)
        {
            op_at(b, 0, X_MOV, D, A);
        }
        else
        {
            back_move(b, D, A);
        }
    }
    else if (d->op == OP_ADD && in && A != D)
    {
        lea(c, wide, D, A, NO_REG, 0, k);
    }
    else if (d->op == OP_ADD)
    {
        back_op_number(b, wide, K_ADD, D, k);
        back_move(b, D, A);
    }
    else if (d->op == OP_MUL && in && (k == 3 || k == 5 || k == 9))
    {
        lea(c, wide, D, A, A, k == 3 ? 1 : k == 5 ? 2 : 3, 0);
    }
    else if (d->op == OP_MUL && k == -1)
    {
        op_reg(c, wide, X_UNARY, K_NEG, D);
        back_move(b, D, A);
    }
    else if (d->op == OP_MUL)
    {
        int small = k == (int8_t)k;
        Mem m = in ? (Mem){0} : word_at(b, A);
        if (small)
        {
            byte(c, (int)k);
        }
        else
        {
            four(c, k);
        }
        if (in)
        {
            op_reg(c, wide, small ? X_IMUL_K8 : X_IMUL_K, D, A);
        }
        else
        {
            op_mem(c, wide, small ? X_IMUL_K8 : X_IMUL_K, D, m, small ? 1 : 4, 0);
        }
    }
    else if (d->op == OP_SHL && in && A != D && k <= 3)
    {
        lea(c, wide, D, k == 1 ? A : NO_REG, A, k == 1 ? 0 : (int)k, 0);
    }
    else
    {
        if (d->op == OP_SUB)
        {
            back_op_number(b, wide, K_SUB, D, k);
        }
        else
        {
            byte(c, (int)k);
            op_reg(c, d->op == OP_SHR ? 1 : wide, X_SHIFT_K, d->op == OP_SHL ? K_SHL : K_SHR, D);
        }
        back_move(b, D, A);
    }
}

// D = a op b, where D is about to be free: whoever ends here gives its register to the result.
static void compute(Back *b, uint32_t i)
{
    const TearLine *d = &b->t->line[i];
    Code *c = &b->c;
    int D = b->line[i], ty = d->ty, op = d->op, wide = tear_bits[ty] == 64;
    int borrowed = in_register(D) && b->owner[D] != i;
    TearRef a = d->a, e = line_low(d);
    if (D == NONE)
    {
        if (op == OP_DIV && !d->cc) // nobody reads it, but it may still stop the program
        {
            back_stop_if(b, IF_EQUAL, site_of(d + 1));
            int B = back_touch(b, e, NONE, 0);
            if (B < WORD)
            {
                op_reg(c, 1, X_TEST, B, B);
            }
            else
            {
                back_op_number(b, 1, K_CMP, B, 0);
            }
        }
        return;
    }
    back_leave(b, i);
    if (D >= WORD)
    {
        back_move(b, D, RAX);
        D = RAX;
        borrowed = 1;
    }
    if (op >= OP_EQ) // a comparison somebody keeps
    {
        op_reg(c, 0, X_MOVZX8, D, RAX);
        op_reg(c, 0, X_SETCC + back_condition(op, ty), 0, RAX);
        back_compare(b, d, borrowed ? NONE : D);
        return;
    }
    // Made just before, for this alone: it may use a borrowed register.
    int near = i && a == i - 1 && b->line[a] == NONE && b->t->line[a].op != OP_PARAM;
    if (b->full[i] || op == OP_DIV)
    {
        widen(b, ty, D);
    }
    if (op == OP_DIV)
    {
        divide(b, d, D, borrowed);
        return;
    }
    if (d->imm)
    {
        if (near && borrowed)
        {
            b->line[a] = D;
            b->full[a] = 1;
            with_number(b, d, D, D);
            return;
        }
        with_number(b, d, D, back_touch(b, a, borrowed ? NONE : D, 0));
        return;
    }
    int commutes = tear_commutes[op];
    if (commutes && !ref_is_var(e) && e == i - 1 && b->line[e] == NONE && a != e &&
        *place_of(b, a) != D && b->t->line[e].op != OP_PARAM)
    {
        TearRef t = a;
        a = e;
        e = t;
        near = 1;
    }
    int A = *place_of(b, a), B = *place_of(b, e);
    if (commutes && A != NONE && A != D && (B == D || (B == NONE && a != e)))
    {
        TearRef t = a;
        a = e;
        e = t;
        A = *place_of(b, a);
        B = *place_of(b, e);
        near = 0;
    }
    if (B == NONE && a != e)
    {
        B = back_touch(b, e, NONE, D == RAX ? 0 : BIT(D));
    }
    else if (B != NONE && !ref_is_var(e))
    {
        b->full[e] = 1;
    }
    if (A == NONE && borrowed && near && B != D)
    {
        A = b->line[a] = D;
        b->full[a] = 1;
    }
    else
    {
        A = back_touch(b, a, borrowed ? NONE : D, 0);
    }
    B = a == e ? A : B;
    int code = op == OP_ADD ? X_ADD : op == OP_SUB ? X_SUB : X_IMUL;
    if (op == OP_ADD && A < WORD && B < WORD && A != D && B != D)
    {
        lea(c, wide, D, A, B, 0, 0);
    }
    else if (B == D && A != D)
    {
        back_move(b, D, RAX);
        op_at(b, wide, code, RAX, B);
        back_move(b, RAX, A);
    }
    else
    {
        op_at(b, wide, code, D, B);
        back_move(b, D, A);
    }
}

void back_operation(Back *b, uint32_t i)
{
    // The low bits of these need only the low bits of what they read.
    const TearLine *d = &b->t->line[i];
    int low = tear_bits[d->ty] < 64 &&
              (d->op == OP_ADD || d->op == OP_SUB || d->op == OP_MUL || d->op == OP_SHL);
    uint8_t *A = ref_is_var(d->a) ? NULL : &b->full[d->a];
    uint8_t *B = d->imm || ref_is_var(line_low(d)) ? NULL : &b->full[line_low(d)];
    uint8_t was_a = A ? *A : 0, was_b = B ? *B : 0;
    compute(b, i);
    if (low && A)
    {
        *A = was_a;
    }
    if (low && B)
    {
        *B = was_b;
    }
}

// ---- memory -------------------------------------------------------------------------------------

static const uint16_t load_op[] = {[TY_BOOL] = X_MOVZX8, [TY_U8] = X_MOVZX8,  [TY_U16] = X_MOVZX16,
                                   [TY_U32] = X_MOV,     [TY_U64] = X_MOV,    [TY_I8] = X_MOVSX8,
                                   [TY_I16] = X_MOVSX16, [TY_I32] = X_MOVSXD, [TY_I64] = X_MOV};

static int load_wide(int ty)
{
    return tear_signed[ty] || tear_bits[ty] == 64;
}

// The base of a LOAD or a STORE. An address that lives in the frame needs a register of the moment:
// *from is it, and is to be moved to `spare` before.
Mem back_base(Back *b, TearRef r, int64_t up, int spare, int *from)
{
    *from = NONE;
    if (ref_is_place(r))
    {
        return back_memory(b, r, up);
    }
    int p = back_touch(b, r, NONE, 0);
    if (p >= WORD)
    {
        *from = p;
        p = spare;
    }
    return (Mem){p, NO_REG, 0, (int32_t)up, -1, 0};
}

static void add_index(Mem *m, int index, int ty)
{
    if (m->base == RIP) // an address with an index has no room for the place of the instruction
    {
        m->base = NO_REG;
        m->hole = HOLE_DATA_LOW;
    }
    m->index = index;
    m->scale = __builtin_ctz(tear_bits[ty] / 8);
}

void back_load(Back *b, uint32_t i)
{
    const TearLine *d = &b->t->line[i];
    int D = b->line[i], S, X = NONE;
    if (D == NONE)
    {
        return;
    }
    back_leave(b, i);
    if (D >= WORD)
    {
        back_move(b, D, RAX);
        D = RAX;
    }
    Mem m;
    if (d->op == OP_LOAD)
    {
        m = back_base(b, d->a, d->b, RAX, &S);
    }
    else
    {
        X = back_touch(b, d->a, D, 0);
        m = back_base(b, line_low(d), (int32_t)line_high(d), RDX, &S);
        add_index(&m, X < WORD ? X : RAX, d->ty);
    }
    op_mem(&b->c, load_wide(d->ty), load_op[d->ty], D, m, 0, 0);
    if (X >= WORD)
    {
        back_move(b, RAX, X);
    }
    if (S != NONE)
    {
        back_move(b, m.base, S);
    }
}

static void store_value(Back *b, const TearLine *d, int V, Mem m) // the instruction alone
{
    Code *c = &b->c;
    int bits = tear_bits[d->ty];
    int prefix = bits == 16 ? 0x66 : 0;
    if (!d->imm)
    {
        op_mem(c, bits == 64, bits == 8 ? X_MOV_TO8 : X_MOV_TO, V, m, 0, prefix);
        return;
    }
    int32_t k = (int32_t)line_low(d);
    if (bits == 8)
    {
        byte(c, k);
    }
    else if (bits == 16)
    {
        byte(c, k >> 8);
        byte(c, k);
    }
    else
    {
        four(c, k);
    }
    op_mem(c, bits == 64, bits == 8 ? X_MOV_TO8_K : X_MOV_TO_K, 0, m,
           bits == 8    ? 1
           : bits == 16 ? 2
                        : 4,
           prefix);
}

static int stored(Back *b, const TearLine *d) // where the value is (NONE: it is a number)
{
    if (d->imm)
    {
        return NONE;
    }
    TearRef v = line_low(d);
    uint8_t was = ref_is_var(v) ? 0 : b->full[v];
    int V = back_touch(b, v, NONE, 0);
    if (!ref_is_var(v)) // only its low bits go
    {
        b->full[v] = was;
    }
    return V;
}

void back_store(Back *b, const TearLine *d)
{
    int V = stored(b, d), S;
    Mem m = back_base(b, d->a, (int32_t)line_high(d), RDX, &S);
    store_value(b, d, V < WORD ? V : RAX, m);
    if (V >= WORD)
    {
        back_move(b, RAX, V);
    }
    if (S != NONE)
    {
        back_move(b, RDX, S);
    }
}

void back_store_at(Back *b, const TearLine *d)
{
    int V = stored(b, d), X = back_touch(b, d->a, NONE, 0), S;
    int spare = X < WORD ? RDX : V < WORD ? RAX : NONE; // for the place
    TearRef to = line_high(d);
    Mem m = back_base(b, to, 0, spare, &S);
    if (S != NONE && spare == NONE) // three in the frame, and two registers: the address first
    {
        int scale = __builtin_ctz(tear_bits[d->ty] / 8);
        store_value(b, d, RAX, (Mem){RDX, NO_REG, 0, 0, -1, 0});
        back_move(b, RAX, V);
        lea(&b->c, 1, RDX, RDX, RAX, scale, 0);
        back_move(b, RAX, X);
        back_move(b, RDX, S);
        return;
    }
    add_index(&m, X < WORD ? X : RDX, d->ty);
    store_value(b, d, V < WORD ? V : RAX, m);
    if (V >= WORD)
    {
        back_move(b, RAX, V);
    }
    if (X >= WORD)
    {
        back_move(b, RDX, X);
    }
    if (S != NONE)
    {
        back_move(b, m.base, S);
    }
}

#define ZERO_INLINE 128 // up to so many bytes are cleared one after another
void back_zero(Back *b, const TearLine *d)
{
    Code *c = &b->c;
    Mem m = back_memory(b, d->a, 0);
    if (d->b <= ZERO_INLINE)
    {
        for (int64_t k = d->b; k;)
        {
            Mem at = m;
            k -= 16;
            at.up += (int32_t)k;
            op_mem(c, 0, X_MOVUPS_TO, 0, at, 0, 0);
        }
    }
    else // rax goes from -bytes up to zero
    {
        uint32_t end = code_done(c);
        m.index = RAX;
        m.up += (int32_t)d->b;
        byte(c, 0);
        byte(c, 0x70 | IF_NOT_EQUAL);
        byte(c, 16);
        op_reg(c, 1, X_ARITH_K8, K_ADD, RAX);
        op_mem(c, 0, X_MOVUPS_TO, 0, m, 0, 0);
        c->end[-(ptrdiff_t)end - 1] = (uint8_t)-(int)(code_done(c) - end);
        number_to(c, RAX, -d->b);
    }
    op_reg(c, 0, X_XORPS, 0, 0);
}
