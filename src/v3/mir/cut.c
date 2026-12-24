// cut.c (v3): the cut. The program's MIR becomes machine code in memory and runs there: no C, no
// assembler, no linker, no file. It is tier 0 of the native backend (docs/v3.md §4, stage 5): every
// register of a function is a slot of its frame, and an instruction is its stencil (defs/mir.def).
// What a stencil cannot say, because it needs the program, is written here by hand: calls, the
// address of data, the output, the stops.
//
// All of it is jobs of the engine, in two rounds:
//   1. a job makes the code of one function, in its worker's memory. It does not know where the
//      function will be, so it notes each call: where the field is, and whom it calls;
//   2. the sizes are added up (that is all one core does alone), and a job copies each function to
//      its place and fills in its calls.
//
// Of a program kept open (serve.c), the code and where it calls stay: a function that changed is
// made again and goes to its place, or, when it is too long for it, to another one, and then the
// calls of it are filled in again. It runs in a process of its own, so that no run finds what
// another one wrote.
//
// The frame of a function, from `f` (rdi) up: its registers, 8 bytes each, then its memory
// (nframe). The frame of who it calls starts at its end, so an argument is written once, where the
// callee reads it. The return addresses are on the hardware's stack, apart, 16 bytes for each call.
// Registers the C ABI keeps are never used here: a stop may jump over any number of functions.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "v3/base/blocks.h"
#include "v3/base/ptime.h"
#include "v3/mir/mir.h"
#include "v3/mir/stencil.h"

#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <sys/wait.h>
#include <unistd.h>

#if defined(__x86_64__) && (defined(__linux__) || defined(__APPLE__))

// ---- the program while it runs ------------------------------------------------------------------

typedef struct
{
    uint64_t kind, room, len;
    uint8_t text[];
} Record; // of a fork's branch (mir.def, callf)

typedef struct
{
    // the open boundary (`n, e := f()`): where the hardware's stack is in it (NULL: none), and the
    // record that keeps what stops below it (NULL: none). The generated code writes both.
    void *boundary;
    Record *keep;
    const MirProgram *prog;
    uint8_t *data, *bss;
    void **at; // where each function is
    const uint8_t *text, *text_end;
    void **calls_end; // of the hardware's stack
    size_t len;
    uint8_t buf[4096];
} Run;

static void out_all(int fd, const uint8_t *p, size_t n)
{
    while (n)
    {
        ssize_t k = write(fd, p, n);
        if (k <= 0)
        {
            return;
        }
        p += k;
        n -= (size_t)k;
    }
}

static void flush(Run *r)
{
    out_all(1, r->buf, r->len);
    r->len = 0;
}

static void write_text(Run *r, const uint8_t *p, uint64_t n)
{
    if (n > sizeof(r->buf) - r->len)
    {
        flush(r);
        if (n > sizeof(r->buf))
        {
            out_all(1, p, n);
            return;
        }
    }
    if (n)
    {
        memcpy(r->buf + r->len, p, n);
        r->len += n;
    }
}

static uint32_t digits(uint8_t b[24], uint64_t n) // (they end at b[24]: where the first is)
{
    uint32_t i = 24;
    do
    {
        b[--i] = (uint8_t)('0' + n % 10);
        n /= 10;
    } while (n);
    return i;
}

// Goes back to the open boundary with the kind of the stop, and never returns here.
_Noreturn void cut_resume(void *boundary, uint64_t kind);
// Runs `code` with the frame f on the hardware's stack that ends at `stack`.
void cut_enter(void *code, int64_t *f, void *stack);
#ifdef __APPLE__
#define SYM(n) "_" #n
#else
#define SYM(n) #n
#endif
__asm__(".text\n.globl " SYM(cut_resume) "\n" SYM(cut_resume) ":\n"
        "movq %rdi, %rsp\nmovq %rsi, %rdx\npopq %rcx\njmpq *%rcx\n"
        ".globl " SYM(cut_enter) "\n" SYM(cut_enter) ":\n"
        "pushq %rbp\npushq %rbx\npushq %r12\npushq %r13\npushq %r14\npushq %r15\n"
        "movq %rsp, %rax\nmovq %rdx, %rsp\npushq %rax\nsubq $8, %rsp\n"
        "movq %rdi, %rax\nmovq %rsi, %rdi\ncallq *%rax\n"
        "addq $8, %rsp\npopq %rsp\n"
        "popq %r15\npopq %r14\npopq %r13\npopq %r12\npopq %rbx\npopq %rbp\nretq\n");

static void keep_text(Record *r, const void *p, uint64_t n)
{
    n = n < r->room - r->len ? n : r->room - r->len;
    if (n)
    {
        memcpy(r->text + r->len, p, n);
    }
    r->len += n;
}

// A stop's text: message k, then for each of the nd pairs (address, length) its bytes and the next
// message. Kept in a record, when it has none.
static void keep(const Run *run, Record *r, uint64_t k, const int64_t *pairs, uint64_t nd)
{
    if (!r || r->kind)
    {
        return;
    }
    r->kind = run->prog->kinds ? run->prog->kinds[k] : 0;
    for (uint64_t i = 0; i <= nd; i++)
    {
        char *text = mir_msg_text(run->prog, k + i);
        keep_text(r, text, strlen(text));
        free(text);
        if (i < nd)
        {
            keep_text(r, (const void *)(uintptr_t)pairs[2 * i], (uint64_t)pairs[2 * i + 1]);
        }
    }
}

// What the generated code calls: always (the run, the value of a, that of b or a number, k, and the
// end of the caller's frame, where the arguments since the last call are, from the second word on).
typedef int64_t Help(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next);

static int64_t help_trap(Run *r, int64_t a, int64_t nd, int64_t k, int64_t *next)
{
    (void)a;
    const MirProgram *p = r->prog;
    if (r->boundary)
    {
        keep(r, r->keep, (uint64_t)k, next + 1, (uint64_t)nd);
        cut_resume(r->boundary, p->kinds ? p->kinds[k] : 0);
    }
    flush(r);
    for (int64_t i = 0; i <= nd; i++)
    {
        const char *text = mir_msg_text(p, (uint64_t)(k + i)); // (the process ends)
        out_all(2, (const uint8_t *)text, strlen(text));
        if (i < nd)
        {
            out_all(2, (const uint8_t *)(uintptr_t)next[1 + 2 * i], (size_t)next[2 + 2 * i]);
        }
    }
    exit(1);
}

// Is g called, and not by a tail call, by what it leads to? (These are the functions that check the
// stack in the other backends.) Asked only when the stack is full.
static int recurs(const MirProgram *p, uint32_t g)
{
    uint8_t *seen = calloc(p->nfuncs, 1);
    uint32_t *todo = malloc(p->nfuncs * sizeof(uint32_t)), n = 0;
    int found = 0;
    if (seen && todo)
    {
        seen[g] = 1;
        todo[n++] = g;
    }
    while (n && !found)
    {
        const MirFunc *f = &p->funcs[todo[--n]];
        for (uint32_t pc = 0; pc < f->len && !found; pc++)
        {
            int op = f->code[pc].op;
            if (!mir_is_call(op) && op != MIR_sk_ch && op != MIR_sk_uint && op != MIR_sk_int && op != MIR_sk_bool &&
                op != MIR_sk_str)
            {
                continue;
            }
            uint32_t to = (uint32_t)f->code[pc].k;
            found = to == g && !(op == MIR_call && mir_call_is_tail(f, pc));
            if (!seen[to])
            {
                seen[to] = 1;
                todo[n++] = to;
            }
        }
    }
    free(seen);
    free(todo);
    return found;
}

static void **places; // (qsort gives what compares nothing of its caller's)

static int place_order(const void *a, const void *b)
{
    const void *x = places[*(const uint32_t *)a], *y = places[*(const uint32_t *)b];
    return x < y ? -1 : x > y;
}

// The functions in the order they are in memory: that of their numbers, until one goes to another
// place.
static const uint32_t *by_place(const Run *r)
{
    uint32_t n = r->prog->nfuncs, *turn = malloc(n * sizeof(uint32_t)); // (the process ends)
    if (!turn)
    {
        exit(1);
    }
    int sorted = 1;
    for (uint32_t i = 0; i < n; i++)
    {
        turn[i] = i;
        sorted &= !i || r->at[i - 1] < r->at[i];
    }
    if (!sorted)
    {
        places = r->at;
        qsort(turn, n, sizeof(*turn), place_order);
    }
    return turn;
}

// The stack is full. The function named is the one of the recursion (docs/issues.md, PERF-13), not a
// leaf below it where the stack ended: the nearest one on the stack that recurs.
static int64_t help_stack(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    const MirProgram *p = r->prog;
    const uint32_t *turn = by_place(r);
    uint32_t last = UINT32_MAX;
    for (void **at = __builtin_frame_address(0); at < r->calls_end; at++)
    {
        const uint8_t *code = *at;
        if (code < r->text || code >= r->text_end)
        {
            continue; // (not an address a call returns to)
        }
        uint32_t lo = 0, hi = p->nfuncs;
        while (hi - lo > 1)
        {
            uint32_t mid = lo + (hi - lo) / 2;
            *(code < (const uint8_t *)r->at[turn[mid]] ? &hi : &lo) = mid;
        }
        lo = turn[lo];
        if (lo == last)
        {
            continue;
        }
        last = lo;
        if (recurs(p, lo))
        {
            const MirFunc *f = &p->funcs[lo];
            for (uint32_t pc = 0; pc < f->len; pc++)
            {
                if (f->code[pc].op == MIR_stack)
                {
                    return help_trap(r, a, b, f->code[pc].k, next);
                }
            }
        }
    }
    return help_trap(r, a, b, k, next);
}

static int64_t help_hold(Run *r, int64_t a, int64_t nd, int64_t k, int64_t *next)
{
    keep(r, (Record *)(uintptr_t)a, (uint64_t)k, next + 1, (uint64_t)nd);
    return 0;
}

static int64_t help_raise(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    (void)b, (void)k, (void)next;
    const Record *from = (const Record *)(uintptr_t)a;
    if (r->boundary)
    {
        if (r->keep && !r->keep->kind)
        {
            r->keep->kind = from->kind;
            keep_text(r->keep, from->text, from->len);
        }
        cut_resume(r->boundary, from->kind);
    }
    flush(r);
    out_all(2, from->text, from->len);
    exit(1);
}

static int64_t help_sys(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    (void)a, (void)b, (void)k;
    flush(r);
#ifdef __linux__
    register int64_t r10 __asm__("r10") = next[5], r8 __asm__("r8") = next[6], r9 __asm__("r9") = next[7];
    int64_t n;
    __asm__ volatile("syscall"
                     : "=a"(n)
                     : "a"(next[1]), "D"(next[2]), "S"(next[3]), "d"(next[4]), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return n;
#else
    (void)next;
    fprintf(stderr, "std.sys.call is a Linux system call, and this is not Linux\n");
    exit(70);
#endif
}

static int64_t help_copy(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    (void)r, (void)next;
    memmove((void *)(uintptr_t)a, (const void *)(uintptr_t)b, (size_t)k);
    return 0;
}

static int64_t help_zero(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    (void)r, (void)b, (void)next;
    memset((void *)(uintptr_t)a, 0, (size_t)k);
    return 0;
}

static int64_t help_wr_ch(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    (void)a, (void)b, (void)next;
    uint8_t c = (uint8_t)k;
    write_text(r, &c, 1);
    return 0;
}

static int64_t help_wr_byte(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    (void)b, (void)k;
    return help_wr_ch(r, 0, 0, a, next);
}

static int64_t help_wr_uint(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    (void)b, (void)k, (void)next;
    uint8_t t[24];
    uint32_t i = digits(t, (uint64_t)a);
    write_text(r, t + i, 24 - i);
    return 0;
}

static int64_t help_wr_int(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    if (a < 0)
    {
        help_wr_ch(r, 0, 0, '-', next);
        a = (int64_t)(0 - (uint64_t)a);
    }
    return help_wr_uint(r, a, b, k, next);
}

static int64_t help_wr_bool(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    (void)b, (void)k, (void)next;
    write_text(r, (const uint8_t *)(a ? "true" : "false"), a ? 4 : 5);
    return 0;
}

static int64_t help_wr_str(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    (void)k, (void)next;
    write_text(r, (const uint8_t *)(uintptr_t)a, (uint64_t)b);
    return 0;
}

// The program's own `out`: function k is given each byte.
static void sink(const Run *r, int64_t out, int64_t k, const uint8_t *p, uint64_t n, int64_t *next)
{
    void (*put)(int64_t *);
    memcpy(&put, &r->at[k], sizeof(put));
    for (uint64_t i = 0; i < n; i++)
    {
        next[1] = out;
        next[2] = p[i];
        put(next);
    }
}

static int64_t help_sk_ch(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    uint8_t c = (uint8_t)b;
    sink(r, a, k, &c, 1, next);
    return 0;
}

static int64_t help_sk_uint(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    uint8_t t[24];
    uint32_t i = digits(t, (uint64_t)b);
    sink(r, a, k, t + i, 24 - i, next);
    return 0;
}

static int64_t help_sk_int(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    if (b < 0)
    {
        help_sk_ch(r, a, '-', k, next);
        b = (int64_t)(0 - (uint64_t)b);
    }
    return help_sk_uint(r, a, b, k, next);
}

static int64_t help_sk_bool(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    sink(r, a, k, (const uint8_t *)(b ? "true" : "false"), b ? 4 : 5, next);
    return 0;
}

static int64_t help_sk_str(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    const uint64_t *s = (const uint64_t *)(uintptr_t)b;
    sink(r, a, k, (const uint8_t *)(uintptr_t)s[0], s[1], next);
    return 0;
}

static int64_t help_err_name(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    (void)b, (void)k, (void)next;
    return (int64_t)(uintptr_t)&mir_error(r->prog->errors, r->prog->nerrors, (uint64_t)a)->name;
}

static Help *const helps[MIR__COUNT] = {
    [MIR_err_name] = help_err_name, [MIR_raise] = help_raise,     [MIR_sys] = help_sys,
    [MIR_copy] = help_copy,         [MIR_zero] = help_zero,       [MIR_trap] = help_trap,
    [MIR_trap_str] = help_trap,     [MIR_hold] = help_hold,       [MIR_hold_str] = help_hold,
    [MIR_stack] = help_stack,       [MIR_wr_uint] = help_wr_uint, [MIR_wr_int] = help_wr_int,
    [MIR_wr_bool] = help_wr_bool,   [MIR_wr_str] = help_wr_str,   [MIR_wr_ch] = help_wr_ch,
    [MIR_wr_byte] = help_wr_byte,   [MIR_sk_ch] = help_sk_ch,     [MIR_sk_uint] = help_sk_uint,
    [MIR_sk_int] = help_sk_int,     [MIR_sk_bool] = help_sk_bool, [MIR_sk_str] = help_sk_str,
};

// ---- the code of one function -------------------------------------------------------------------

typedef struct
{
    uint32_t at, fn; // the 32-bit field of a call, and whom it calls
} CallAt;

typedef struct
{
    uint32_t at, pc; // the 32-bit field of a branch, and the instruction it goes to
    int addend;
} JumpAt;

typedef struct Chunk
{
    struct Chunk *next;
    size_t len, cap;
    _Alignas(16) uint8_t bytes[];
} Chunk;

typedef struct
{
    _Alignas(TEAR_LINE) Chunk *chunk; // finished functions: what is in one never moves
    uint8_t *code;                    // the function being made
    size_t len, cap;
    CallAt *calls;
    JumpAt *jumps;
    uint32_t *place; // where each instruction starts
    uint8_t *is_target;
    uint32_t ncalls, njumps, insts; // insts: how many instructions the four arrays have room for
    int bad;
} Maker;

typedef struct
{
    const uint8_t *code;
    const CallAt *calls;
    uint32_t size, ncalls;
} Piece;

typedef struct MirCut Cut;
struct MirCut
{
    const MirProgram *prog;
    Run *run;
    uint64_t limit; // the frame of a recursion ends below it
    Piece *piece;
    uint8_t *text; // where the program is to be
    int64_t *stack;
    uint8_t *calls_end;
    size_t len;
    // of a program kept open:
    int kept;
    size_t once, once_most, bss_most; // the frames of all, one of each; what there is room for
    Region code, calls, at,
        own_of; // tables: the code, its calls, and by function its place and what it has
    Blocks code_at, calls_at;
    Maker own[TEAR_MAX_WORKERS];
};

// What a function has, in a program kept open.
typedef struct
{
    Block code; // in units of UNIT bytes
    Block calls;
    uint32_t frame, size;
} Has;
#define UNIT 16

static Has *has(const Cut *c)
{
    return (Has *)(void *)c->own_of.base;
}

static CallAt *calls_of(const Cut *c)
{
    return (CallAt *)(void *)c->calls.base;
}

static _Noreturn void no_memory(void)
{
    fprintf(stderr, "modal3: no memory for the program's code\n");
    exit(70);
}

static void *grow(void *p, size_t n)
{
    p = realloc(p, n);
    if (!p)
    {
        no_memory();
    }
    return p;
}

static void *keep_bytes(Maker *m, const void *p, size_t n)
{
    n = (n + 15) & ~(size_t)15;
    if (!m->chunk || m->chunk->cap - m->chunk->len < n)
    {
        size_t cap = n > (size_t)1 << 20 ? n : (size_t)1 << 20;
        Chunk *c = aligned_alloc(16, (sizeof(Chunk) + cap + 15) & ~(size_t)15);
        if (!c)
        {
            no_memory();
        }
        *c = (Chunk){m->chunk, 0, cap};
        m->chunk = c;
    }
    void *to = m->chunk->bytes + m->chunk->len;
    m->chunk->len += n;
    return n ? memcpy(to, p, n) : to;
}

#define BYTES(m, ...)                                                                              \
    do                                                                                             \
    {                                                                                              \
        static const uint8_t b_[] = {__VA_ARGS__};                                                 \
        memcpy((m)->code + (m)->len, b_, sizeof(b_));                                              \
        (m)->len += sizeof(b_);                                                                    \
    } while (0)

static void put32(Maker *m, uint32_t v)
{
    memcpy(m->code + m->len, &v, 4);
    m->len += 4;
}

static void put64(Maker *m, uint64_t v)
{
    memcpy(m->code + m->len, &v, 8);
    m->len += 8;
}

enum // registers, as the encodings number them
{
    RAX = 0,
    RCX = 1,
    RDX = 2,
    RSI = 6,
    RDI = 7,
};

// mov reg, [base + off]; mov [base + off], reg; lea reg, [base + off] (off: 32 bits, any sign)
static void mem_op(Maker *m, uint8_t op, int reg, int base, int64_t off)
{
    uint8_t b[3] = {0x48, op, (uint8_t)(0x80 | reg << 3 | base)};
    memcpy(m->code + m->len, b, 3);
    m->len += 3;
    put32(m, (uint32_t)(int32_t)off);
}
#define LOAD(m, reg, base, off) mem_op(m, 0x8b, reg, base, off)
#define STORE(m, reg, base, off) mem_op(m, 0x89, reg, base, off)
#define LEA(m, reg, base, off) mem_op(m, 0x8d, reg, base, off)
#define SLOT(r) ((int64_t)(r) * 8)

static void number(Maker *m, int reg, uint64_t v)
{
    if (v <= UINT32_MAX) // mov r32, imm32: the high half becomes zero
    {
        m->code[m->len++] = (uint8_t)(0xb8 + reg);
        put32(m, (uint32_t)v);
        return;
    }
    m->code[m->len++] = 0x48;
    m->code[m->len++] = (uint8_t)(0xb8 + reg);
    put64(m, v);
}

static uint64_t address(const void *p)
{
    return (uint64_t)(uintptr_t)p;
}

// call rel32: the field is filled when every function has its place
static void call_fn(Maker *m, uint32_t fn)
{
    m->code[m->len++] = 0xe8;
    m->calls[m->ncalls++] = (CallAt){(uint32_t)m->len, fn};
    put32(m, 0);
}

// helps[op](run, a, b, k, end of the frame), and its result in d when the instruction has one.
static void call_help(Maker *m, const Cut *c, const MirInst *i, int64_t size, int64_t b_is, int with_b)
{
    const MirInfo *info = &mir_info[i->op];
    Help *help = helps[i->op];
    uint64_t at;
    memcpy(&at, &help, sizeof(at));
    m->code[m->len++] = 0x57; // push rdi
    if (info->role[1] == MIR_ROLE_R)
    {
        LOAD(m, RSI, RDI, SLOT(i->a));
    }
    if (with_b)
    {
        number(m, RDX, (uint64_t)b_is);
    }
    else if (info->role[2] == MIR_ROLE_R)
    {
        LOAD(m, RDX, RDI, SLOT(i->b));
    }
    if (info->role[3] != MIR_ROLE_N)
    {
        number(m, RCX, (uint64_t)i->k);
    }
    BYTES(m, 0x4c, 0x8d, 0x87); // lea r8, [rdi + size]
    put32(m, (uint32_t)size);
    number(m, RDI, address(c->run));
    number(m, RAX, at);
    BYTES(m, 0xff, 0xd0, 0x5f); // call rax; pop rdi
    if (info->role[0] == MIR_ROLE_W)
    {
        STORE(m, RAX, RDI, SLOT(i->d));
    }
}

// The boundary of `n, e := f()`: what must come back is pushed, and `resume` is where a stop comes
// back to (cut_resume), with its kind in rdx.
static void call_guarded(Maker *m, const Cut *c, const MirInst *i, int64_t size)
{
    const int64_t boundary = offsetof(Run, boundary), kept = offsetof(Run, keep);
    BYTES(m, 0x57, 0xff, 0xb7); // push rdi; push [rdi + a]: where the kind is to be written
    put32(m, (uint32_t)SLOT(i->a));
    number(m, RAX, address(c->run));
    BYTES(m, 0xff, 0xb0); // push [rax + keep]
    put32(m, (uint32_t)kept);
    BYTES(m, 0xff, 0xb0); // push [rax + boundary]
    put32(m, (uint32_t)boundary);
    BYTES(m, 0x48, 0x8d, 0x0d); // lea rcx, [rip + resume]
    size_t resume = m->len;
    put32(m, 0);
    BYTES(m, 0x51); // push rcx
    if (i->op == MIR_callf)
    {
        LOAD(m, RCX, RDI, SLOT(i->b));
    }
    else
    {
        BYTES(m, 0x31, 0xc9); // xor ecx, ecx
    }
    STORE(m, RCX, RAX, kept);
    BYTES(m, 0x48, 0x89, 0xa0); // mov [rax + boundary], rsp
    put32(m, (uint32_t)boundary);
    LEA(m, RDI, RDI, size);
    call_fn(m, (uint32_t)i->k);
    BYTES(m, 0x48, 0x8b, 0x07,       // mov rax, [rdi]: its register 0
          0x48, 0x83, 0xc4, 0x08,    // add rsp, 8
          0xeb, 0x0a);               // jmp over the next three
    uint32_t back = (uint32_t)(m->len - resume - 4);
    memcpy(m->code + resume, &back, 4);
    BYTES(m, 0x48, 0x8b, 0x4c, 0x24, 0x10, // mov rcx, [rsp + 16]
          0x48, 0x89, 0x11,                // mov [rcx], rdx
          0x31, 0xc0);                     // xor eax, eax
    number(m, RDX, address(c->run));
    BYTES(m, 0x8f, 0x82); // pop [rdx + boundary]
    put32(m, (uint32_t)boundary);
    BYTES(m, 0x8f, 0x82); // pop [rdx + keep]
    put32(m, (uint32_t)kept);
    BYTES(m, 0x59, 0x5f); // pop rcx; pop rdi
    STORE(m, RAX, RDI, SLOT(i->d));
}

enum
{
    SMALL = 64,    // a copy up to this is made here, 8 bytes at a time
    INST_MAX = 256 // no instruction becomes more bytes than this
};

static void copy_small(Maker *m, const MirInst *i)
{
    const int zero = i->op == MIR_zero;
    LOAD(m, RCX, RDI, SLOT(i->a));
    if (zero)
    {
        BYTES(m, 0x31, 0xc0); // xor eax, eax
    }
    else
    {
        LOAD(m, RDX, RDI, SLOT(i->b));
    }
    uint32_t n = (uint32_t)i->k, at = 0;
    while (at < n)
    {
        uint32_t w = n - at >= 8 ? 8 : n - at >= 4 ? 4 : n - at >= 2 ? 2 : 1;
        for (int store = zero; store < 2; store++) // mov (r)ax, [rdx + at]; mov [rcx + at], (r)ax
        {
            if (w == 8)
            {
                m->code[m->len++] = 0x48;
            }
            if (w == 2)
            {
                m->code[m->len++] = 0x66;
            }
            m->code[m->len++] = (uint8_t)((store ? 0x88 : 0x8a) | (w > 1));
            m->code[m->len++] = (uint8_t)(0x40 | (store ? RCX : RDX));
            m->code[m->len++] = (uint8_t)at;
        }
        at += w;
    }
}

static int64_t frame_regs(const MirFunc *f)
{
    return ((int64_t)f->nregs * 8 + 15) & ~(int64_t)15;
}

static int64_t frame_size(const MirFunc *f)
{
    return frame_regs(f) + (((int64_t)f->nframe + 15) & ~(int64_t)15);
}

static void room(Maker *m, const MirFunc *f)
{
    size_t need = ((size_t)f->len + 2) * INST_MAX;
    if (m->cap < need)
    {
        m->cap = 2 * need;
        free(m->code);
        m->code = grow(NULL, m->cap);
    }
    if (m->insts < f->len + 1)
    {
        m->insts = 2 * (f->len + 1);
        m->calls = grow(m->calls, m->insts * sizeof(CallAt));
        m->jumps = grow(m->jumps, (size_t)m->insts * MIR_STENCIL_JUMPS * sizeof(JumpAt));
        m->place = grow(m->place, m->insts * sizeof(uint32_t));
        m->is_target = grow(m->is_target, m->insts);
    }
}

static int make(Maker *m, const Cut *c, const MirFunc *f)
{
    const int64_t size = frame_size(f);
    if (size > INT32_MAX / 2)
    {
        return 0;
    }
    room(m, f);
    m->len = m->ncalls = m->njumps = 0;
    memset(m->is_target, 0, f->len + 1);
    for (uint32_t pc = 0; pc < f->len; pc++)
    {
        if (mir_info[f->code[pc].op].role[3] == MIR_ROLE_T)
        {
            m->is_target[f->code[pc].k] = 1;
        }
    }
    BYTES(m, 0x31, 0xc0, 0x48, 0x89, 0x07); // xor eax, eax; mov [rdi], rax: the result, if none is given
    if (f->nframe)
    {
        LEA(m, RAX, RDI, frame_regs(f));
        STORE(m, RAX, RDI, SLOT(f->fp));
    }
    uint32_t nargs = 0; // the `arg`s since the last call
    for (uint32_t pc = 0; pc <= f->len; pc++)
    {
        const MirInst *i = pc < f->len ? &f->code[pc] : NULL;
        m->place[pc] = (uint32_t)m->len;
        if (!i || !(mir_info[i->op].fx & MIR_FX_RT || i->op == MIR_stack))
        {
            MirStencilJump own[MIR_STENCIL_JUMPS];
            uint32_t nown = 0;
            size_t n = mir_stencil_put(i, m->code + m->len, own, &nown);
            if (n == SIZE_MAX)
            {
                return 0;
            }
            for (uint32_t j = 0; j < nown; j++)
            {
                m->jumps[m->njumps++] = (JumpAt){(uint32_t)m->len + own[j].at, (uint32_t)i->k, own[j].addend};
            }
            m->len += n;
            continue;
        }
        switch ((MirOp)i->op)
        {
        case MIR_arg:
            LOAD(m, RAX, RDI, SLOT(i->a));
            STORE(m, RAX, RDI, size + SLOT(1 + nargs));
            nargs++;
            continue; // (the others are given them)
        case MIR_data:
        case MIR_bss:
            number(m, RAX, address((i->op == MIR_data ? c->run->data : c->run->bss) + i->k));
            STORE(m, RAX, RDI, SLOT(i->d));
            continue;
        case MIR_stack: // (no call was made yet: the arguments of this one are not touched)
            number(m, RAX, c->limit - (uint64_t)size);
            BYTES(m, 0x48, 0x39, 0xc7, 0x0f, 0x86); // cmp rdi, rax; jbe over the stop
            {
                size_t over = m->len;
                put32(m, 0);
                call_help(m, c, i, size, 0, 1);
                uint32_t by = (uint32_t)(m->len - over - 4);
                memcpy(m->code + over, &by, 4);
            }
            continue;
        case MIR_call:
        {
            uint32_t end;
            if (mir_tail_at(f, m->is_target, pc, &end))
            {
                for (uint32_t q = 1; q <= nargs; q++) // (this frame becomes the callee's)
                {
                    LOAD(m, RAX, RDI, size + SLOT(q));
                    STORE(m, RAX, RDI, SLOT(q));
                }
                m->code[m->len++] = 0xe9; // jmp rel32
                m->calls[m->ncalls++] = (CallAt){(uint32_t)m->len, (uint32_t)i->k};
                put32(m, 0);
                break;
            }
            m->code[m->len++] = 0x57; // push rdi
            LEA(m, RDI, RDI, size);
            call_fn(m, (uint32_t)i->k);
            BYTES(m, 0x48, 0x8b, 0x07, 0x5f); // mov rax, [rdi] (its register 0); pop rdi
            STORE(m, RAX, RDI, SLOT(i->d));
            break;
        }
        case MIR_callg:
        case MIR_callf:
            call_guarded(m, c, i, size);
            break;
        case MIR_copy:
        case MIR_zero:
            if (i->k >= 0 && i->k <= SMALL)
            {
                copy_small(m, i);
                continue;
            }
            call_help(m, c, i, size, 0, 0);
            continue;
        case MIR_trap:
        case MIR_hold:
            call_help(m, c, i, size, 0, 1);
            continue;
        case MIR_trap_str:
        case MIR_hold_str:
            call_help(m, c, i, size, nargs / 2, 1);
            break;
        default:
            if (!helps[i->op])
            {
                fprintf(stderr, "modal3: unsupported: %s in machine code\n", mir_info[i->op].name);
                return 0;
            }
            call_help(m, c, i, size, 0, 0);
            if (i->op != MIR_sys)
            {
                continue;
            }
        }
        nargs = 0;
    }
    for (uint32_t j = 0; j < m->njumps; j++)
    {
        const JumpAt *x = &m->jumps[j];
        uint32_t by = (uint32_t)((int64_t)m->place[x->pc] + x->addend - (int64_t)x->at);
        memcpy(m->code + x->at, &by, 4);
    }
    return 1;
}

static void make_job(void *ctx, uint32_t i, uint32_t worker)
{
    Cut *c = ctx;
    Maker *m = &c->own[worker];
    if (!make(m, c, &c->prog->funcs[i]))
    {
        m->bad = 1;
        return;
    }
    Piece *p = &c->piece[i];
    p->size = (uint32_t)m->len;
    p->ncalls = m->ncalls;
    p->code = keep_bytes(m, m->code, m->len);
    p->calls = keep_bytes(m, m->calls, m->ncalls * sizeof(CallAt));
}

static void call_put(const Cut *c, uint8_t *field, uint32_t fn)
{
    uint32_t by = (uint32_t)((uint8_t *)c->run->at[fn] - (field + 4));
    memcpy(field, &by, 4);
}

static void place_job(void *ctx, uint32_t i, uint32_t worker)
{
    (void)worker;
    Cut *c = ctx;
    const Piece *p = &c->piece[i];
    uint8_t *to = c->run->at[i];
    memcpy(to, p->code, p->size);
    memset(to + p->size, 0xcc, -p->size & 15u); // (int3: nobody falls from one into the next)
    for (uint32_t k = 0; k < p->ncalls; k++)
    {
        const CallAt *x = &p->calls[k];
        call_put(c, to + x->at, x->fn);
        if (c->kept)
        {
            calls_of(c)[has(c)[i].calls.from + k] =
                (CallAt){(uint32_t)(to - c->text) + x->at, x->fn};
        }
    }
}

// ---- the program --------------------------------------------------------------------------------

static uint8_t *pages(size_t n)
{
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#ifdef MAP_NORESERVE
    flags |= MAP_NORESERVE; // (the stacks: a page is given when touched)
#endif
    uint8_t *p = mmap(NULL, n, PROT_READ | PROT_WRITE, flags, -1, 0);
    if (p == MAP_FAILED)
    {
        no_memory();
    }
#ifdef MADV_NOHUGEPAGE
    madvise(p, n, MADV_NOHUGEPAGE); // (a small program must not pay for 2 MB of zeros)
#endif
    return p;
}

static size_t whole_pages(size_t n)
{
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    return (n + page) & ~(page - 1); // (one at least)
}

// A program that dies by a signal (it reads what is not its own) ends as one the C backend made does:
// with status 1, and what it had not written yet is lost.
static void died(int sig)
{
    (void)sig;
    _exit(1);
}

static void makers_end(Cut *c)
{
    for (uint32_t i = 0; i < TEAR_MAX_WORKERS; i++)
    {
        Maker *m = &c->own[i];
        for (Chunk *k = m->chunk, *next; k; k = next)
        {
            next = k->next;
            free(k);
        }
        free(m->code), free(m->calls), free(m->jumps), free(m->place), free(m->is_target);
        *m = (Maker){0};
    }
}

static void signals(void)
{
    static uint8_t stack[1 << 16];
    sigaltstack(&(stack_t){.ss_sp = stack, .ss_size = sizeof(stack)}, NULL);
    struct sigaction s = {.sa_handler = died, .sa_flags = SA_ONSTACK};
    sigemptyset(&s.sa_mask);
    const int all[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE};
    for (size_t i = 0; i < sizeof(all) / sizeof(*all); i++)
    {
        sigaction(all[i], &s, NULL);
    }
}

enum
{
    DEEP = 256 << 20,      // bytes of frames before "the stack is full"
    GROWS = 256 << 20,     // address space for what is added to a program kept open: of code
    GROWS_ONCE = 16 << 20, // ... and of frames
    GROWS_BSS = 64 << 20,  // ... and of module variables
};

// The program's code, where it is to run. NULL: this machine is not covered.
static Cut *cut_make(const MirProgram *p, Tear *tear, int kept, MirCutStats *stats)
{
    static Run run; // (the generated code names its address)
    run = (Run){.prog = p, .bss = pages(whole_pages(p->bss_len + (kept ? (size_t)GROWS_BSS : 0)))};
    run.data = kept ? (uint8_t *)(uintptr_t)p->data : pages(whole_pages(p->data_len));
    if (p->data_init && !kept)
    {
        memcpy(run.data, p->data, p->data_init);
    }
    Cut *c = aligned_alloc(TEAR_LINE, (sizeof(Cut) + TEAR_LINE - 1) & ~(size_t)(TEAR_LINE - 1));
    if (!c)
    {
        no_memory();
    }
    *c = (Cut){.prog = p, .run = &run, .kept = kept, .bss_most = p->bss_len + (size_t)GROWS_BSS};
    // Functions that check nothing are on the stack once each, at most, between two that check.
    for (uint32_t i = 0; i < p->nfuncs; i++)
    {
        c->once += (size_t)frame_size(&p->funcs[i]);
    }
    c->once_most = c->once + (kept ? (size_t)GROWS_ONCE : 0);
    const size_t frames = whole_pages((size_t)DEEP + c->once_most + (1 << 16));
    const size_t returns = 4 * (size_t)DEEP + whole_pages(4 * c->once_most);
    c->stack = (int64_t *)(void *)pages(frames);
    c->calls_end = pages(returns) + returns;
    c->limit = address(c->stack) + DEEP;
    c->piece = grow(NULL, (p->nfuncs + 1) * sizeof(Piece));
    if (kept)
    {
        c->at = region_own(), c->own_of = region_own(), c->calls = region_own();
        run.at = (void **)(void *)c->at.base;
    }
    else
    {
        run.at = grow(NULL, (p->nfuncs + 1) * sizeof(void *));
    }
    tear_run(tear, p->nfuncs, 16, make_job, c);
    ptime_mark("cut: code");
    int bad = 0;
    for (uint32_t i = 0; i < TEAR_MAX_WORKERS; i++)
    {
        bad |= c->own[i].bad;
    }
    size_t len = 0;
    uint32_t ncalls = 0;
    for (uint32_t i = 0; !bad && i < p->nfuncs; i++)
    {
        const Piece *x = &c->piece[i];
        size_t size = ((size_t)x->size + UNIT - 1) & ~(size_t)(UNIT - 1);
        run.at[i] = (void *)(uintptr_t)len;
        if (kept)
        {
            has(c)[i] = (Has){{(uint32_t)(len / UNIT), (uint32_t)(size / UNIT)},
                              {ncalls, x->ncalls},
                              (uint32_t)frame_size(&p->funcs[i]),
                              x->size};
            ncalls += x->ncalls;
        }
        len += size;
    }
    if (bad || len > INT32_MAX - (kept ? (size_t)GROWS : 0)) // (a call reaches 2 GB)
    {
        return NULL;
    }
    c->len = len;
    c->code = (Region){.reserved = whole_pages(len + (kept ? (size_t)GROWS : 0))};
    c->text = pages(c->code.reserved);
    c->code.base = (char *)c->text, c->code.used = len;
    if (kept)
    {
        region_alloc(&c->calls, ncalls * sizeof(CallAt), _Alignof(CallAt));
        c->code_at = (Blocks){.region = &c->code, .origin = c->code.base, .unit = UNIT};
        c->calls_at =
            (Blocks){.region = &c->calls, .origin = c->calls.base, .unit = sizeof(CallAt)};
    }
    for (uint32_t i = 0; i < p->nfuncs; i++)
    {
        run.at[i] = c->text + (uintptr_t)run.at[i];
    }
    ptime_mark("cut: addresses");
    tear_run(tear, p->nfuncs, 64, place_job, c);
    makers_end(c);
    free(c->piece);
    c->piece = NULL;
    if (stats)
    {
        *stats = (MirCutStats){len, p->nfuncs};
    }
    ptime_mark("cut: places");
    return c;
}

// The program runs, in this process. 0: it did, and *status is its own.
static int cut_go(const Cut *c, int *status)
{
    const MirProgram *p = c->prog;
    Run *run = c->run;
    if (mprotect(c->text, c->code.reserved, PROT_READ | PROT_EXEC) != 0)
    {
        return 1;
    }
    run->text = c->text, run->text_end = c->text + c->code.used;
    run->calls_end = (void **)(void *)c->calls_end;
    signals();
    if (p->init != UINT32_MAX)
    {
        cut_enter(run->at[p->init], c->stack, c->calls_end);
    }
    cut_enter(run->at[p->entry], c->stack, c->calls_end);
    *status = (int)c->stack[0];
    flush(run);
    return 0;
}

int mir_cut_run(const MirProgram *p, Tear *tear, int *status, MirCutStats *stats)
{
    const Cut *c = cut_make(p, tear, 0, stats);
    if (!c)
    {
        return 1;
    }
    const char *dump = getenv("MODAL3_CUT_DUMP"); // (for objdump -D -b binary -m i386:x86-64)
    FILE *f = dump ? fopen(dump, "wb") : NULL;
    if (f)
    {
        fwrite(c->text, 1, c->len, f);
        fclose(f);
    }
    if (cut_go(c, status))
    {
        return 1;
    }
    ptime_mark("the program");
    return 0;
}

// ---- a program kept open ------------------------------------------------------------------------

MirCut *mir_cut_open(const MirProgram *p, Tear *tear)
{
    return cut_make(p, tear, 1, NULL);
}

int mir_cut_again(MirCut *c, const uint32_t *fns, uint32_t n, uint32_t *patched)
{
    const MirProgram *p = c->prog;
    Maker *m = &c->own[0];
    *patched = 0;
    if (p->bss_len > c->bss_most || (size_t)p->nfuncs * sizeof(Has) > c->own_of.reserved)
    {
        return 1;
    }
    Region scratch = region_own();
    uint8_t *moved = REGION_NEW(&scratch, uint8_t, p->nfuncs); // (its memory starts zero)
    int any = 0;
    for (uint32_t i = 0; i < n; i++)
    {
        const MirFunc *f = &p->funcs[fns[i]];
        Has *x = &has(c)[fns[i]];
        c->once += (size_t)frame_size(f) - x->frame;
        if (!make(m, c, f) || c->once > c->once_most)
        {
            return 1;
        }
        uint32_t units = (uint32_t)((m->len + UNIT - 1) / UNIT);
        if (x->code.n < units)
        {
            block_give(&c->code_at, x->code);
            if (c->code.used + (size_t)units * UNIT > c->code.reserved)
            {
                return 1;
            }
            x->code = block_take(&c->code_at, units);
            any |= x->size != 0; // (nobody calls yet one that is new)
            moved[fns[i]] = 1;
        }
        x->code = block_trim(&c->code_at, x->code, units);
        uint8_t *to = block_at(&c->code_at, x->code);
        c->run->at[fns[i]] = to;
        memcpy(to, m->code, m->len);
        memset(to + m->len, 0xcc, -m->len & (UNIT - 1));
        for (uint32_t k = 0; k < x->calls.n; k++)
        {
            calls_of(c)[x->calls.from + k].fn = UINT32_MAX;
        }
        block_give(&c->calls_at, x->calls);
        x->calls = m->ncalls ? block_take(&c->calls_at, m->ncalls) : (Block){0};
        for (uint32_t k = 0; k < m->ncalls; k++)
        {
            calls_of(c)[x->calls.from + k] =
                (CallAt){(uint32_t)(to - c->text) + m->calls[k].at, m->calls[k].fn};
        }
        x->frame = (uint32_t)frame_size(f), x->size = (uint32_t)m->len;
    }
    for (uint32_t i = 0; i < n; i++) // (whom they call may have another place by now)
    {
        const Block *x = &has(c)[fns[i]].calls;
        for (uint32_t k = 0; k < x->n; k++)
        {
            const CallAt *at = &calls_of(c)[x->from + k];
            call_put(c, c->text + at->at, at->fn);
        }
    }
    const CallAt *at = calls_of(c), *end = at + c->calls.used / sizeof(CallAt);
    for (; any && at < end; at++)
    {
        if (at->fn != UINT32_MAX && moved[at->fn])
        {
            call_put(c, c->text + at->at, at->fn);
            ++*patched;
        }
    }
    region_end(&scratch);
    return 0;
}

// Its input is empty, and what it leaves behind is only what it wrote and its status.
int mir_cut_go(const MirCut *c)
{
    pid_t child = fork();
    if (child == 0)
    {
        int in = open("/dev/null", O_RDONLY), status = 70;
#ifdef __linux__
        prctl(PR_SET_PDEATHSIG, SIGKILL); // (nobody would wait for it)
#endif
        dup2(in, 0);
        cut_go(c, &status);
        _exit(status & 255);
    }
    int how = 0;
    if (child < 0 || waitpid(child, &how, 0) != child)
    {
        perror("modal3: cannot run the program");
        exit(70);
    }
    return WIFEXITED(how) ? WEXITSTATUS(how) : 1; // (killed by a signal: 1, as v2)
}

uint32_t mir_cut_check(MirCut *c)
{
    Maker *m = &c->own[0];
    for (uint32_t i = 0; i < c->prog->nfuncs; i++)
    {
        const Has *x = &has(c)[i];
        const uint8_t *at = c->run->at[i];
        if (!make(m, c, &c->prog->funcs[i]) || m->len != x->size || m->ncalls != x->calls.n ||
            at != block_at(&c->code_at, x->code))
        {
            return i;
        }
        for (uint32_t k = 0; k < m->ncalls; k++)
        {
            uint32_t by =
                (uint32_t)((const uint8_t *)c->run->at[m->calls[k].fn] - (at + m->calls[k].at + 4));
            memcpy(m->code + m->calls[k].at, &by, 4);
        }
        if (memcmp(at, m->code, m->len) != 0)
        {
            return i;
        }
    }
    return UINT32_MAX;
}

#else

int mir_cut_run(const MirProgram *p, Tear *tear, int *status, MirCutStats *stats)
{
    (void)p, (void)tear, (void)status, (void)stats;
    return 1;
}

MirCut *mir_cut_open(const MirProgram *p, Tear *tear)
{
    (void)p, (void)tear;
    return NULL;
}

int mir_cut_again(MirCut *c, const uint32_t *fns, uint32_t n, uint32_t *patched)
{
    (void)c, (void)fns, (void)n, (void)patched;
    return 1;
}

int mir_cut_go(const MirCut *c)
{
    (void)c;
    return 70;
}

uint32_t mir_cut_check(MirCut *c)
{
    (void)c;
    return UINT32_MAX;
}

#endif
