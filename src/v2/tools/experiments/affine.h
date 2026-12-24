// Research only. Included by the temporary build in affine.py, never by make.
// Interpret each defined slot as a*x + b in Z/(2^64), with x the input slot.
// Do not touch the original instructions until the entire function is accepted.
typedef struct
{
    uint64_t a, b;
} Affine;

static int affine_reduce(MirFunc *f)
{
    if (f->param_slots != 1 || f->ret_slots != 1 || f->nlabels || f->nstrings ||
        f->frame_size < 2 || f->frame_size > 64 || f->n < 6 || f->code[f->n - 1].op != MIR_RET)
        return 0;

    Affine slot[64];
    uint64_t defined = 1;
    slot[0] = (Affine){1, 0};
    for (size_t i = 0; i + 1 < f->n; i++)
    {
        const MirInst *in = &f->code[i];
        if (in->d >= f->frame_size)
            return 0;
        Affine v = {0, in->imm};
        if (in->op != MIR_CONST)
        {
            if (in->a >= f->frame_size || !(defined & (UINT64_C(1) << in->a)))
                return 0;
            Affine x = slot[in->a];
            if (in->op == MIR_COPY)
                v = x;
            else
            {
                if ((in->op != MIR_BIN && in->op != MIR_BINI) || in->var != MV_U64)
                    return 0;
                if (in->op == MIR_BIN)
                {
                    if (in->b >= f->frame_size || !(defined & (UINT64_C(1) << in->b)))
                        return 0;
                    v = slot[in->b];
                }
                switch (in->sub)
                {
                case MB_ADD: v = (Affine){x.a + v.a, x.b + v.b}; break;
                case MB_SUB: v = (Affine){x.a - v.a, x.b - v.b}; break;
                case MB_MUL:
                    if (x.a && v.a)
                        return 0;
                    v = (Affine){x.a * v.b + x.b * v.a, x.b * v.b};
                    break;
                default: return 0;
                }
            }
        }
        defined |= UINT64_C(1) << in->d;
        slot[in->d] = v;
    }
    Affine r = slot[0];
    size_t n = 0;
    if (!r.a)
        f->code[n++] = (MirInst){.op = MIR_CONST, .d = 0, .imm = r.b};
    else
    {
        for (int add = 0; add < 2; add++)
        {
            uint64_t c = add ? r.b : r.a;
            if (c == (add ? 0u : 1u))
                continue;
            MirInst op = {.op = MIR_BINI, .sub = add ? MB_ADD : MB_MUL, .var = MV_U64, .imm = c};
            if (c > UINT16_MAX)
            {
                f->code[n++] = (MirInst){.op = MIR_CONST, .d = 1, .imm = c};
                op.op = MIR_BIN;
                op.imm = 0;
                op.b = 1;
            }
            f->code[n++] = op;
        }
    }
    f->code[n++] = (MirInst){.op = MIR_RET};
    f->n = n;
    return 1;
}

static void affine_trial(MirFunc *f)
{
    static const char *mode;
    if (!mode)
        mode = getenv("AFFINE_TRIAL");
    int reduced = 0;
    if (mode && mode[0] == 'e')
        reduced = affine_reduce(f);
    if (!reduced)
        mir_optimize(f);
    if (mode && mode[0] == 'l')
        reduced = affine_reduce(f);
    if (reduced && getenv("AFFINE_TRACE"))
        fputs("affine\n", stderr);
}
