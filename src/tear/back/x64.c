// x64.c: see x64.h.
#include "tear/back/x64.h"

void code_grow(Code *c)
{
    size_t done = c->end ? (size_t)(c->end - c->now) : 0;
    size_t size = c->end ? (size_t)(c->end - c->start) * 2 : 2048;
    if (size > INT32_MAX)
    {
        tear_fail(c->at, "a function of 2 GB of code");
    }
    uint8_t *start = tear_temp_bytes(c->at, size, 16);
    if (done)
    {
        memcpy(start + size - done, c->now, done);
    }
    c->start = start;
    c->end = start + size;
    c->now = c->end - done;
}

void code_hole(Code *c, int kind, uint64_t who, int64_t add)
{
    if (c->nhole == c->hole_cap)
    {
        uint32_t cap = c->hole_cap ? c->hole_cap * 2 : 16;
        TearHole *more = TEAR_TEMP(c->at, TearHole, cap);
        if (c->nhole)
        {
            memcpy(more, c->hole, c->nhole * sizeof *more);
        }
        c->hole = more;
        c->hole_cap = cap;
    }
    c->hole[c->nhole++] = (TearHole){.kind = kind, .at = code_done(c), .add = add, .who = who};
}

void op_mem(Code *c, int wide, int op, int reg, Mem m, int after, int prefix)
{
    int low = (reg & 7) << 3;
    if (m.base == RIP)
    {
        four(c, 0);
        code_hole(c, m.hole, m.who, m.up - after);
        byte(c, low | 5);
    }
    else if (m.base == NO_REG)
    {
        four(c, m.up);
        if (m.hole >= 0)
        {
            code_hole(c, m.hole, m.who, m.up);
        }
        byte(c, m.scale << 6 | (m.index == NO_REG ? 4 : m.index & 7) << 3 | 5);
        byte(c, low | 4);
    }
    else
    {
        int mod = !m.up && (m.base & 7) != RBP && m.hole < 0 ? 0
                  : m.up == (int8_t)m.up && m.hole < 0       ? 1
                                                             : 2;
        if (mod == 1)
        {
            byte(c, m.up);
        }
        else if (mod == 2)
        {
            four(c, m.up);
            if (m.hole >= 0)
            {
                code_hole(c, m.hole, m.who, m.up);
            }
        }
        if (m.index != NO_REG || (m.base & 7) == RSP)
        {
            byte(c, m.scale << 6 | (m.index == NO_REG ? 4 : m.index & 7) << 3 | (m.base & 7));
            byte(c, mod << 6 | low | 4);
        }
        else
        {
            byte(c, mod << 6 | low | (m.base & 7));
        }
    }
    opcode(c, op);
    int r = (wide != 0) << 3 | (reg > 7) << 2 | (m.index > 7) << 1 | (m.base > 7);
    if (r || (op == X_MOV_TO8 && reg > 3))
    {
        byte(c, 0x40 | r);
    }
    if (prefix)
    {
        byte(c, prefix);
    }
}

// d = base + index * 2^scale + up, where base or index may be missing
void lea(Code *c, int wide, int d, int base, int index, int scale, int64_t up)
{
    op_mem(c, wide, X_LEA, d, (Mem){base, index, scale, (int32_t)up, -1, 0}, 0, 0);
}

void number_to(Code *c, int reg, int64_t k)
{
    if (!k)
    {
        op_reg(c, 0, X_XOR_TO, reg, reg);
    }
    else if ((uint64_t)k == (uint32_t)k)
    {
        four(c, k);
        byte(c, 0xb8 | (reg & 7));
        rex(c, 0, 0, 0, reg, 0);
    }
    else if (k == (int32_t)k)
    {
        four(c, k);
        op_reg(c, 1, X_MOV_TO_K, 0, reg);
    }
    else
    {
        c->now -= 8;
        memcpy(c->now, &k, 8);
        byte(c, 0xb8 | (reg & 7));
        rex(c, 1, 0, 0, reg, 0);
    }
}

void jump_to(Code *c, int cc, uint32_t to)
{
    int64_t far = (int64_t)code_done(c) - to;
    if (cc == ALWAYS && !far)
    {
        return;
    }
    if (far <= 127)
    {
        byte(c, (int)far);
        byte(c, cc == ALWAYS ? 0xeb : 0x70 | cc);
        return;
    }
    four(c, far);
    if (cc == ALWAYS)
    {
        byte(c, 0xe9);
    }
    else
    {
        byte(c, 0x80 | cc);
        byte(c, 0x0f);
    }
}
