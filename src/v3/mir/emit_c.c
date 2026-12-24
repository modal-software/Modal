// emit_c.c (v3): the C emission of MIR. Each instruction of defs/mir.def becomes a `static
// inline` function whose body is the table's expression; a MIR function becomes a C function
// that calls them, one per instruction. The C compiler inlines and allocates the registers.
//
// The instructions that need their program (effects *_RT) name things only a whole program
// has: m_data and m_bss (its data and its variables), m_msgs and m_trap (a stop), m_write_*
// (its output). mir_emit_c_program writes those before the functions. A call is not one of
// them: `arg` and `call` become a direct C call, f7(r3, r4), to a function whose parameters
// are its registers 1..nargs (emit_fn writes them itself).
#include "v3/base/out.h"
#include "v3/base/ptime.h"
#include "v3/base/region.h"
#include "v3/mir/mir.h"

#include <stdlib.h>
#include <string.h>

#define MIR_FX_(e) MIR_FX_##e

// The text of the semantics: here A, B and K are the parameters of the generated function, so
// they are not macros and the expression is printed as the table wrote it.
static void emit_ops(Out *out, int rt)
{
#define MIR_EMIT_RET_VAL(...) "return (uint64_t)(" #__VA_ARGS__ ");"
#define MIR_EMIT_RET_CTL(...) "return (" #__VA_ARGS__ ") != 0;"
#define MIR_EMIT_RET_EFF(...) #__VA_ARGS__ ";"
#define MIR_EMIT_TYPE_VAL "uint64_t"
#define MIR_EMIT_TYPE_CTL "int"
#define MIR_EMIT_TYPE_EFF "void"
#define MIR_INST(name, kind, d, a, b, k, fx, fold, ...)                                            \
    if (((MIR_FX_(fx) & MIR_FX_RT) != 0) == rt && strcmp(#name, "arg") != 0 &&                     \
        strcmp(#name, "call") != 0 && strcmp(#name, "callg") != 0 &&                               \
        strcmp(#name, "phi") != 0 && strcmp(#name, "callf") != 0 &&                                \
        strcmp(#name, "hold") != 0 && strcmp(#name, "hold_str") != 0 &&                            \
        strcmp(#name, "raise") != 0)                                                               \
    {                                                                                              \
        out_fmt(out, "static inline " MIR_EMIT_TYPE_##kind                                         \
                " mir_op_" #name "(uint64_t a_, uint64_t b_, uint64_t k_)\n{\n"            \
                "    int64_t A = (int64_t)a_, B = (int64_t)b_, K = (int64_t)k_;\n"                \
                "    (void)A; (void)B; (void)K;\n    " MIR_EMIT_RET_##kind(__VA_ARGS__) "\n}\n\n"); \
    }
#include "v3/defs/mir.def"
#undef MIR_INST
}

static void out_done(FILE *file, Out *out)
{
    fwrite(out->data, 1, out->len, file);
    out_free(out);
}

void mir_emit_c_prelude(FILE *file)
{
    Out out = {0};
    out_str(&out, "#include <stdint.h>\n\n");
    emit_ops(&out, 0);
    out_done(file, &out);
}

// `self` is the function's index in its program (UINT32_MAX: none); `callee_self` is the name
// its calls to itself use: a recursion is written as a pair, f and m2_f, each inline and each
// calling the other, so the C compiler unrolls it one level (as v2 does).
static void emit_params(Out *out, const MirFunc *f, int names)
{
    for (uint32_t r = 1; r <= f->nargs; r++)
    {
        if (names)
        {
            out_fmt(out, "%suint64_t r%u", r > 1 ? ", " : "", r);
        }
        else
        {
            out_fmt(out, "%suint64_t", r > 1 ? ", " : "");
        }
    }
    out_fmt(out, "%s)", f->nargs ? "" : "void");
}

// What the stack plan decides for one function (see stack_plan_of): whether it checks the stack
// (a call cycle that is not cut by a tail call), and how far down its entry touches the stack
// when it has no check but a frame of some size (M_PROBE; 0: it does not).
typedef struct
{
    int check;
    uint32_t probe;
    int forks; // the program has a fork with a branch that may stop: a boundary sets its record apart
} FnPlan;

// Is the call at `pc` a tail call (written M_TAIL, which does not grow the stack)? A tail call
// returns the result straight to r0 and ends the function; it needs the same prototype and no
// argument that may point into this function's frame (the lowering says so: b is 1 on the call).
// `*end` is where the emitter goes on after it.
static int call_is_tail(const MirFunc *f, const uint8_t *is_target, uint32_t pc, int by_pointer,
                        uint32_t *end)
{
    const MirInst *i = &f->code[pc];
    uint32_t nargs = 0;
    while (nargs < pc && f->code[pc - 1 - nargs].op == MIR_arg)
    {
        nargs++;
    }
    uint32_t j = pc + 1;
    if (i->op != MIR_call || by_pointer || i->b != 1 || nargs != f->nargs || j >= f->len ||
        f->code[j].op != MIR_move || f->code[j].d != 0 || f->code[j].a != i->d ||
        (is_target && is_target[j]))
    {
        return 0;
    }
    j++;
    *end = j;
    return j == f->len || (f->code[j].op == MIR_jump && (uint32_t)f->code[j].k == f->len &&
                           !(is_target && is_target[j]));
}

int mir_tail_at(const MirFunc *f, uint32_t pc, uint32_t *end)
{
    return call_is_tail(f, NULL, pc, 0, end);
}

// The same rule from outside (--audit): the call at `pc` is a tail call that does not grow the stack.
int mir_call_is_tail(const MirFunc *f, uint32_t pc)
{
    uint8_t *is_target = calloc((size_t)f->len + 1, 1);
    for (uint32_t i = 0; i < f->len; i++)
    {
        if (mir_info[f->code[i].op].role[3] == MIR_ROLE_T)
        {
            is_target[f->code[i].k] = 1;
        }
    }
    uint32_t end;
    int tail = call_is_tail(f, is_target, pc, 0, &end);
    free(is_target);
    return tail;
}

// ---- the frame in registers (docs/size.md, finding 1). The lowering gives a function one block of
// memory, `fp`, and takes every slot of it as `addi fp, offset`. A C compiler cannot see through
// that block: it is one array, and an address handed to a call (or kept in a register that is
// copied) makes all of it escape, so none of its slots can live in a register. Here the block is
// split where the lowering split it, at the offsets `addi fp` names, into objects of their own, and
// each object whose address is only ever used to read or write at a constant offset (never
// handed to a call, stored, copied into a variable, or indexed by a value) becomes C locals, one
// for each (offset, width) it is accessed at. The other objects stay arrays, each its own, and
// an access at a known place names the array. Nothing of this reaches the MIR: the instructions
// are the same, the emission reads them differently.
typedef struct
{
    uint32_t obj;
    uint32_t off;
    uint8_t w;
} FrSlot;

typedef struct
{
    uint32_t start, extent;
    uint8_t escaped; // its address is used for more than reading and writing at a known offset
    uint8_t scalar;  // it is C locals
    uint32_t slot0, nslots;
} FrObj;

typedef struct
{
    uint32_t nobj;
    FrObj *obj;
    FrSlot *slots; // by object, then offset
    uint32_t nslots;
    int32_t *aobj; // per register: the object it points into (-1: it is not a known address)
    int64_t *aoff; // and the offset
    uint8_t *derive; // per instruction: it computes a known address from another
    uint8_t *dead;   // per register: it only holds the address of a scalar object
} FramePlan;

static int slot_cmp(const void *x, const void *y)
{
    const FrSlot *a = x, *b = y;
    if (a->obj != b->obj)
    {
        return a->obj < b->obj ? -1 : 1;
    }
    if (a->off != b->off)
    {
        return a->off < b->off ? -1 : 1;
    }
    return (int)a->w - (int)b->w;
}

// The width of an access of memory by an instruction (0: it is not one); *store says it writes.
static int access_width(uint16_t op, int *store)
{
    *store = 0;
    switch (op)
    {
    case MIR_load: return 8;
    case MIR_ld8u: case MIR_ld8s: return 1;
    case MIR_ld16u: case MIR_ld16s: return 2;
    case MIR_ld32u: case MIR_ld32s: return 4;
    case MIR_store: *store = 1; return 8;
    case MIR_st8: *store = 1; return 1;
    case MIR_st16: *store = 1; return 2;
    case MIR_st32: *store = 1; return 4;
    default: return 0;
    }
}

static void frame_plan_free(FramePlan *p)
{
    if (p)
    {
        free(p->obj);
        free(p->slots);
        free(p->aobj);
        free(p->aoff);
        free(p->derive);
        free(p->dead);
        free(p);
    }
}

static int obj_find(const FramePlan *p, int64_t start)
{
    for (uint32_t o = 0; o < p->nobj; o++)
    {
        if ((int64_t)p->obj[o].start == start)
        {
            return (int)o;
        }
    }
    return -1;
}

// The slots of object o that start in [off, off+len) must tile it exactly (tile = 1) or at least
// lie wholly within it (tile = 0). Returns the first slot index of the range in *first and their
// count in *n.
static int slots_in(const FramePlan *p, uint32_t o, int64_t off, int64_t len, int tile, uint32_t *first,
                    uint32_t *n)
{
    const FrObj *ob = &p->obj[o];
    int64_t pos = off;
    *first = ob->slot0;
    *n = 0;
    int started = 0;
    for (uint32_t s = ob->slot0; s < ob->slot0 + ob->nslots; s++)
    {
        const FrSlot *sl = &p->slots[s];
        int64_t lo = sl->off, hi = lo + sl->w;
        if (hi <= off || lo >= off + len)
        {
            continue; // (outside the range)
        }
        if (lo < off || hi > off + len)
        {
            return 0; // straddles its edge
        }
        if (!started)
        {
            started = 1;
            *first = s;
        }
        if (tile && lo != pos)
        {
            return 0; // a gap
        }
        pos = hi;
        (*n)++;
    }
    return !tile || pos == off + len;
}

static FramePlan *frame_plan(const MirFunc *f)
{
    if (!f->nframe)
    {
        return NULL;
    }
    uint32_t nr = f->nregs;
    uint32_t *defs = calloc(nr + 1, sizeof(uint32_t));
    int64_t *cv = calloc(nr + 1, sizeof(int64_t));
    uint8_t *isc = calloc(nr + 1, 1);
    FramePlan *p = calloc(1, sizeof(FramePlan));
    p->aobj = malloc((nr + 1) * sizeof(int32_t));
    p->aoff = calloc(nr + 1, sizeof(int64_t));
    p->derive = calloc(f->len + 1, 1);
    p->dead = calloc(nr + 1, 1);
    for (uint32_t r = 0; r <= nr; r++)
    {
        p->aobj[r] = -1;
    }
    int ok = 1;
    for (uint32_t r = 1; r <= f->nargs; r++)
    {
        defs[r]++;
    }
    defs[f->fp]++;
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *i = &f->code[pc];
        const MirInfo *info = &mir_info[i->op];
        if (info->role[0] == MIR_ROLE_W)
        {
            defs[i->d]++;
        }
        for (int s = 1; s <= 2; s++) // fp is only the base of `addi`
        {
            int32_t r = s == 1 ? i->a : i->b;
            if (info->role[s] == MIR_ROLE_R && (uint32_t)r == f->fp && !(i->op == MIR_addi && s == 1))
            {
                ok = 0;
            }
        }
    }
    // the objects: the offsets `addi fp` names
    uint32_t cap = 8, n = 0;
    uint32_t *starts = malloc(cap * sizeof(uint32_t));
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *i = &f->code[pc];
        if (i->op == MIR_const && defs[i->d] == 1)
        {
            isc[i->d] = 1;
            cv[i->d] = i->k;
        }
        if (i->op == MIR_addi && (uint32_t)i->a == f->fp)
        {
            if (i->k < 0 || (uint64_t)i->k >= f->nframe)
            {
                ok = 0;
                continue;
            }
            if (n == cap)
            {
                cap *= 2;
                starts = realloc(starts, cap * sizeof(uint32_t));
            }
            starts[n++] = (uint32_t)i->k;
        }
    }
    // (r0 and the parameters are not single-def constants; a `const` of a register written again is not one)
    for (uint32_t a = 1; a < n; a++) // insertion sort, then unique
    {
        for (uint32_t b = a; b > 0 && starts[b - 1] > starts[b]; b--)
        {
            uint32_t t = starts[b];
            starts[b] = starts[b - 1];
            starts[b - 1] = t;
        }
    }
    uint32_t u = 0;
    for (uint32_t a = 0; a < n; a++)
    {
        if (u == 0 || starts[u - 1] != starts[a])
        {
            starts[u++] = starts[a];
        }
    }
    p->nobj = u;
    p->obj = calloc(u ? u : 1, sizeof(FrObj));
    for (uint32_t o = 0; o < u; o++)
    {
        p->obj[o].start = starts[o];
        p->obj[o].extent = (o + 1 < u ? starts[o + 1] : f->nframe) - starts[o];
    }
    free(starts);
    if (!ok || !u)
    {
        goto fail;
    }
    // the registers that hold a known address
    for (int changed = 1; changed;)
    {
        changed = 0;
        for (uint32_t pc = 0; pc < f->len; pc++)
        {
            const MirInst *i = &f->code[pc];
            if (p->derive[pc] || defs[i->d] != 1 || mir_info[i->op].role[0] != MIR_ROLE_W)
            {
                continue;
            }
            int32_t obj = -1;
            int64_t off = 0;
            if (i->op == MIR_addi && (uint32_t)i->a == f->fp)
            {
                obj = obj_find(p, i->k);
            }
            else if (i->op == MIR_addi && p->aobj[i->a] >= 0)
            {
                obj = p->aobj[i->a];
                off = p->aoff[i->a] + i->k;
            }
            else if (i->op == MIR_add && p->aobj[i->a] >= 0 && isc[i->b])
            {
                obj = p->aobj[i->a];
                off = p->aoff[i->a] + cv[i->b];
            }
            else if (i->op == MIR_add && p->aobj[i->b] >= 0 && isc[i->a])
            {
                obj = p->aobj[i->b];
                off = p->aoff[i->b] + cv[i->a];
            }
            else if (i->op == MIR_sub && p->aobj[i->a] >= 0 && isc[i->b])
            {
                obj = p->aobj[i->a];
                off = p->aoff[i->a] - cv[i->b];
            }
            else if (i->op == MIR_move && p->aobj[i->a] >= 0)
            {
                obj = p->aobj[i->a];
                off = p->aoff[i->a];
            }
            if (obj >= 0)
            {
                p->aobj[i->d] = obj;
                p->aoff[i->d] = off;
                p->derive[pc] = 1;
                changed = 1;
            }
        }
    }
    // an `addi fp` into a register written more than once is an address we do not follow
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *i = &f->code[pc];
        if (i->op == MIR_addi && (uint32_t)i->a == f->fp && !p->derive[pc])
        {
            int o = obj_find(p, i->k);
            if (o >= 0)
            {
                p->obj[o].escaped = 1;
            }
        }
    }
    // the uses
    uint32_t scap = 16;
    FrSlot *acc = malloc(scap * sizeof(FrSlot));
    uint32_t nacc = 0;
    for (uint32_t pc = 0; pc < f->len && ok; pc++)
    {
        const MirInst *i = &f->code[pc];
        const MirInfo *info = &mir_info[i->op];
        if (p->derive[pc])
        {
            continue;
        }
        int store, w = access_width(i->op, &store);
        for (int s = 1; s <= 2; s++)
        {
            int32_t r = s == 1 ? i->a : i->b;
            if (info->role[s] != MIR_ROLE_R || p->aobj[r] < 0)
            {
                continue;
            }
            FrObj *ob = &p->obj[p->aobj[r]];
            int64_t off = p->aoff[r];
            int64_t len = 0;
            if (w && s == 1)
            {
                off += i->k;
                len = w;
            }
            else if ((i->op == MIR_zero && s == 1) || (i->op == MIR_copy))
            {
                len = i->k;
            }
            else
            {
                ob->escaped = 1; // (a store of the address itself is this too)
                continue;
            }
            if (off < 0 || len < 0 || off + len > (int64_t)ob->extent)
            {
                ok = 0; // an access that leaves its object: the lowering does not mean them apart
                break;
            }
            if (w)
            {
                if (nacc == scap)
                {
                    scap *= 2;
                    acc = realloc(acc, scap * sizeof(FrSlot));
                }
                acc[nacc++] = (FrSlot){(uint32_t)p->aobj[r], (uint32_t)off, (uint8_t)w};
            }
        }
    }
    if (!ok)
    {
        free(acc);
        goto fail;
    }
    qsort(acc, nacc, sizeof(FrSlot), slot_cmp);
    p->slots = malloc((nacc + 1) * sizeof(FrSlot));
    for (uint32_t a = 0; a < nacc; a++)
    {
        if (p->nslots && slot_cmp(&p->slots[p->nslots - 1], &acc[a]) == 0)
        {
            continue;
        }
        p->slots[p->nslots++] = acc[a];
    }
    free(acc);
    for (uint32_t s = 0; s < p->nslots; s++)
    {
        FrObj *ob = &p->obj[p->slots[s].obj];
        if (!ob->nslots)
        {
            ob->slot0 = s;
        }
        ob->nslots++;
        if (s > ob->slot0 && p->slots[s].off < p->slots[s - 1].off + p->slots[s - 1].w)
        {
            ob->escaped = 1; // (two accesses overlap: not one slot)
        }
    }
    // zero and copy need slots that fit them; what does not leaves its object an array
    for (int changed = 1; changed;)
    {
        changed = 0;
        for (uint32_t pc = 0; pc < f->len; pc++)
        {
            const MirInst *i = &f->code[pc];
            if (i->op != MIR_zero && i->op != MIR_copy)
            {
                continue;
            }
            int32_t ro[2] = {p->aobj[i->a], i->op == MIR_copy ? p->aobj[i->b] : -1};
            int64_t of[2] = {p->aoff[i->a], i->op == MIR_copy ? p->aoff[i->b] : 0};
            uint32_t first[2], cnt[2];
            int cand[2] = {0, 0};
            for (int side = 0; side < 2; side++)
            {
                if (ro[side] < 0 || p->obj[ro[side]].escaped)
                {
                    continue;
                }
                if (!slots_in(p, (uint32_t)ro[side], of[side], i->k, i->op == MIR_copy, &first[side],
                              &cnt[side]))
                {
                    p->obj[ro[side]].escaped = 1;
                    changed = 1;
                    continue;
                }
                cand[side] = 1;
            }
            if (cand[0] && cand[1]) // both are locals: the same slots, at the same places
            {
                int same = cnt[0] == cnt[1];
                for (uint32_t s = 0; same && s < cnt[0]; s++)
                {
                    const FrSlot *x = &p->slots[first[0] + s], *y = &p->slots[first[1] + s];
                    same = (int64_t)x->off - of[0] == (int64_t)y->off - of[1] && x->w == y->w;
                }
                if (!same)
                {
                    p->obj[ro[0]].escaped = p->obj[ro[1]].escaped = 1;
                    changed = 1;
                }
            }
        }
    }
    int any = 0;
    for (uint32_t o = 0; o < p->nobj; o++)
    {
        p->obj[o].scalar = !p->obj[o].escaped && p->obj[o].nslots > 0;
        any |= p->obj[o].scalar;
    }
    for (uint32_t r = 0; r <= nr; r++)
    {
        p->dead[r] = p->aobj[r] >= 0 && p->obj[p->aobj[r]].scalar;
    }
    // an object nothing touches by a slot but has an address used: not a local (no slots)
    free(defs);
    free(cv);
    free(isc);
    (void)any;
    return p;
fail:
    free(defs);
    free(cv);
    free(isc);
    frame_plan_free(p);
    return NULL;
}

static uint32_t obj_align(uint32_t start)
{
    uint32_t a = 16;
    while (a > 1 && start % a)
    {
        a /= 2;
    }
    return a;
}

// The declarations of the plan: an array for each object that stays in memory, locals for the others.
static void frame_declare(Out *out, const FramePlan *p)
{
    for (uint32_t o = 0; o < p->nobj; o++)
    {
        const FrObj *ob = &p->obj[o];
        if (ob->scalar)
        {
            for (uint32_t s = ob->slot0; s < ob->slot0 + ob->nslots; s++)
            {
                out_fmt(out, "    uint%u_t s%u_%u = 0;\n", p->slots[s].w * 8u, ob->start, p->slots[s].off);
            }
        }
        else
        {
            out_fmt(out, "    uint8_t o%u[%u] __attribute__((aligned(%u)));\n", ob->start,
                    ob->extent ? ob->extent : 1, obj_align(ob->start));
        }
    }
}

// The text of the address in register r when it is a known place in an array: a use of it as the
// address of an access names the array.
static const char *frame_place(const FramePlan *p, int32_t r, char *buf, size_t n)
{
    if (r < 0 || p->aobj[r] < 0 || p->obj[p->aobj[r]].scalar)
    {
        return NULL;
    }
    fmt_text(buf, n, "(uint64_t)(uintptr_t)(o%u + %lld)", p->obj[p->aobj[r]].start,
             (long long)p->aoff[r]);
    return buf;
}

static const char *slot_text(const FramePlan *p, uint32_t s, char *buf, size_t n)
{
    fmt_text(buf, n, "s%u_%u", p->obj[p->slots[s].obj].start, p->slots[s].off);
    return buf;
}

static uint32_t slot_find(const FramePlan *p, int32_t obj, int64_t off, int w)
{
    const FrObj *ob = &p->obj[obj];
    for (uint32_t s = ob->slot0; s < ob->slot0 + ob->nslots; s++)
    {
        if ((int64_t)p->slots[s].off == off && p->slots[s].w == w)
        {
            return s;
        }
    }
    abort(); // (the plan made a slot of every access)
}

// Writes the instruction at pc when the plan takes it over; 0: the generic emission does.
static int frame_emit(Out *out, const MirFunc *f, const FramePlan *p, uint32_t pc)
{
    const MirInst *i = &f->code[pc];
    char sb[48], ab[96];
    if (i->op == MIR_addi && (uint32_t)i->a == f->fp)
    {
        const FrObj *ob = &p->obj[obj_find(p, i->k)];
        if (!ob->scalar)
        {
            out_fmt(out, "    r%d = (uint64_t)(uintptr_t)o%u;\n", i->d, ob->start);
        }
        return 1;
    }
    if (p->derive[pc])
    {
        return p->dead[i->d];
    }
    int store, w = access_width(i->op, &store);
    int sa = i->a >= 0 && mir_info[i->op].role[1] == MIR_ROLE_R && p->aobj[i->a] >= 0 &&
             p->obj[p->aobj[i->a]].scalar;
    if (w && sa)
    {
        uint32_t s = slot_find(p, p->aobj[i->a], p->aoff[i->a] + i->k, w);
        slot_text(p, s, sb, sizeof(sb));
        if (store)
        {
            out_fmt(out, "    %s = (uint%d_t)r%d;\n", sb, w * 8, i->b);
        }
        else
        {
            const char *sgn = i->op == MIR_ld8s ? "(int64_t)(int8_t)" : i->op == MIR_ld16s ? "(int64_t)(int16_t)"
                              : i->op == MIR_ld32s ? "(int64_t)(int32_t)" : "";
            out_fmt(out, "    r%d = (uint64_t)%s%s;\n", i->d, sgn, sb);
        }
        return 1;
    }
    if (i->op == MIR_zero && sa)
    {
        uint32_t first, n;
        slots_in(p, (uint32_t)p->aobj[i->a], p->aoff[i->a], i->k, 0, &first, &n);
        for (uint32_t s = first; s < first + n; s++)
        {
            out_fmt(out, "    %s = 0;\n", slot_text(p, s, sb, sizeof(sb)));
        }
        return 1;
    }
    if (i->op == MIR_copy)
    {
        int sb_ = p->aobj[i->b] >= 0 && p->obj[p->aobj[i->b]].scalar;
        if (!sa && !sb_)
        {
            return 0;
        }
        uint32_t fd = 0, nd = 0, fs = 0, ns = 0;
        if (sa)
        {
            slots_in(p, (uint32_t)p->aobj[i->a], p->aoff[i->a], i->k, 1, &fd, &nd);
        }
        if (sb_)
        {
            slots_in(p, (uint32_t)p->aobj[i->b], p->aoff[i->b], i->k, 1, &fs, &ns);
        }
        uint32_t n = sa ? nd : ns;
        for (uint32_t s = 0; s < n; s++)
        {
            char t1[48], t2[48];
            if (sa && sb_)
            {
                out_fmt(out, "    %s = %s;\n", slot_text(p, fd + s, t1, sizeof(t1)),
                        slot_text(p, fs + s, t2, sizeof(t2)));
            }
            else if (sa)
            {
                const FrSlot *sl = &p->slots[fd + s];
                const char *src = frame_place(p, i->b, ab, sizeof(ab));
                char rb[24];
                if (!src)
                {
                    fmt_text(rb, sizeof(rb), "r%d", i->b);
                    src = rb;
                }
                out_fmt(out, "    %s = *(const uint%u_t *)(uintptr_t)((uint64_t)%s + %lld);\n",
                        slot_text(p, fd + s, t1, sizeof(t1)), sl->w * 8u, src,
                        (long long)sl->off - p->aoff[i->a]);
            }
            else
            {
                const FrSlot *sl = &p->slots[fs + s];
                const char *dst = frame_place(p, i->a, ab, sizeof(ab));
                char ra[24];
                if (!dst)
                {
                    fmt_text(ra, sizeof(ra), "r%d", i->a);
                    dst = ra;
                }
                out_fmt(out, "    *(uint%u_t *)(uintptr_t)((uint64_t)%s + %lld) = %s;\n", sl->w * 8u,
                        dst, (long long)sl->off - p->aoff[i->b], slot_text(p, fs + s, t1, sizeof(t1)));
            }
        }
        return 1;
    }
    return 0;
}

static void emit_fn(Out *out, const MirFunc *f, const char *name, const char *storage,
                    uint32_t self, const char *callee_self, int by_pointer, FnPlan plan)
{
    const int cur_grows = plan.check;
    uint8_t *is_target = calloc((size_t)f->len + 1, 1);
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        if (mir_info[f->code[pc].op].role[3] == MIR_ROLE_T)
        {
            is_target[f->code[pc].k] = 1;
        }
    }
    out_fmt(out, "%suint64_t %s(", storage, name);
    if (by_pointer) // the stand-alone function of X1 takes its arguments as an array
    {
        out_str(out, "const uint64_t *args)");
    }
    else
    {
        emit_params(out, f, 1);
    }
    out_str(out, "\n{\n");
    if (plan.probe && !by_pointer)
    {
        out_fmt(out, "    M_PROBE(%u);\n", plan.probe);
    }
    const MirInst *pend[64]; // the `arg`s since the last call: the lowering emits them in a row
    uint32_t npend = 0;
    // A big frame in a function that checks the stack is taken after the check (as v2 declares
    // its arrays inside the body): reserved at the entry, its pages would be touched (stack clash
    // probes) before the check could say the stack is full.
    int late = 0;
    if (f->nframe > 4096 && cur_grows && !by_pointer)
    {
        for (uint32_t pc = 0; pc < f->len && !late; pc++)
        {
            late = f->code[pc].op == MIR_stack;
        }
    }
    // Where the stack check goes (as v2: where the recursion calls, past the early returns, so the
    // leaves of a recursion do not pay for it). It moves from the `stack` instruction down to the
    // first call when every branch before that call goes forward within that stretch or returns,
    // and nothing after the call branches back into it: then every path to a call meets it. A big
    // frame taken after the check (late) keeps it at the entry, since the stretch may use it.
    uint32_t check_at = UINT32_MAX;
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        if (f->code[pc].op == MIR_stack)
        {
            check_at = pc;
            break;
        }
    }
    if (check_at != UINT32_MAX && !late)
    {
        // (a tail call does not grow the stack: the check goes to the first call that does)
        uint32_t call = check_at + 1, ignored = 0;
        while (call < f->len &&
               ((!mir_is_call(f->code[call].op) && !mir_is_sink(f->code[call].op)) ||
                call_is_tail(f, is_target, call, by_pointer, &ignored)))
        {
            call++;
        }
        int ok = call < f->len;
        for (uint32_t pc = 0; ok && pc < f->len; pc++)
        {
            if (mir_info[f->code[pc].op].role[3] != MIR_ROLE_T)
            {
                continue;
            }
            uint32_t to = (uint32_t)f->code[pc].k;
            if (pc > check_at && pc < call) // in the stretch: forward within it, or a return
            {
                ok = to == f->len || (to > pc && to <= call);
            }
            else if (pc >= call) // past it: never back into the stretch
            {
                ok = !(to > check_at && to <= call);
            }
        }
        if (ok)
        {
            check_at = call;
        }
    }
    // The frame in pieces (frame_plan): not where a stop comes back to the function (a boundary), where
    // a local changed since its setjmp has no value to come back to, nor in the big frame taken late.
    FramePlan *fpn = NULL;
    if (!by_pointer && !late)
    {
        int boundary = 0;
        for (uint32_t pc = 0; pc < f->len; pc++)
        {
            int op = f->code[pc].op;
            boundary |= op == MIR_callg || op == MIR_callf || op == MIR_hold || op == MIR_hold_str;
        }
        fpn = boundary ? NULL : frame_plan(f);
    }
    if (fpn)
    {
        frame_declare(out, fpn);
    }
    else if (f->nframe && !late)
    {
        out_fmt(out, "    uint8_t fr[%u] __attribute__((aligned(16)));\n", f->nframe);
    }
    for (uint32_t r = 0; r < f->nregs; r++)
    {
        if (fpn && (fpn->dead[r] || r == f->fp))
        {
            continue;
        }
        if (r >= 1 && r <= f->nargs)
        {
            if (by_pointer)
            {
                out_fmt(out, "    uint64_t r%u = args[%u];\n", r, r - 1);
            }
            continue;
        }
        if (f->nframe && r == f->fp && !late)
        {
            out_fmt(out, "    uint64_t r%u = (uint64_t)(uintptr_t)fr;\n", r);
        }
        else
        {
            out_fmt(out, "    uint64_t r%u = 0;\n", r);
        }
    }
    // `br_ifz c, T; ...; jump E; T:` with nothing else entering the middle is written as the
    // structured `if (!c) { ...; goto E; }` (as v2 writes its ifs): the C compiler lays the two
    // arms out better than it does a goto over a goto.
    uint32_t close_at = UINT32_MAX;
    for (uint32_t pc = 0; pc <= f->len; pc++)
    {
        if (is_target[pc])
        {
            out_fmt(out, "L%u:;\n", pc);
        }
        if (pc == f->len)
        {
            break;
        }
        const MirInst *i = &f->code[pc];
        const MirInfo *info = &mir_info[i->op];
        if (i->op == MIR_arg)
        {
            if (npend < 64)
            {
                pend[npend++] = i;
            }
            continue;
        }
        if (pc == check_at && i->op != MIR_stack && cur_grows && !by_pointer)
        {
            const MirInst *st = f->code;
            while (st->op != MIR_stack)
            {
                st++;
            }
            out_fmt(out, "    M_STACK(%u, %lld);\n", f->nframe, (long long)st->k);
        }
        if (i->op == MIR_stack)
        {
            if (cur_grows && !by_pointer && pc == check_at)
            {
                out_fmt(out, "    M_STACK(%u, %lld);\n", f->nframe, (long long)i->k);
                if (late)
                {
                    out_fmt(out, "    r%u = (uint64_t)(uintptr_t)__builtin_alloca(%u);\n", f->fp,
                            f->nframe);
                }
            }
            continue;
        }
        if (i->op == MIR_sys) // std.sys.call: the output so far first, then the call
        {
            out_fmt(out, "    if (mrt_len) mrt_flush();\n    r%d = m_sys(", i->d);
            for (uint32_t n = 0; n < 7; n++)
            {
                out_fmt(out, "%sr%d", n ? ", " : "", n < npend ? pend[n]->a : 0);
            }
            out_str(out, ");\n");
            npend = 0;
            continue;
        }
        if (i->op == MIR_raise)
        {
            out_fmt(out, "    m_raise((m_rec *)(uintptr_t)r%d);\n", i->a);
            continue;
        }
        if (i->op == MIR_hold)
        {
            out_fmt(out, "    m_hold((m_rec *)(uintptr_t)r%d, m_kinds[%lld], &m_msgs[%lld], 0, 0, 0);\n", i->a,
                    (long long)i->k, (long long)i->k);
            continue;
        }
        if (i->op == MIR_trap_str || i->op == MIR_hold_str) // the pairs before it are the parts only the run knows
        {
            uint32_t nd = npend / 2;
            out_fmt(out, "    { const uint8_t *tp[] = {");
            for (uint32_t n = 0; n < nd; n++)
            {
                out_fmt(out, "(const uint8_t *)(uintptr_t)r%d,", pend[2 * n]->a);
            }
            out_fmt(out, "0}; uint64_t tn[] = {");
            for (uint32_t n = 0; n < nd; n++)
            {
                out_fmt(out, "r%d,", pend[2 * n + 1]->a);
            }
            out_str(out, i->op == MIR_trap_str ? "0}; m_trap_str(" : "0}; m_hold(");
            if (i->op == MIR_hold_str)
            {
                out_fmt(out, "(m_rec *)(uintptr_t)r%d, ", i->a);
            }
            out_fmt(out, "m_kinds[%lld], &m_msgs[%lld], tp, tn, %u); }\n", (long long)i->k, (long long)i->k, nd);
            npend = 0;
            continue;
        }
        if (i->op == MIR_callg || i->op == MIR_callf) // a boundary: a stop below comes back here with its kind
        {
            out_str(out, "    { jmp_buf jb; jmp_buf *outer = m_jb; m_jb = &jb;\n");
            if (i->op == MIR_callf)
            {
                out_fmt(out, "      m_rec *keep = m_keep; m_keep = (m_rec *)(uintptr_t)r%d;\n", i->b);
            }
            else if (plan.forks) // (what stops below is this boundary's, not a fork's around it)
            {
                out_str(out, "      m_rec *keep = m_keep; m_keep = 0;\n");
            }
            out_fmt(out, "      if (!setjmp(jb)) r%d = f%u(", i->d, (unsigned)i->k);
            for (uint32_t n = 0; n < npend; n++)
            {
                out_fmt(out, "%sr%d", n ? ", " : "", pend[n]->a);
            }
            out_fmt(out,
                    ");\n      else { r%d = 0; *(int64_t *)(uintptr_t)r%d = (int64_t)m_panic; }\n"
                    "      m_jb = outer;%s }\n",
                    i->d, i->a, i->op == MIR_callf || plan.forks ? " m_keep = keep;" : "");
            npend = 0;
            continue;
        }
        if (i->op == MIR_call)
        {
            // A tail call: the result goes straight to r0 and the function ends. Modal's loops
            // are recursion, so it must not grow the stack (M_TAIL is musttail). Only with the
            // same prototype, and no argument that may point into this function's frame (the
            // lowering says so: b is 1 on the call).
            uint32_t j = 0;
            int tail = call_is_tail(f, is_target, pc, by_pointer, &j);
            const char *callee = (uint32_t)i->k == self ? callee_self : NULL;
            char nm[24];
            if (!callee)
            {
                fmt_text(nm, sizeof(nm), "f%u", (unsigned)i->k);
                callee = nm;
            }
            if (tail)
            {
                out_fmt(out, "    M_TAIL %s(", callee);
            }
            else
            {
                out_fmt(out, "    r%d = %s(", i->d, callee);
            }
            for (uint32_t n = 0; n < npend; n++)
            {
                out_fmt(out, "%sr%d", n ? ", " : "", pend[n]->a);
            }
            out_fmt(out, ");\n");
            npend = 0;
            if (tail)
            {
                pc = j < f->len ? j : j - 1; // (what follows is only the end)
                if (close_at != UINT32_MAX && close_at <= pc)
                {
                    out_str(out, "    }\n");
                    close_at = UINT32_MAX;
                }
            }
            continue;
        }
        if (fpn && frame_emit(out, f, fpn, pc))
        {
            continue;
        }
        char a[96] = "0", b[96] = "0", k[40] = "0";
        if (info->role[1] == MIR_ROLE_R)
        {
            fmt_text(a, sizeof(a), "r%d", i->a);
        }
        if (info->role[2] == MIR_ROLE_R)
        {
            fmt_text(b, sizeof(b), "r%d", i->b);
        }
        if (fpn) // an address that is a known place in an array names the array
        {
            int st, mem = access_width(i->op, &st) || i->op == MIR_zero || i->op == MIR_copy;
            if (mem && info->role[1] == MIR_ROLE_R)
            {
                frame_place(fpn, i->a, a, sizeof(a)) ? 0 : fmt_text(a, sizeof(a), "r%d", i->a);
            }
            if (i->op == MIR_copy)
            {
                frame_place(fpn, i->b, b, sizeof(b)) ? 0 : fmt_text(b, sizeof(b), "r%d", i->b);
            }
        }
        if (info->role[3] == MIR_ROLE_I || info->role[3] == MIR_ROLE_Q)
        {
            fmt_text(k, sizeof(k), "(int64_t)0x%llxULL", (unsigned long long)i->k);
        }
        if (info->kind == MIR_KIND_VAL)
        {
            out_fmt(out, "    r%d = mir_op_%s(%s, %s, %s);\n", i->d, info->name, a, b, k);
        }
        else if (info->kind == MIR_KIND_EFF)
        {
            out_fmt(out, "    mir_op_%s(%s, %s, %s);\n", info->name, a, b, k);
        }
        else if (pc == close_at)
        {
            out_fmt(out, "        goto L%lld;\n    }\n", (long long)i->k);
            close_at = UINT32_MAX;
        }
        else
        {
            uint32_t arm_end = UINT32_MAX;
            if (close_at == UINT32_MAX && npend == 0 && i->op == MIR_br_ifz && (uint32_t)i->k > pc)
            {
                for (uint32_t q = pc + 1; q < (uint32_t)i->k && !is_target[q]; q++)
                {
                    if (f->code[q].op == MIR_jump && is_target[q + 1] && (uint32_t)i->k == q + 1)
                    {
                        arm_end = q;
                        break;
                    }
                }
            }
            if (arm_end != UINT32_MAX)
            {
                out_fmt(out, "    if (!mir_op_%s(%s, %s, 0)) {\n", info->name, a, b);
                close_at = arm_end;
            }
            else
            {
                out_fmt(out, "    if (mir_op_%s(%s, %s, 0)) goto L%lld;\n", info->name, a, b,
                        (long long)i->k);
            }
        }
    }
    out_fmt(out, "    return r0;\n}\n");
    frame_plan_free(fpn);
    free(is_target);
}

void mir_emit_c(FILE *file, const MirFunc *f, const char *name)
{
    Out out = {0};
    emit_fn(&out, f, name, "", UINT32_MAX, "", 1, (FnPlan){0, 0, 0});
    out_done(file, &out);
}

// What a program needs around its functions: the output (buffered, as v2's runtime does it,
// flushed before a stop), and the stop.
static const char runtime_text[] =
    "#if defined(__has_attribute)\n#if __has_attribute(musttail)\n"
    "#define M_TAIL __attribute__((musttail)) return\n#endif\n#endif\n"
    "#ifndef M_TAIL\n#define M_TAIL return\n#endif\n"
    "#include <stdint.h>\n#include <stdlib.h>\n#include <string.h>\n#include <unistd.h>\n\n"
    "static uint8_t mrt_buf[4096];\nstatic size_t mrt_len;\n"
    "static void mrt_out(int fd, const uint8_t *p, size_t n)\n{\n"
    "    while (n) { ssize_t k = write(fd, p, n); if (k <= 0) return; p += k; n -= (size_t)k; "
    "}\n}\n"
    "static void mrt_flush(void) { mrt_out(1, mrt_buf, mrt_len); mrt_len = 0; }\n"
    "static void m_write_str(const uint8_t *p, uint64_t n)\n{\n"
    "    if (!n) return;\n"
    "    if (n > sizeof(mrt_buf) - mrt_len)\n    {\n        mrt_flush();\n"
    "        if (n > sizeof(mrt_buf)) { mrt_out(1, p, n); return; }\n    }\n"
    "    memcpy(mrt_buf + mrt_len, p, n);\n    mrt_len += n;\n}\n"
    "static void m_write_ch(uint8_t c) { m_write_str(&c, 1); }\n"
    "static void m_write_uint(uint64_t n)\n{\n    uint8_t b[24];\n    int i = 24;\n"
    "    do { b[--i] = (uint8_t)('0' + n % 10); n /= 10; } while (n);\n"
    "    m_write_str(b + i, (uint64_t)(24 - i));\n}\n"
    "static void m_write_int(int64_t n)\n{\n"
    "    if (n < 0) { m_write_ch('-'); m_write_uint(0 - (uint64_t)n); }\n"
    "    else m_write_uint((uint64_t)n);\n}\n"
    "static void m_write_bool(int b) { b ? m_write_str((const uint8_t *)\"true\", 4) : "
    "m_write_str((const uint8_t *)\"false\", 5); }\n"
    "typedef void (*m_sink)(int64_t, uint8_t);\n"
    "static void m_sink_str(int64_t o, m_sink p, const uint8_t *s, uint64_t n)\n{\n"
    "    for (uint64_t i = 0; i < n; i++) p(o, s[i]);\n}\n"
    "static void m_sink_uint(int64_t o, m_sink p, uint64_t n)\n{\n    uint8_t b[24];\n"
    "    int i = 24;\n    do { b[--i] = (uint8_t)('0' + n % 10); n /= 10; } while (n);\n"
    "    while (i < 24) p(o, b[i++]);\n}\n"
    "static void m_sink_int(int64_t o, m_sink p, int64_t n)\n{\n"
    "    if (n < 0) { p(o, '-'); m_sink_uint(o, p, 0 - (uint64_t)n); }\n"
    "    else m_sink_uint(o, p, (uint64_t)n);\n}\n"
    "static void m_sink_bool(int64_t o, m_sink p, int b)\n{\n"
    "    if (b) m_sink_str(o, p, (const uint8_t *)\"true\", 4);\n"
    "    else m_sink_str(o, p, (const uint8_t *)\"false\", 5);\n}\n"
    "";

// A stop ends the program with its message, unless a call that is a boundary (`n, e := f()`) is
// open: then the stop comes back to it, as the kind of the stop (m_panic).
// std.sys.call: a Linux system call, made here (no C library function is called for it).
static const char sys_text[] =
    "#if defined(__linux__) && defined(__x86_64__)\n"
    "__attribute__((unused)) static int64_t m_sys(uint64_t n, uint64_t a, uint64_t b, uint64_t c,\n"
    "                                            uint64_t d, uint64_t e, uint64_t f)\n{\n"
    "    register uint64_t r10 __asm__(\"r10\") = d, r8 __asm__(\"r8\") = e, r9 __asm__(\"r9\") = f;\n"
    "    uint64_t r;\n"
    "    __asm__ volatile(\"syscall\" : \"=a\"(r) : \"a\"(n), \"D\"(a), \"S\"(b), \"d\"(c), \"r\"(r10), "
    "\"r\"(r8), \"r\"(r9)\n"
    "                     : \"rcx\", \"r11\", \"memory\");\n"
    "    return (int64_t)r;\n}\n"
    "#elif defined(__linux__) && defined(__aarch64__)\n"
    "__attribute__((unused)) static int64_t m_sys(uint64_t n, uint64_t a, uint64_t b, uint64_t c,\n"
    "                                            uint64_t d, uint64_t e, uint64_t f)\n{\n"
    "    register uint64_t x8 __asm__(\"x8\") = n, x0 __asm__(\"x0\") = a, x1 __asm__(\"x1\") = b, "
    "x2 __asm__(\"x2\") = c;\n"
    "    register uint64_t x3 __asm__(\"x3\") = d, x4 __asm__(\"x4\") = e, x5 __asm__(\"x5\") = f;\n"
    "    __asm__ volatile(\"svc #0\" : \"+r\"(x0) : \"r\"(x8), \"r\"(x1), \"r\"(x2), \"r\"(x3), \"r\"(x4), "
    "\"r\"(x5) : \"memory\");\n"
    "    return (int64_t)x0;\n}\n"
    "#else\n"
    "#define m_sys(...) m_sys_is_a_linux_system_call_and_this_is_not_linux\n"
    "#endif\n";

static const char trap_text[] =
    "static void m_trap(uint64_t k, const char *m) __attribute__((noreturn));\n"
    "static void m_trap(uint64_t k, const char *m)\n{\n    (void)k;\n    mrt_flush();\n"
    "    mrt_out(2, (const uint8_t *)m, strlen(m));\n    exit(1);\n}\n"
    "__attribute__((unused, noreturn)) static void m_trap_str(uint64_t k, const char *const *m,\n"
    "                                                         const uint8_t *const *p, const uint64_t *n, int nd)\n{\n"
    "    (void)k;\n    mrt_flush();\n"
    "    for (int i = 0; i <= nd; i++)\n    {\n"
    "        mrt_out(2, (const uint8_t *)m[i], strlen(m[i]));\n"
    "        if (i < nd) mrt_out(2, p[i], n[i]);\n    }\n    exit(1);\n}\n\n";
static const char trap_guard_text[] =
    "#include <setjmp.h>\n"
    "static jmp_buf *m_jb;\nstatic uint64_t m_panic;\n"
    "static void m_trap(uint64_t k, const char *m) __attribute__((noreturn));\n"
    "static void m_trap(uint64_t k, const char *m)\n{\n"
    "    if (m_jb) { m_panic = k; longjmp(*m_jb, 1); }\n    mrt_flush();\n"
    "    mrt_out(2, (const uint8_t *)m, strlen(m));\n    exit(1);\n}\n"
    "__attribute__((unused, noreturn)) static void m_trap_str(uint64_t k, const char *const *m,\n"
    "                                                         const uint8_t *const *p, const uint64_t *n, int nd)\n{\n"
    "    if (m_jb) { m_panic = k; longjmp(*m_jb, 1); }\n"
    "    mrt_flush();\n"
    "    for (int i = 0; i <= nd; i++)\n    {\n"
    "        mrt_out(2, (const uint8_t *)m[i], strlen(m[i]));\n"
    "        if (i < nd) mrt_out(2, p[i], n[i]);\n    }\n    exit(1);\n}\n\n";
// The same, in a program with a fork whose branches may stop: the stop that comes back to a branch is
// kept, with its text (up to the room its record has), and raised once every branch has run.
static const char trap_fork_text[] =
    "#include <setjmp.h>\n"
    "typedef struct { uint64_t kind, room, len; uint8_t text[]; } m_rec;\n"
    "static jmp_buf *m_jb;\nstatic uint64_t m_panic;\nstatic m_rec *m_keep;\n"
    "static void m_hold_text(m_rec *r, const uint8_t *p, uint64_t n)\n{\n"
    "    if (n > r->room - r->len) n = r->room - r->len;\n"
    "    if (n) memcpy(r->text + r->len, p, n);\n    r->len += n;\n}\n"
    "static void m_hold(m_rec *r, uint64_t k, const char *const *m, const uint8_t *const *p,\n"
    "                   const uint64_t *n, int nd)\n{\n"
    "    if (!r || r->kind) return;\n    r->kind = k;\n"
    "    for (int i = 0; i <= nd; i++)\n    {\n"
    "        m_hold_text(r, (const uint8_t *)m[i], strlen(m[i]));\n"
    "        if (i < nd) m_hold_text(r, p[i], n[i]);\n    }\n}\n"
    "__attribute__((unused, noreturn)) static void m_raise(const m_rec *r)\n{\n"
    "    if (m_jb)\n    {\n"
    "        if (m_keep && !m_keep->kind) { m_keep->kind = r->kind; m_hold_text(m_keep, r->text, r->len); }\n"
    "        m_panic = r->kind;\n        longjmp(*m_jb, 1);\n    }\n"
    "    mrt_flush();\n    mrt_out(2, r->text, r->len);\n    exit(1);\n}\n"
    "__attribute__((unused, noreturn)) static void m_trap_str(uint64_t k, const char *const *m,\n"
    "                                                         const uint8_t *const *p, const uint64_t *n, int nd)\n{\n"
    "    if (m_jb) { m_hold(m_keep, k, m, p, n, nd); m_panic = k; longjmp(*m_jb, 1); }\n"
    "    mrt_flush();\n"
    "    for (int i = 0; i <= nd; i++)\n    {\n"
    "        mrt_out(2, (const uint8_t *)m[i], strlen(m[i]));\n"
    "        if (i < nd) mrt_out(2, p[i], n[i]);\n    }\n    exit(1);\n}\n"
    "static void m_trap(uint64_t k, const char *m) __attribute__((noreturn));\n"
    "static void m_trap(uint64_t k, const char *m) { m_trap_str(k, &m, 0, 0, 0); }\n\n";
// The guard of a recursion that grows the stack (as v2's: the end of the stack is found at the
// first check; a frame needs its size and a margin).
static const char stack_text[] =
    "#include <sys/resource.h>\n"
    "extern char **environ;\n"
    // the program's functions in a section of their own, where the linker names its ends: a code
    // position outside it (the runtime's) is not a function of the program
    "#if defined(__linux__) && defined(__GNUC__) && !defined(__TINYC__)\n"
    "#define M_FN __attribute__((section(\"m_fn\")))\n"
    "#define M_FN_ENDS 1\n"
    "extern char __start_m_fn[], __stop_m_fn[];\n"
    "#else\n"
    "#define M_FN\n"
    "#endif\n"
    // The entry and the init (called once, from main): clang takes the whole program in when they
    // are inlined into main (and then main is the function of the table), gcc runs them faster out of line.
    "#ifdef __clang__\n"
    "#define M_ENTRY static inline __attribute__((always_inline))\n"
    "#define M_MAIN M_FN\n"
    "#else\n"
    "#define M_ENTRY static M_FN\n"
    "#define M_MAIN\n"
    "#endif\n"
    "static uintptr_t m_stack_end = UINTPTR_MAX;\n"
    "static void m_stack_find(uintptr_t at)\n{\n"
    "    if (m_stack_end == UINTPTR_MAX)\n    {\n"
    "        struct rlimit r; uintptr_t top = at, size = (uintptr_t)1 << 30;\n"
    "        if (getrlimit(RLIMIT_STACK, &r) == 0 && r.rlim_cur < size) size = "
    "(uintptr_t)r.rlim_cur;\n"
    "        for (char **p = environ; p && *p; p++) if ((uintptr_t)*p > top) top = (uintptr_t)*p;\n"
    "        m_stack_end = top - size + 65536 + 131072u;\n    }\n}\n"
    "__attribute__((cold, noinline)) static void m_stack_low(uintptr_t at, uint64_t k)\n{\n"
    "    m_stack_find(at);\n"
    "    if (at < m_stack_end) m_trap(m_kinds[k], m_msgs[k]);\n}\n"
    // The stack pointer is read from its register, as v2 does: __builtin_frame_address would make
    // every checked function set up a frame pointer (fib(38): 10% slower).
    "#if defined(__GNUC__) && defined(__x86_64__)\n"
    "#define M_SP register uintptr_t sp __asm__(\"rsp\");\n"
    "#elif defined(__GNUC__) && defined(__aarch64__)\n"
    "#define M_SP register uintptr_t sp __asm__(\"sp\");\n"
    "#else\n"
    "#define M_SP volatile char m_here; uintptr_t sp = (uintptr_t)&m_here;\n"
    "#endif\n"
    // a frame of some size in a function with no check: its entry touches the stack where the
    // frame would end, so the end of the stack is met in this function, not in what it calls
    "#define M_PROBE(n) do { M_SP (void)*(volatile char *)(sp - (n)); } while (0)\n"
    "#define M_STACK(need, k) do { M_SP \\\n"
    "    if (__builtin_expect(sp - (need) < m_stack_end, 0)) m_stack_low(sp - (need), (k)); } "
    "while (0)\n";

// The handler of the guard (see emit_stack_handler): what m_stack_low writes, with the place of the
// function the fault was in; nothing that was left on the stack is read.
static const char stack_handler_text[] =
    "};\n"
    "#define M_NFNS (sizeof(m_fns) / sizeof(m_fns[0]))\n"
    "#if defined(__linux__) && defined(__x86_64__)\n"
    "#define M_CTX(uc, pc) ((pc) = (uintptr_t)(uc)->uc_mcontext.gregs[16])\n"
    "#elif defined(__linux__) && defined(__aarch64__)\n"
    "#define M_CTX(uc, pc) ((pc) = (uintptr_t)(uc)->uc_mcontext.pc)\n"
    "#elif defined(__APPLE__) && defined(__x86_64__)\n"
    "#define M_CTX(uc, pc) ((pc) = (uintptr_t)(uc)->uc_mcontext->__ss.__rip)\n"
    "#elif defined(__APPLE__) && defined(__aarch64__)\n"
    "#define M_CTX(uc, pc) ((pc) = (uintptr_t)(uc)->uc_mcontext->__ss.__pc)\n"
    "#else\n"
    "#define M_CTX(uc, pc) ((pc) = 0)\n"
    "#endif\n"
    "static long m_fn_at(uintptr_t pc, uintptr_t lo, uintptr_t hi) {\n"
    "    long best = -1;\n"
    "    if (pc < lo || pc >= hi) return -1;\n"
    "    for (size_t i = 0; i < M_NFNS; i++) if (m_fns[i].at <= pc && (best < 0 || m_fns[i].at > m_fns[best].at)) best = (long)i;\n"
    "    return best;\n"
    "}\n"
    "#ifdef __GNUC__\n__attribute__((no_sanitize_address)) /* it runs on the end of the stack */\n#endif\n"
    "static void m_stack_fault(int sig, siginfo_t *si, void *uc) {\n"
    "    uintptr_t a = (uintptr_t)si->si_addr, pc;\n"
    "    uintptr_t end = m_stack_end - 65536 - 131072u; /* the end of the stack, as m_stack_find has it */\n"
    "    if (!(a < m_stack_end && a + ((uintptr_t)64 << 20) > end)) { signal(sig, SIG_DFL); return; }\n"
    "    M_CTX((ucontext_t *)uc, pc);\n"
    "#ifdef M_FN_ENDS\n"
    "    uintptr_t lo = (uintptr_t)__start_m_fn, hi = (uintptr_t)__stop_m_fn;\n"
    "#else\n"
    "    uintptr_t lo = UINTPTR_MAX, hi = 0;\n"
    "    for (size_t i = 0; i < M_NFNS; i++) { lo = m_fns[i].at < lo ? m_fns[i].at : lo; hi = m_fns[i].at > hi ? m_fns[i].at : hi; }\n"
    "    hi += 65536;\n"
    "#endif\n"
    "    long f = m_fn_at(pc, lo, hi);\n"
    "    m_trap(7, f < 0 ? \"the stack is full\\n\" : m_fns[f].text);\n"
    "}\n"
    "#ifdef __GNUC__\n"
    "__attribute__((constructor)) static void m_stack_guard(void) {\n"
    "    static char alt[16384];\n" // (a signal for the end of a stack runs on its own)
    "    char here; stack_t ss = {.ss_sp = alt, .ss_size = sizeof(alt)};\n"
    "    m_stack_find((uintptr_t)&here); /* the stack's end, found while it is near its top */\n"
    "    if (sigaltstack(&ss, NULL) != 0) return;\n"
    "    struct sigaction sa = {0};\n"
    "    sa.sa_sigaction = m_stack_fault; sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;\n"
    "    sigemptyset(&sa.sa_mask);\n"
    "    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGBUS, &sa, NULL);\n"
    "}\n"
    "#endif\n";

static void emit_escaped(Out *out, const char *s)
{
    for (; *s; s++)
    {
        unsigned char c = (unsigned char)*s;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == ' ' || c == ':' || c == '.' || c == '/' || c == '(' || c == ')' || c == '_' ||
            c == '-' || c == '\'' || c == ',')
        {
            out_ch(out, (char)c);
        }
        else
        {
            out_fmt(out, "\\%03o", c);
        }
    }
}

// Message k as a C string (mir_msg_text says how it is written).
static void emit_message(Out *out, const MirProgram *p, uint32_t k)
{
    const MirMsg *m = &p->msgs[k];
    uint32_t line, col;
    out_ch(out, '"');
    if (m->file != MIR_NO_PLACE)
    {
        emit_escaped(out, p->where(m->file, m->at, &line, &col));
        out_fmt(out, ":%u:%u: ", line, col);
    }
    emit_escaped(out, m->what);
    out_str(out, m->file != MIR_NO_PLACE ? "\\012\"" : "\"");
}

// ---- which functions grow the stack: those with a call that is not a tail call into their own
// cycle of the call graph (Tarjan's components).
//
// The code of the functions is read once for this, by the jobs that make a digest of each; what is
// asked of the call graph then reads only the digests, a few bytes for each function and call.
typedef struct
{
    uint32_t to;
    uint8_t tail; // it is a tail call
} Call;

typedef struct
{
    const Call *calls; // in the order of the code
    uint32_t stack; // 1 + the message it stops with when the stack is full (0: it has no check)
    uint32_t ncalls, len, nframe;
    uint32_t jumpbufs; // calls that are a boundary
    uint8_t recursive; // it calls itself
    uint8_t forks;     // it has a fork with a branch that may stop
    uint8_t sinks;     // it writes through a put method
} Digest;

typedef struct
{
    uint32_t from, to;
    uint8_t tail, cycle; // a tail call; inside a cycle of the call graph
} CallEdge;

// The cycles of the call graph (its strongly connected components), found with a stack of its own: a
// chain of calls is as deep as the program makes it. `order` is the functions with every component
// together and after the ones it calls: what a function takes from its callees is known in one walk.
typedef struct
{
    uint32_t *comp, *order;
} Cycles;

static Cycles call_cycles(const Digest *d, uint32_t nfuncs)
{
    uint32_t n = nfuncs ? nfuncs : 1, next = 0, nstack = 0, ncomp = 0, norder = 0;
    Cycles r = {malloc(n * 4), malloc(n * 4)};
    uint32_t *index = calloc(n, 4), *low = malloc(n * 4), *stack = malloc(n * 4);
    uint32_t *path = malloc(n * 4), *at = calloc(n, 4); // the functions being visited, the call each is at
    for (uint32_t root = 0; root < nfuncs; root++)
    {
        uint32_t depth = 0;
        if (!index[root])
        {
            path[depth++] = root;
            index[root] = low[root] = ++next;
            stack[nstack++] = root;
        }
        while (depth)
        {
            uint32_t v = path[depth - 1];
            if (at[v] < d[v].ncalls)
            {
                uint32_t t = d[v].calls[at[v]++].to;
                if (!index[t])
                {
                    path[depth++] = t;
                    index[t] = low[t] = ++next;
                    stack[nstack++] = t;
                }
                else if (index[t] < low[v]) // (one whose component is closed has UINT32_MAX)
                {
                    low[v] = index[t];
                }
                continue;
            }
            depth--;
            if (depth && low[v] < low[path[depth - 1]])
            {
                low[path[depth - 1]] = low[v];
            }
            if (low[v] == index[v])
            {
                uint32_t t;
                do
                {
                    t = stack[--nstack];
                    index[t] = UINT32_MAX;
                    r.comp[t] = ncomp;
                    r.order[norder++] = t;
                } while (t != v);
                low[v] = UINT32_MAX;
                ncomp++;
            }
        }
    }
    free(index);
    free(low);
    free(stack);
    free(path);
    free(at);
    return r;
}

static uint8_t *stack_growers(const Digest *d, uint32_t nfuncs, const Cycles *cy, CallEdge **edges, uint32_t *nedges)
{
    uint32_t ne = 0;
    uint8_t *grows = calloc(nfuncs ? nfuncs : 1, 1);
    for (uint32_t v = 0; v < nfuncs; v++)
    {
        ne += d[v].ncalls;
    }
    *edges = malloc((ne + 1) * sizeof(CallEdge));
    *nedges = ne;
    CallEdge *e = *edges;
    for (uint32_t v = 0; v < nfuncs; v++)
    {
        for (uint32_t c = 0; c < d[v].ncalls; c++)
        {
            const Call *k = &d[v].calls[c];
            uint8_t cycle = cy->comp[v] == cy->comp[k->to];
            grows[v] |= !k->tail && cycle;
            *e++ = (CallEdge){v, k->to, k->tail, cycle};
        }
    }
    return grows;
}

// ---- which of those drop the check (PERF-13, as v2's C: backend/c/emit.c stack_guards). The end of
// the stack is a guard page then; a handler on its own stack (sigaltstack) names the function by the
// code position of the fault. A function that grows the stack needs no check when what it uses
// until the next check (its frame, and the callees that do not check) fits in STACK_HW_MAX. What
// the C compiler makes of a frame is not known here: `own` is an estimate from above (the text's
// instructions, the frame's bytes twice, a jump buffer for each boundary); an overestimate only
// keeps a check.
#define STACK_HW_MAX (256u << 10)   // a function needing no more than this until the next check has none
#define STACK_NEED_CAP (3u << 20)   // (a wrong estimate never takes all of the stack)
#define STACK_PROBE_MIN 256u        // from this frame, a function with no check probes the stack
#define STACK_PROBE_MAX 32768u      // (never further down than a kernel lets a read go)

typedef struct
{
    uint8_t *check; // per function: it writes the check (a call cycle, and what it needs is large)
    uint32_t *probe;
    int hardware;   // some function has none: the guard and the handler are written
} StackPlan;

static StackPlan stack_plan_of(const MirProgram *p, const Digest *d, const uint8_t *grows, const Cycles *cy)
{
    uint32_t n = p->nfuncs ? p->nfuncs : 1;
    StackPlan sp = {calloc(n, 1), calloc(n, sizeof(uint32_t)), 0};
    uint64_t *own = calloc(n, sizeof(uint64_t)), *need = calloc(n, sizeof(uint64_t));
    for (uint32_t v = 0; v < p->nfuncs; v++)
    {
        own[v] = 512 + 8 * (uint64_t)d[v].len + 2 * (uint64_t)d[v].nframe + 512 * (uint64_t)d[v].jumpbufs;
        need[v] = own[v];
    }
    // callees first; the functions of a cycle are walked until none needs more (a loop of tail calls
    // shares the largest among them)
    for (uint32_t from = 0, to; from < p->nfuncs; from = to)
    {
        uint32_t comp = cy->comp[cy->order[from]];
        for (to = from + 1; to < p->nfuncs && cy->comp[cy->order[to]] == comp; to++)
        {
        }
        for (int changed = 1; changed;)
        {
            changed = 0;
            for (uint32_t i = from; i < to; i++)
            {
                uint32_t v = cy->order[i];
                for (uint32_t k = 0; k < d[v].ncalls; k++)
                {
                    const Call *c = &d[v].calls[k];
                    uint64_t below = grows[c->to] ? own[c->to] : need[c->to];
                    uint64_t w = c->tail ? below : own[v] + below;
                    w = w > STACK_NEED_CAP ? STACK_NEED_CAP : w;
                    changed |= w > need[v] && to - from > 1;
                    need[v] = w > need[v] ? w : need[v];
                }
            }
        }
    }
    for (uint32_t v = 0; v < p->nfuncs; v++)
    {
        // (one that writes through a put method keeps it: the stack may end in what gives it the
        // bytes, m_sink_*, that has no name to say)
        int drop = grows[v] && need[v] <= STACK_HW_MAX && !d[v].sinks;
        sp.check[v] = grows[v] && !drop;
        sp.hardware |= drop;
    }
    for (uint32_t v = 0; v < p->nfuncs && sp.hardware; v++)
    {
        uint32_t fr = d[v].nframe;
        sp.probe[v] = !sp.check[v] && fr >= STACK_PROBE_MIN ? (fr < STACK_PROBE_MAX ? fr : STACK_PROBE_MAX) : 0;
    }
    free(own);
    free(need);
    return sp;
}

// The naming rule of panic.stack, the same in every backend (docs/issues.md PERF-13): the message
// names the function that checks the stack in the plan of the machine-code backend (the callee of
// a call that is not a tail call inside a cycle of the call graph), not the leaf the stack ended in.
// A function that does not check takes the name of the first one (in index order) that reaches it
// through calls that do not check; if none does, its own. (`edges` are grouped by caller.)
static uint32_t *stack_owners(const MirProgram *p, const CallEdge *edges, uint32_t nedges)
{
    uint32_t n = p->nfuncs ? p->nfuncs : 1;
    uint32_t *owner = malloc(n * sizeof(uint32_t)), *queue = malloc(n * sizeof(uint32_t));
    uint32_t *first = calloc(n + 2, sizeof(uint32_t));
    uint8_t *check = calloc(n, 1), *seen = calloc(n, 1);
    for (uint32_t e = 0; e < nedges; e++)
    {
        first[edges[e].from + 1]++;
        check[edges[e].to] |= !edges[e].tail && edges[e].cycle;
    }
    for (uint32_t v = 0; v < n; v++)
    {
        first[v + 1] += first[v];
        owner[v] = v;
    }
    for (uint32_t g = 0; g < p->nfuncs; g++)
    {
        if (!check[g])
        {
            continue;
        }
        uint32_t head = 0, tail = 0;
        seen[g] = 1;
        queue[tail++] = g;
        while (head < tail)
        {
            uint32_t f = queue[head++];
            for (uint32_t e = first[f]; e < first[f + 1]; e++)
            {
                uint32_t to = edges[e].to;
                if (!seen[to] && !check[to])
                {
                    seen[to] = 1;
                    owner[to] = g;
                    queue[tail++] = to;
                }
            }
        }
    }
    free(queue);
    free(first);
    free(check);
    free(seen);
    return owner;
}

// The functions' addresses and what each says when the stack ends in it, then the handler: a
// signal on the end of the stack, on its own stack, finds the function by the code position (the
// nearest address below it, in the section m_fn that holds the program's functions) and stops the
// program as m_stack_low does. A position outside them (the runtime's) has no name.
static void emit_stack_handler(Out *out, const MirProgram *p, uint32_t main_text)
{
    out_str(out, "\n#include <signal.h>\n#include <ucontext.h>\n"
                 "int main(void);\n"
                 "static const struct { uintptr_t at; const char *text; } m_fns[] = {\n");
    if (main_text) // the entry and the init, inlined into main: its code position names them
    {
        out_str(out, "#ifdef __clang__\n    {(uintptr_t)&main, ");
        emit_message(out, p, main_text - 1);
        out_str(out, "},\n#endif\n");
    }
}

// The line of function v in that table.
static void handler_line(Out *out, const MirProgram *p, uint32_t v, uint32_t text, int twin, int fold_main)
{
    if (!text)
    {
        return;
    }
    int folded = fold_main && (v == p->entry || v == p->init);
    out_str(out, folded ? "#ifndef __clang__\n" : "");
    out_fmt(out, "    {(uintptr_t)&f%u, ", v);
    emit_message(out, p, text - 1);
    out_str(out, "},\n");
    if (twin)
    {
        out_fmt(out, "    {(uintptr_t)&m2_f%u, ", v);
        emit_message(out, p, text - 1);
        out_str(out, "},\n");
    }
    out_str(out, folded ? "#endif\n" : "");
}

// The names of the errors, when the program asks for one (err_name).
static void errors_text(Out *out, const MirProgram *p)
{
    if (!p->nerrors)
    {
        out_str(out, "#define m_error_name(n) 0\n");
        return;
    }
    out_str(out,
            "static const struct { uint64_t n; const uint8_t *s; uint64_t len; } m_errors[] = {\n");
    for (uint32_t i = 0; i < p->nerrors; i++)
    {
        const MirError *e = &p->errors[i];
        out_fmt(out, "    {%lluu, (const uint8_t *)\"", (unsigned long long)e->number);
        out_bytes(out, (const char *)e->name, e->len);
        out_fmt(out, "\", %u},\n", (uint32_t)e->len);
    }
    out_fmt(out,
            "};\nstatic int64_t m_error_name(uint64_t n)\n{\n    uint32_t a = 0, b = %u;\n"
            "    while (a < b)\n    {\n        uint32_t k = a + (b - a) / 2;\n"
            "        if (m_errors[k].n < n) a = k + 1; else b = k;\n    }\n"
            "    return (int64_t)(uintptr_t)&m_errors[m_errors[a].n == n ? a : %u].s;\n}\n",
            p->nerrors - 1, p->nerrors - 1);
}

#define TABLE_BLOCK 1024 // functions whose lines of a table are one job

typedef struct
{
    const MirProgram *p;
    Digest *d;
    uint8_t *sunk; // by function: it is a put method (each byte only ever goes from 0 to 1)
} DigestJobs;

typedef struct
{
    Call kept[64], *all;
    uint32_t n, cap;
} Calls;

static void call_add(Calls *l, uint32_t to, int tail)
{
    if (l->n == l->cap)
    {
        Call *more = malloc(2 * (size_t)l->cap * sizeof(Call));
        memcpy(more, l->all, l->cap * sizeof(Call));
        if (l->all != l->kept)
        {
            free(l->all);
        }
        l->all = more;
        l->cap *= 2;
    }
    l->all[l->n++] = (Call){to, (uint8_t)tail};
}

static void digest_job(void *ctx, uint32_t i, uint32_t worker)
{
    DigestJobs *j = ctx;
    (void)worker;
    const MirFunc *f = &j->p->funcs[i];
    Digest *d = &j->d[i];
    Calls calls;
    calls.all = calls.kept, calls.n = 0, calls.cap = 64;
    uint32_t npend = 0;
    *d = (Digest){.len = f->len, .nframe = f->nframe};
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *in = &f->code[pc];
        switch (in->op)
        {
        case MIR_arg:
            npend++;
            break;
        case MIR_sys:
        case MIR_trap_str:
            npend = 0;
            break;
        case MIR_stack:
            d->stack = d->stack ? d->stack : (uint32_t)in->k + 1;
            break;
        case MIR_sk_ch:
        case MIR_sk_uint:
        case MIR_sk_int:
        case MIR_sk_bool:
        case MIR_sk_str:
            d->sinks = 1;
            __atomic_store_n(&j->sunk[in->k], 1, __ATOMIC_RELAXED);
            call_add(&calls, (uint32_t)in->k, 0);
            break;
        case MIR_hold: // (a stop written in the branch itself)
        case MIR_raise:
            d->forks = 1;
            break;
        case MIR_hold_str:
            d->forks = 1;
            npend = 0;
            break;
        case MIR_call:
        case MIR_callg:
        case MIR_callf:
        {
            int tail = 0; // (as emit_fn decides it)
            uint32_t n = pc + 1;
            if (in->op == MIR_call && in->b == 1 && npend == f->nargs && n < f->len &&
                f->code[n].op == MIR_move && f->code[n].d == 0 && f->code[n].a == in->d)
            {
                n++;
                tail = n == f->len || (f->code[n].op == MIR_jump && (uint32_t)f->code[n].k == f->len);
            }
            npend = 0;
            call_add(&calls, (uint32_t)in->k, tail);
            d->jumpbufs += in->op != MIR_call;
            d->forks |= in->op == MIR_callf;
            d->recursive |= in->op == MIR_call && (uint32_t)in->k == i;
            break;
        }
        default:
            break;
        }
    }
    d->ncalls = calls.n;
    if (d->ncalls)
    {
        d->calls = memcpy(REGION_NEW(&regions[REGION_EMIT], Call, d->ncalls), calls.all,
                          d->ncalls * sizeof(Call));
    }
    if (calls.all != calls.kept)
    {
        free(calls.all);
    }
}

// The functions as jobs: each worker writes the ones it runs to its own text, and `piece` says where
// each function is. The file is the pieces in the order of the functions, whoever wrote them.
typedef struct
{
    uint32_t worker, len;
    size_t at;
} Piece;

typedef struct
{
    const MirProgram *p;
    const StackPlan *sp;
    const char *fn_attr;
    int fold_main;
    int forks; // a fork with a branch that may stop
    const Digest *d;
    const uint32_t *texts; // m_fns: 1 + the message of each function (0: it is not there)
    uint8_t *twin; // (one byte for each function: a line of it is shared only where two ranges meet)
    Piece *piece;
    struct
    {
        _Alignas(TEAR_LINE) Out out;
    } own[TEAR_MAX_WORKERS];
} EmitFns;

static void emit_fn_job(void *ctx, uint32_t i, uint32_t worker)
{
    EmitFns *c = ctx;
    const MirProgram *p = c->p;
    Out *out = &c->own[worker].out;
    size_t at = out->len;
    const MirFunc *f = &p->funcs[i];
    FnPlan plan = {c->sp->check[i], c->sp->probe[i], c->forks};
    char name[24], twin_name[28];
    fmt_text(name, sizeof(name), "f%u", i);
    fmt_text(twin_name, sizeof(twin_name), "m2_f%u", i);
    int recursive = c->d[i].recursive;
    // (a function the C compiler may inline; the entry and the init stay out of line)
    char storage[96];
    int inl = !(i == p->entry || i == p->init);
    // The entry and the init are called once, from main: inlined there (as a C compiler sees v2's
    // main), and main is the function of the table that names them. A function whose address is
    // in the table stays out of line, and a C compiler then does not see the whole program
    // (clang -O2 stops taking a pure recursion out of a loop: pure 2.9 -> 489 ms).
    int folded = c->fold_main && !inl;
    if (folded)
    {
        fmt_text(storage, sizeof(storage), "M_ENTRY ");
    }
    else if (recursive && inl)
    {
        // A recursion is entered at the same place again and again: its entry sits on a
        // 32-byte boundary, so how fast it runs does not depend on where the linker put it
        // (a 3-4% swing on perf_fib_loop at -O1, where gcc does not align functions).
        fmt_text(storage, sizeof(storage), "static inline __attribute__((aligned(32))) %s",
                 c->fn_attr);
    }
    else
    {
        fmt_text(storage, sizeof(storage), "%s%s", inl ? "static inline " : "static ", c->fn_attr);
    }
    c->twin[i] = (uint8_t)recursive;
    if (recursive)
    {
        out_fmt(out, "%suint64_t %s(", storage, twin_name);
        emit_params(out, f, 0);
        out_str(out, ";\n");
        emit_fn(out, f, name, storage, i, twin_name, 0, plan);
        out_ch(out, '\n');
        // (the twin is entered from f: one check serves both)
        FnPlan tplan = {plan.check && f->nframe > 4096, plan.probe, plan.forks};
        emit_fn(out, f, twin_name, storage, i, name, 0, tplan);
    }
    else
    {
        emit_fn(out, f, name, storage, UINT32_MAX, "", 0, plan);
    }
    out_ch(out, '\n');
    c->piece[i] = (Piece){worker, (uint32_t)(out->len - at), at};
}

// The tables with a line for each function: a job writes the lines of a block of them.
static void prototypes_job(void *ctx, uint32_t b, uint32_t worker)
{
    EmitFns *c = ctx;
    Out *out = &c->own[worker].out;
    size_t at = out->len;
    for (uint32_t i = b * TABLE_BLOCK; i < c->p->nfuncs && i < (b + 1) * TABLE_BLOCK; i++)
    {
        out_fmt(out, "static uint64_t f%u(", i);
        emit_params(out, &c->p->funcs[i], 0);
        out_str(out, ";\n");
    }
    c->piece[b] = (Piece){worker, (uint32_t)(out->len - at), at};
}

static void messages_job(void *ctx, uint32_t b, uint32_t worker)
{
    EmitFns *c = ctx;
    Out *out = &c->own[worker].out;
    size_t at = out->len;
    for (uint32_t i = b * TABLE_BLOCK; i < c->p->nmsgs && i < (b + 1) * TABLE_BLOCK; i++)
    {
        emit_message(out, c->p, i);
        out_str(out, ",");
    }
    c->piece[b] = (Piece){worker, (uint32_t)(out->len - at), at};
}

static void handler_job(void *ctx, uint32_t b, uint32_t worker)
{
    EmitFns *c = ctx;
    Out *out = &c->own[worker].out;
    size_t at = out->len;
    for (uint32_t i = b * TABLE_BLOCK; i < c->p->nfuncs && i < (b + 1) * TABLE_BLOCK; i++)
    {
        handler_line(out, c->p, i, c->texts[i], c->twin[i], c->fold_main);
    }
    c->piece[b] = (Piece){worker, (uint32_t)(out->len - at), at};
}

// Runs n jobs that write a piece each, and writes the pieces to the file in their order.
static void write_pieces(FILE *file, Tear *tear, EmitFns *c, uint32_t n, uint32_t grain, TearJob *job)
{
    tear_run(tear, n, grain, job, c);
    for (uint32_t i = 0; i < n;) // (pieces side by side in one text are written at once)
    {
        Piece k = c->piece[i];
        size_t len = k.len;
        for (i++; i < n && c->piece[i].worker == k.worker && c->piece[i].at == k.at + len; i++)
        {
            len += c->piece[i].len;
        }
        fwrite(c->own[k.worker].out.data + k.at, 1, len, file);
    }
    for (uint32_t i = 0; i < TEAR_MAX_WORKERS; i++)
    {
        c->own[i].out.len = 0; // (the memory is written again by the next round)
    }
}

static void out_flush(FILE *file, Out *out)
{
    fwrite(out->data, 1, out->len, file);
    out->len = 0;
}

void mir_emit_c_program(FILE *file, const MirProgram *p, Tear *tear)
{
    Out text = {0}, *out = &text;
    out_str(out, "// Generated by modal3 from MIR. Do not edit.\n");
    out_str(out, runtime_text);
    uint32_t nf = p->nfuncs ? p->nfuncs : 1;
    Digest *digest = calloc(nf, sizeof(Digest));
    uint8_t *sunk = calloc(nf, 1);
    tear_run(tear, p->nfuncs, 64, digest_job, &(DigestJobs){p, digest, sunk});
    ptime_mark("emit: digest");
    EmitFns *fns = aligned_alloc(TEAR_LINE, sizeof(EmitFns));
    *fns = (EmitFns){.p = p, .d = digest};
    fns->piece = malloc(((nf > p->nmsgs ? nf : p->nmsgs) + 1) * sizeof(Piece));
    int guarded = 0;
    for (uint32_t i = 0; i < p->nfuncs; i++)
    {
        guarded |= digest[i].jumpbufs != 0;
        fns->forks |= digest[i].forks;
    }
    out_str(out, sys_text);
    out_str(out, fns->forks ? trap_fork_text : guarded ? trap_guard_text : trap_text);
    out_fmt(out, "static uint8_t m_data[%u] = {", p->data_len ? p->data_len : 1);
    for (uint32_t i = 0; i < p->data_init; i++)
    {
        out_fmt(out, "%s%u,", i % 24 ? "" : "\n", p->data[i]);
    }
    out_str(out, "};\n");
    out_fmt(out, "static uint8_t m_bss[%u];\n", p->bss_len ? p->bss_len : 1);
    out_str(out, "static const char *const m_msgs[] = {");
    out_flush(file, out);
    write_pieces(file, tear, fns, (p->nmsgs + TABLE_BLOCK - 1) / TABLE_BLOCK, 1, messages_job);
    out_str(out, "0};\nstatic const uint8_t m_kinds[] = {");
    for (uint32_t i = 0; i < p->nmsgs; i++)
    {
        out_fmt(out, "%u,", p->kinds ? p->kinds[i] : 0);
    }
    out_str(out, "0};\n");
    out_str(out, stack_text);
    errors_text(out, p);
    out_flush(file, out);
    write_pieces(file, tear, fns, (p->nfuncs + TABLE_BLOCK - 1) / TABLE_BLOCK, 1, prototypes_job);
    out_ch(out, '\n');
    // the put methods the program's `out` is written through (m_put[k] is function k)
    {
        int any = 0;
        for (uint32_t i = 0; i < p->nfuncs; i++)
        {
            any |= digest[i].sinks;
        }
        for (uint32_t i = 0; i < p->nfuncs; i++) // (an adapter: bytes, not words)
        {
            if (sunk[i])
            {
                out_fmt(out, "static void m_put%u(int64_t o, uint8_t b) { f%u(o, b); }\n", i, i);
            }
        }
        out_str(out, "static const m_sink m_put[] = {");
        for (uint32_t i = 0; i < p->nfuncs; i++)
        {
            if (sunk[i])
            {
                out_fmt(out, "[%u] = m_put%u,", i, i);
            }
        }
        out_str(out, any ? "};\n" : "0};\n");
        free(sunk);
    }
    emit_ops(out, 0);
    emit_ops(out, 1);
    ptime_mark("emit: tables");
    CallEdge *edges;
    uint32_t nedges;
    Cycles cycles = call_cycles(digest, p->nfuncs);
    uint8_t *grows = stack_growers(digest, p->nfuncs, &cycles, &edges, &nedges);
    ptime_mark("emit: cycles");
    StackPlan sp = stack_plan_of(p, digest, grows, &cycles);
    ptime_mark("emit: stack plan");
    free(cycles.comp);
    free(cycles.order);
    uint32_t *owner = sp.hardware ? stack_owners(p, edges, nedges) : NULL;
    free(edges);
    const char *fn_attr = sp.hardware ? "M_FN " : "";
    // (not where a stop comes back to the function, or its frame is taken late: those cannot be inlined)
    int fold_main = 1;
    for (uint32_t i = 0; i < p->nfuncs; i++)
    {
        if (i != p->entry && i != p->init)
        {
            continue;
        }
        fold_main &= p->funcs[i].nframe <= 4096;
        fold_main &= !digest[i].jumpbufs && !digest[i].recursive;
    }
    fold_main &= sp.hardware != 0;
    uint8_t *twin = calloc(p->nfuncs ? p->nfuncs : 1, 1);
    fns->sp = &sp;
    fns->fn_attr = fn_attr;
    fns->fold_main = fold_main;
    fns->twin = twin;
    out_flush(file, out);
    ptime_mark("emit: graph");
    write_pieces(file, tear, fns, p->nfuncs, 16, emit_fn_job);
    ptime_mark("emit: functions");
    if (sp.hardware)
    {
        uint32_t *texts = calloc(p->nfuncs ? p->nfuncs : 1, sizeof(uint32_t));
        for (uint32_t i = 0; i < p->nfuncs; i++)
        {
            texts[i] = digest[owner[i]].stack;
        }
        uint32_t main_text = fold_main ? digest[owner[p->entry]].stack : 0;
        emit_stack_handler(out, p, main_text);
        out_flush(file, out);
        fns->texts = texts;
        write_pieces(file, tear, fns, (p->nfuncs + TABLE_BLOCK - 1) / TABLE_BLOCK, 1, handler_job);
        out_str(out, stack_handler_text);
        free(texts);
    }
    for (uint32_t i = 0; i < TEAR_MAX_WORKERS; i++)
    {
        out_free(&fns->own[i].out);
    }
    free(fns->piece);
    free(fns);
    free(digest);
    free(twin);
    free(owner);
    free(grows);
    free(sp.check);
    free(sp.probe);
    out_str(out, fold_main ? "\nM_MAIN int main(void)\n{\n" : "\nint main(void)\n{\n");
    if (p->init != UINT32_MAX)
    {
        out_fmt(out, "    f%u();\n", p->init);
    }
    out_fmt(out, "    int status = (int)f%u();\n    mrt_flush();\n    return status;\n}\n",
            p->entry);
    out_done(file, out);
}
