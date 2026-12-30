// vm.c (v3): the MIR interpreter that has a whole program to run in (docs/v3.md §3 item 1, the
// compiler's comptime). The cases of the instructions that need only their operands come from
// defs/mir.def, the same text interp.c and the C emission use; the ones that need the program
// (effects *_RT: its data, its calls, its output, its stop) are written here.
//
// The program's memory is one block: its data, its module variables and the value stack, so that an
// address is valid when it is inside the block (a pointer into the compiler's own memory is refused,
// where the table's semantics would follow it). A budget of steps and one of nested calls stop a
// run that does not end; a stop of the program (a trap) ends it, unless a call that is a boundary
// (`n, e := f()`) is open: the stop comes back there, as the kind of the stop.
#include "v3/mir/mir.h"

#include "v3/base/region.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define VM_PAD 16u

typedef struct
{
    uint32_t fn, pc; // the caller, and where it goes on after the call
    int64_t *regs;   // its registers
    int32_t d;       // the register the result goes to
    int32_t guard;   // the register that holds the address of the kind of a stop that comes back (-1: none)
    int32_t rec;     // ... and the one with the address of the record that keeps it (a fork's; -1: none)
    uint8_t *sp;     // the value stack's top at the call: where the callee's registers start
} Frame;

static inline int in_mem(const MirVm *vm, uint64_t addr, uint64_t n)
{
    uint64_t base = (uint64_t)(uintptr_t)vm->mem;
    return addr >= base && n <= vm->mem_len && addr - base <= vm->mem_len - n;
}

// An address and what is read or written through it must be in the program's memory.
#define MEM_OK(addr, n) in_mem(vm, (uint64_t)(addr), (uint64_t)(n))

// Does the function ever write register 0, its result? One that does not gives nothing: a call that
// ends it may be a tail call (the C compiler turns `f(); return` into a jump as well).
static int writes_result(const MirFunc *f)
{
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        const MirInst *i = &f->code[pc];
        if (mir_info[i->op].role[0] == MIR_ROLE_W && i->d == 0)
        {
            return 1;
        }
    }
    return 0;
}

// The text of the stop that instruction i is, in vm->trap_text: its message, and between its parts those
// only this run knows (pairs in pend). How many bytes, or -1: one of them is not in the program's memory.
static int64_t stop_text(MirVm *vm, const MirInst *i, const int64_t *pend, uint32_t npend)
{
    size_t at = 0, cap = sizeof(vm->trap_text) - 1;
    uint32_t nd = i->op == MIR_trap_str || i->op == MIR_hold_str ? npend / 2 : 0;
    for (uint32_t j = 0; j <= nd; j++)
    {
        char *m = mir_msg_text(vm->prog, (uint64_t)i->k + j);
        size_t ml = strlen(m);
        ml = ml < cap - at ? ml : cap - at;
        memcpy(vm->trap_text + at, m, ml);
        free(m);
        at += ml;
        if (j < nd)
        {
            uint64_t len = (uint64_t)pend[2 * j + 1];
            len = len < cap - at ? len : cap - at;
            if (!MEM_OK((uint64_t)pend[2 * j], len))
            {
                return -1;
            }
            memcpy(vm->trap_text + at, (const void *)(uintptr_t)pend[2 * j], len);
            at += len;
        }
    }
    return (int64_t)at;
}

// A stop kept in the record at `at`, when it has none (mir.def, callf). 0: the record is not in the
// program's memory.
static int rec_keep(MirVm *vm, uint64_t at, int64_t kind, const char *text, uint64_t n)
{
    uint64_t *rec = (uint64_t *)(uintptr_t)at;
    if (!MEM_OK(at, MIR_REC_TEXT) || !MEM_OK(at + MIR_REC_TEXT, rec[1]))
    {
        return 0;
    }
    if (!rec[0])
    {
        rec[0] = (uint64_t)kind;
        rec[2] = n < rec[1] ? n : rec[1];
        memcpy(rec + 3, text, rec[2]);
    }
    return 1;
}

static int exec(MirVm *vm, uint32_t fn, const int64_t *args, uint32_t nargs, int64_t *result);

static int stop_with(MirVm *vm, MirStop s, uint32_t fn)
{
    vm->stop = s;
    vm->at_fn = fn;
    return 1;
}

enum
{
    SINKS_FREE = 128 << 10, // bytes of the C stack that sink_byte takes before it asks where the stack ends
    SINKS_ROOM = 128 << 10, // ... that it leaves for what the interpreter calls
    SINKS_MOST = 4 << 20,   // ... that it may take of a stack whose end is not known (a task's: 8 MB)
    SINKS_DEEP = 256 << 20, // ... and of any
};

// From where down the C stack is full.
static uintptr_t stack_low(const MirVm *vm)
{
#ifdef __linux__
    pthread_attr_t at;
    if (!pthread_getattr_np(pthread_self(), &at))
    {
        void *low;
        size_t size;
        const int known = !pthread_attr_getstack(&at, &low, &size);
        pthread_attr_destroy(&at);
        if (known && vm->from - (uintptr_t)low < size)
        {
            const uintptr_t most = vm->from - SINKS_DEEP; // (a stack may have no limit)
            return (uintptr_t)low + SINKS_ROOM > most ? (uintptr_t)low + SINKS_ROOM : most;
        }
    }
#endif
    return vm->from - SINKS_MOST;
}

// The put method of the program's `out`, called for each byte (sk_*). What it writes itself comes
// here again, and it is the only thing that takes more and more of the C stack.
static int sink_byte(MirVm *vm, uint32_t fn, int64_t out, uint8_t b)
{
    int64_t a[2] = {out, b}, r;
    const uintptr_t here = (uintptr_t)__builtin_frame_address(0);
    if (vm->from - here > SINKS_FREE)
    {
        vm->low = vm->low ? vm->low : stack_low(vm);
        if (here < vm->low)
        {
            return stop_with(vm, MVM_STACK, fn);
        }
    }
    return exec(vm, fn, a, 2, &r);
}

static int sink_uint(MirVm *vm, uint32_t fn, int64_t out, uint64_t n)
{
    uint8_t b[24];
    int i = 24;
    do
    {
        b[--i] = (uint8_t)('0' + n % 10);
        n /= 10;
    } while (n);
    while (i < 24)
    {
        if (sink_byte(vm, fn, out, b[i++]))
        {
            return 1;
        }
    }
    return 0;
}

static int sink_text(MirVm *vm, uint32_t fn, int64_t out, const uint8_t *s, uint64_t n)
{
    for (uint64_t i = 0; i < n; i++)
    {
        if (sink_byte(vm, fn, out, s[i]))
        {
            return 1;
        }
    }
    return 0;
}

static void write_uint(MirVm *vm, uint64_t n)
{
    uint8_t b[24];
    int i = 24;
    do
    {
        b[--i] = (uint8_t)('0' + n % 10);
        n /= 10;
    } while (n);
    vm->out(vm->out_ctx, b + i, (size_t)(24 - i));
}

static void write_int(MirVm *vm, int64_t n)
{
    if (n < 0)
    {
        vm->out(vm->out_ctx, (const uint8_t *)"-", 1);
        write_uint(vm, 0 - (uint64_t)n);
    }
    else
    {
        write_uint(vm, (uint64_t)n);
    }
}

// Runs function `fn` with its arguments; returns 0 when it ended (the result in *result), 1 when the
// run stopped (vm->stop says why).
static int exec(MirVm *vm, uint32_t fn, const int64_t *args, uint32_t nargs, int64_t *result)
{
    const MirProgram *p = vm->prog;
    uint32_t base_depth = vm->depth;
    Frame *frames = (Frame *)vm->frames;
    uint32_t depth = vm->depth; // frames[base_depth .. depth) are this run's
    const MirFunc *f = &p->funcs[fn];
    int64_t *R;
    int64_t pend[64];
    uint32_t npend = 0;

#define ENTER(func, argv, argc)                                                                    \
    do                                                                                             \
    {                                                                                              \
        f = &p->funcs[(func)];                                                                     \
        size_t need = ((size_t)f->nregs * 8 + (size_t)f->nframe + 32 + 15) & ~(size_t)15;          \
        if (vm->sp + need > vm->mem + vm->mem_len - VM_PAD)                                        \
        {                                                                                          \
            vm->depth = base_depth;                                                                \
            return stop_with(vm, MVM_STACK, (func));                                               \
        }                                                                                          \
        R = (int64_t *)(void *)vm->sp;                                                             \
        memset(R, 0, need);                                                                        \
        for (uint32_t q = 0; q < (argc); q++)                                                      \
        {                                                                                          \
            R[1 + q] = (argv)[q];                                                                  \
        }                                                                                          \
        if (f->nframe)                                                                             \
        {                                                                                          \
            uintptr_t fr = ((uintptr_t)(R + f->nregs) + 15) & ~(uintptr_t)15;                      \
            R[f->fp] = (int64_t)fr;                                                                \
        }                                                                                          \
        vm->sp += need;                                                                            \
        fn = (func);                                                                               \
    } while (0)

    ENTER(fn, args, nargs);
    uint32_t pc = 0;
    for (;;)
    {
        if (pc >= f->len) // the function ends: its result is register 0
        {
            int64_t res = R[0];
            if (depth == base_depth)
            {
                vm->depth = base_depth;
                *result = res;
                return 0;
            }
            Frame *fr = &frames[--depth];
            vm->sp = fr->sp;
            fn = fr->fn;
            f = &p->funcs[fn];
            R = fr->regs;
            R[fr->d] = res;
            pc = fr->pc;
            vm->depth = depth;
            continue;
        }
        const MirInst *i = &f->code[pc++];
        if (++vm->steps > vm->max_steps)
        {
            vm->depth = depth;
            return stop_with(vm, MVM_STEPS, fn);
        }
#define A (R[i->a])
#define B (R[i->b])
#define K (i->k)
#define MIR_RUN_VAL(...) R[i->d] = (__VA_ARGS__)
#define MIR_RUN_EFF(...) __VA_ARGS__
#define MIR_RUN_CTL(...)                                                                           \
    if (__VA_ARGS__)                                                                               \
    pc = (uint32_t)i->k
        switch ((MirOp)i->op)
        {
#define MIR_CASE(name, kind, ...)                                                                  \
    case MIR_##name:                                                                               \
        MIR_RUN_##kind(__VA_ARGS__);                                                               \
        break;
#define MIR_CASE_CHECKED(name, kind, ...)                                                          \
    case MIR_##name:                                                                               \
        if (!MEM_OK((uint64_t)A + (uint64_t)K, 1))                                                 \
        {                                                                                          \
            vm->depth = depth;                                                                     \
            return stop_with(vm, MVM_MEMORY, fn);                                                  \
        }                                                                                          \
        MIR_RUN_##kind(__VA_ARGS__);                                                               \
        break;
#define MIR_CASE_NONE(...) MIR_CASE(__VA_ARGS__)
#define MIR_CASE_MEMR(...) MIR_CASE_CHECKED(__VA_ARGS__)
#define MIR_CASE_MEMW(...) MIR_CASE_CHECKED(__VA_ARGS__)
#define MIR_CASE_CTRL(...) MIR_CASE(__VA_ARGS__)
#define MIR_CASE_NONE_RT(...)
#define MIR_CASE_MEMW_RT(...)
#define MIR_CASE_CTRL_RT(...)
#define MIR_INST(name, kind, d, a, b, k, fx, fold, ...) MIR_CASE_##fx(name, kind, __VA_ARGS__)
#include "v3/defs/mir.def"
#undef MIR_INST
        case MIR_data:
            R[i->d] = (int64_t)(uintptr_t)(vm->data + i->k);
            break;
        case MIR_bss:
            R[i->d] = (int64_t)(uintptr_t)(vm->bss + i->k);
            break;
        case MIR_inv:
            mir_fold_value(MIR_inv, A, 0, K, &R[i->d]);
            break;
        case MIR_err_name:
            R[i->d] = (int64_t)(uintptr_t)&mir_error(vm->errors, p->nerrors, (uint64_t)A)->name;
            break;
        case MIR_arg:
            if (npend < 64)
            {
                pend[npend++] = A;
            }
            break;
        case MIR_sys: // the compiler's own run has no system to call
            npend = 0;
            vm->depth = depth;
            return stop_with(vm, MVM_UNKNOWN, fn);
        case MIR_call:
        case MIR_callg:
        case MIR_callf:
        {
            uint32_t callee = (uint32_t)i->k;
            int guarded = i->op != MIR_call;
            const MirFunc *g = &p->funcs[callee];
            // a call that ends this function (as the C emission sees it): in this frame's place
            int tail = 0;
            if (!guarded && i->b == 1 && npend == f->nargs)
            {
                uint32_t j = pc;
                if (j < f->len && f->code[j].op == MIR_move && f->code[j].d == 0 &&
                    f->code[j].a == i->d)
                {
                    j++;
                    tail = j >= f->len ||
                           (f->code[j].op == MIR_jump && (uint32_t)f->code[j].k == f->len);
                }
                else if (j >= f->len || (f->code[j].op == MIR_jump && (uint32_t)f->code[j].k == f->len))
                {
                    // a function with no result: its call is its last act (but for the first
                    // one, whose result is the program's status, and 0 when it gives none)
                    tail = !writes_result(f) && depth != base_depth;
                }
            }
            int64_t av[64];
            memcpy(av, pend, sizeof(int64_t) * npend);
            uint32_t na = npend;
            npend = 0;
            (void)g;
            if (tail)
            {
                vm->sp = (uint8_t *)(void *)R;
                ENTER(callee, av, na);
                pc = 0;
                break;
            }
            if (depth + 1 > vm->max_depth)
            {
                vm->depth = depth;
                return stop_with(vm, MVM_DEPTH, fn);
            }
            if (depth >= vm->frames_cap)
            {
                vm->depth = depth;
                return stop_with(vm, MVM_DEPTH, fn);
            }
            frames[depth++] = (Frame){fn, pc, R, i->d, guarded ? i->a : -1, i->op == MIR_callf ? i->b : -1, vm->sp};
            vm->depth = depth;
            ENTER(callee, av, na);
            pc = 0;
            break;
        }
        case MIR_copy:
        {
            uint64_t d = (uint64_t)A, s = (uint64_t)B;
            if (!MEM_OK(d, K) || !MEM_OK(s, K))
            {
                vm->depth = depth;
                return stop_with(vm, MVM_MEMORY, fn);
            }
            memmove((void *)(uintptr_t)d, (const void *)(uintptr_t)s, (size_t)K);
            break;
        }
        case MIR_zero:
            if (!MEM_OK((uint64_t)A, K))
            {
                vm->depth = depth;
                return stop_with(vm, MVM_MEMORY, fn);
            }
            memset((void *)(uintptr_t)A, 0, (size_t)K);
            break;
        case MIR_hold:
        case MIR_hold_str:
        {
            int64_t n = stop_text(vm, i, pend, npend);
            npend = 0;
            if (n < 0 || !rec_keep(vm, (uint64_t)A, p->kinds ? p->kinds[K] : 0, vm->trap_text, (uint64_t)n))
            {
                vm->depth = depth;
                return stop_with(vm, MVM_MEMORY, fn);
            }
            break;
        }
        case MIR_trap:
        case MIR_trap_str:
        case MIR_raise:
        {
            int64_t kind = i->op != MIR_raise && p->kinds ? p->kinds[K] : 0, n;
            if (i->op == MIR_raise) // the stop a fork kept
            {
                const uint64_t *rec = (const uint64_t *)(uintptr_t)A;
                n = !MEM_OK(A, MIR_REC_TEXT) || !MEM_OK(A + MIR_REC_TEXT, rec[2]) ? -1 : (int64_t)rec[2];
                if (n >= 0)
                {
                    kind = (int64_t)rec[0];
                    n = n < (int64_t)sizeof(vm->trap_text) ? n : (int64_t)sizeof(vm->trap_text) - 1;
                    memcpy(vm->trap_text, rec + 3, (size_t)n);
                }
            }
            else
            {
                n = stop_text(vm, i, pend, npend);
            }
            if (n < 0)
            {
                vm->depth = depth;
                return stop_with(vm, MVM_MEMORY, fn);
            }
            vm->trap_text[n] = 0;
            // the nearest boundary of this run takes the stop: it comes back there, as its kind
            uint32_t d = depth;
            while (d > base_depth && frames[d - 1].guard < 0)
            {
                d--;
            }
            if (d == base_depth)
            {
                vm->trap_msg = i->op == MIR_raise ? 0 : (uint32_t)K;
                vm->trap_kind = (uint32_t)kind;
                vm->trap_dyn = i->op != MIR_trap;
                vm->depth = depth;
                return stop_with(vm, MVM_TRAP, fn);
            }
            Frame *fr = &frames[d - 1];
            int64_t *caller = fr->regs;
            uint64_t at = (uint64_t)caller[fr->guard];
            if (!MEM_OK(at, 8) ||
                (fr->rec >= 0 && !rec_keep(vm, (uint64_t)caller[fr->rec], kind, vm->trap_text, (uint64_t)n)))
            {
                vm->depth = depth;
                return stop_with(vm, MVM_MEMORY, fn);
            }
            *(int64_t *)(uintptr_t)at = kind;
            caller[fr->d] = 0;
            vm->sp = fr->sp;
            R = caller;
            fn = fr->fn;
            f = &p->funcs[fn];
            pc = fr->pc;
            depth = d - 1;
            vm->depth = depth;
            npend = 0;
            break;
        }
        case MIR_wr_uint:
            write_uint(vm, (uint64_t)A);
            break;
        case MIR_wr_int:
            write_int(vm, A);
            break;
        case MIR_wr_bool:
            vm->out(vm->out_ctx, (const uint8_t *)(A ? "true" : "false"), A ? 4 : 5);
            break;
        case MIR_wr_str:
            if (!MEM_OK((uint64_t)A, B))
            {
                vm->depth = depth;
                return stop_with(vm, MVM_MEMORY, fn);
            }
            vm->out(vm->out_ctx, (const uint8_t *)(uintptr_t)A, (size_t)B);
            break;
        case MIR_wr_ch:
        {
            uint8_t c = (uint8_t)K;
            vm->out(vm->out_ctx, &c, 1);
            break;
        }
        case MIR_wr_byte:
        {
            uint8_t c = (uint8_t)A;
            vm->out(vm->out_ctx, &c, 1);
            break;
        }
        case MIR_sk_ch:
        case MIR_sk_uint:
        case MIR_sk_int:
        case MIR_sk_bool:
        case MIR_sk_str:
        {
            int64_t out = A, v = B;
            int bad = 0;
            vm->depth = depth;
            switch ((MirOp)i->op)
            {
            case MIR_sk_ch:
                bad = sink_byte(vm, (uint32_t)K, out, (uint8_t)v);
                break;
            case MIR_sk_uint:
                bad = sink_uint(vm, (uint32_t)K, out, (uint64_t)v);
                break;
            case MIR_sk_int:
                if (v < 0)
                {
                    bad = sink_byte(vm, (uint32_t)K, out, '-') ||
                          sink_uint(vm, (uint32_t)K, out, 0 - (uint64_t)v);
                }
                else
                {
                    bad = sink_uint(vm, (uint32_t)K, out, (uint64_t)v);
                }
                break;
            case MIR_sk_bool:
                bad = v ? sink_text(vm, (uint32_t)K, out, (const uint8_t *)"true", 4)
                        : sink_text(vm, (uint32_t)K, out, (const uint8_t *)"false", 5);
                break;
            default:
            {
                if (!MEM_OK((uint64_t)v, 16))
                {
                    return stop_with(vm, MVM_MEMORY, fn);
                }
                const uint8_t *s = *(const uint8_t *const *)(uintptr_t)v;
                uint64_t n = *(const uint64_t *)(uintptr_t)((uint64_t)v + 8);
                if (!MEM_OK((uint64_t)(uintptr_t)s, n))
                {
                    return stop_with(vm, MVM_MEMORY, fn);
                }
                bad = sink_text(vm, (uint32_t)K, out, s, n);
                break;
            }
            }
            if (bad) // a stop in the put method: a boundary of this run could take it, none does
            {
                return 1;
            }
            break;
        }
        default:
            vm->depth = depth;
            return stop_with(vm, MVM_UNKNOWN, fn);
        }
#undef MIR_RUN_VAL
#undef MIR_RUN_CTL
#undef MIR_RUN_EFF
#undef A
#undef B
#undef K
    }
#undef ENTER
}

void mir_vm_init(MirVm *vm, const MirProgram *p, uint64_t max_steps, uint32_t max_depth, size_t stack_bytes)
{
    Region *r = &regions[REGION_LOWER];
    memset(vm, 0, sizeof(*vm));
    vm->prog = p;
    vm->max_steps = max_steps;
    vm->max_depth = max_depth;
    size_t data = (p->data_len + 15u) & ~15u, bss = (p->bss_len + 15u) & ~15u;
    size_t names = p->nerrors * sizeof(MirError);
    for (uint32_t i = 0; i < p->nerrors; i++)
    {
        names += p->errors[i].len;
    }
    names = (names + 15u) & ~(size_t)15;
    vm->mem_len = data + bss + names + stack_bytes + VM_PAD;
    vm->mem = region_zalloc(r, vm->mem_len, 16);
    vm->data = vm->mem;
    if (p->data_init)
    {
        memcpy(vm->data, p->data, p->data_init);
    }
    vm->bss = vm->mem + data;
    vm->errors = (MirError *)(void *)(vm->bss + bss); // (in its memory, as it reads them)
    uint8_t *text = (uint8_t *)(vm->errors + p->nerrors);
    for (uint32_t i = 0; i < p->nerrors; i++)
    {
        const MirError *e = &p->errors[i];
        vm->errors[i] = (MirError){e->number, memcpy(text, e->name, e->len), e->len};
        text += e->len;
    }
    vm->stack = vm->bss + bss + names;
    vm->sp = vm->stack;
    vm->frames_cap = max_depth < (1u << 20) ? max_depth + 2 : (1u << 20);
    vm->frames = region_alloc(r, sizeof(Frame) * (size_t)vm->frames_cap, 8);
}

int mir_vm_run(MirVm *vm, uint32_t fn, const int64_t *args, uint32_t nargs, int64_t *result)
{
    vm->stop = MVM_OK, vm->from = (uintptr_t)__builtin_frame_address(0), vm->low = 0;
    return exec(vm, fn, args, nargs, result);
}
