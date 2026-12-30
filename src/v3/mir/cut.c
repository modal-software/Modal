// cut.c (v3): the cut. The program's MIR becomes machine code in memory and runs there: no C, no
// assembler, no linker, no file (docs/v3.md §4, stage 5).
//
// All of it is jobs of the engine, in two rounds:
//   1. a job makes the code of one function, in its worker's memory. It does not know where the
//      function will be, so it notes each call: where the field is, and whom it calls;
//   2. the sizes are added up (that is all one core does alone), and a job copies each function to
//      its place and fills in its calls: of another function, or of what does for the code what it
//      does not do itself, which is reached by the first bytes of the text (stubs_put).
//
// Of a program kept open (serve.c), the code and where it calls stay: a function that changed is
// made again and goes to its place, or, when it is too long for it, to another one, and then the
// calls of it are filled in again. It runs in a process of its own, so that no run finds what
// another one wrote.
//
// What the code of a function is, its frame and its registers, is x64.c's. Here is the program
// around it: what the code calls to do what it does not do itself, and where every function goes.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "v3/base/blocks.h"
#include "v3/base/ptime.h"
#include "v3/mir/mir.h"
#include "v3/mir/pieces.h"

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
// (its result is left in f[0])
void cut_enter(void *code, int64_t *f, void *stack);
// The same from a help, on the stack it is on.
void cut_put(int64_t *f, void *code);
#ifdef __APPLE__
#define SYM(n) "_" #n
#else
#define SYM(n) #n
#endif
__asm__(".text\n.globl " SYM(cut_resume) "\n" SYM(
    cut_resume) ":\n"
                "movq %rdi, %rsp\nmovq %rsi, %rdx\npopq %rcx\njmpq *%rcx\n"
                ".globl " SYM(cut_enter) "\n" SYM(
                    cut_enter) ":\n"
                               "pushq %rbp\npushq %rbx\npushq %r12\npushq %r13\npushq %r14\npushq "
                               "%r15\n"
                               "movq %rsp, %rax\nmovq %rdx, %rsp\npushq %rax\nsubq $8, %rsp\n"
                               "movq %rdi, %rax\nmovq %rsi, %rdi\ncallq *%rax\nmovq %rax, (%rdi)\n"
                               "addq $8, %rsp\npopq %rsp\n"
                               "popq %r15\npopq %r14\npopq %r13\npopq %r12\npopq %rbx\npopq "
                               "%rbp\nretq\n"
                               ".globl " SYM(cut_put) "\n" SYM(
                                   cut_put) ":\n"
                                            "pushq %rbp\npushq %rbx\npushq %r12\npushq %r13\npushq "
                                            "%r14\npushq %r15\n"
                                            "movq %rsi, %rax\nmovq 8(%rdi), %rsi\nmovq 16(%rdi), "
                                            "%r8\n" // (x64.c, machine)
                                            "callq *%rax\n"
                                            "popq %r15\npopq %r14\npopq %r13\npopq %r12\npopq "
                                            "%rbx\npopq %rbp\nretq\n");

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

// What the generated code calls, by a stub: always (the run, the value of a, that of b or a number,
// k, and the end of the caller's frame, where the arguments since the last call are, from the
// second word on).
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
            if (!mir_is_call(op) && !mir_is_sink(op))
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

// The function whose code has `at` (NULL or outside: UINT32_MAX).
static uint32_t whose(const Run *r, const uint32_t *turn, const uint8_t *at)
{
    if (at < r->text || at >= r->text_end)
    {
        return UINT32_MAX;
    }
    uint32_t lo = 0, hi = r->prog->nfuncs;
    while (hi - lo > 1)
    {
        uint32_t mid = lo + (hi - lo) / 2;
        *(at < (const uint8_t *)r->at[turn[mid]] ? &hi : &lo) = mid;
    }
    return turn[lo];
}

// The stack is full. The function named is the one of the recursion (docs/issues.md, PERF-13), not
// a leaf below it where the stack ended: the nearest one on the stack that recurs. A place a call
// returns to says two: the one called there, that may have gone on in another as its last thing and
// is nowhere else, and the one that called.
static int64_t help_stack(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    const MirProgram *p = r->prog;
    const uint32_t *turn = by_place(r);
    uint32_t last = UINT32_MAX;
    for (void **at = __builtin_frame_address(0); at < r->calls_end; at++)
    {
        const uint8_t *code = *at;
        if (code < r->text + 5 || code >= r->text_end)
        {
            continue; // (not an address a call returns to)
        }
        int32_t by;
        memcpy(&by, code - 4, 4);
        const uint32_t two[] = {code[-5] == 0xe8 ? whose(r, turn, code + by) : UINT32_MAX,
                                whose(r, turn, code)};
        for (int n = 0; n < 2; n++)
        {
            if (two[n] == last || two[n] == UINT32_MAX)
            {
                continue;
            }
            last = two[n];
            const MirFunc *f = &p->funcs[last];
            for (uint32_t pc = recurs(p, last) ? 0 : f->len; pc < f->len; pc++)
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

// The program's own `out`: the function whose code is at k is given each byte.
static void sink(int64_t out, int64_t k, const uint8_t *p, uint64_t n, int64_t *next)
{
    for (uint64_t i = 0; i < n; i++)
    {
        next[1] = out;
        next[2] = p[i];
        cut_put(next, (void *)(uintptr_t)k);
    }
}

static int64_t help_sk_ch(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    (void)r;
    uint8_t c = (uint8_t)b;
    sink(a, k, &c, 1, next);
    return 0;
}

static int64_t help_sk_uint(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    (void)r;
    uint8_t t[24];
    uint32_t i = digits(t, (uint64_t)b);
    sink(a, k, t + i, 24 - i, next);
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
    (void)r;
    sink(a, k, (const uint8_t *)(b ? "true" : "false"), b ? 4 : 5, next);
    return 0;
}

static int64_t help_sk_str(Run *r, int64_t a, int64_t b, int64_t k, int64_t *next)
{
    (void)r;
    const uint64_t *s = (const uint64_t *)(uintptr_t)b;
    sink(a, k, (const uint8_t *)(uintptr_t)s[0], s[1], next);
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

typedef struct MirCut Cut;
struct MirCut
{
    const MirProgram *prog;
    Run *run;
    X64Program with; // what every function's code is made with
    uint8_t help[MIR__COUNT];
    uint32_t stub[MIR__COUNT]; // where each is called, in `map`
    const Piece *piece;
    X64 *again;          // what makes the functions that change
    uint8_t *map, *text; // the stubs, and after them where the program is to be
    int64_t *stack;      // the frames, and from the other end the hardware's
    size_t len;
    // of a program kept open:
    int kept;
    size_t once, once_most, bss_most; // the frames of all, one of each; what there is room for
    Region code, calls, at,
        own_of; // tables: the code, its calls, and by function its place and what it has
    Blocks code_at, calls_at;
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

static X64Call *calls_of(const Cut *c)
{
    return (X64Call *)(void *)c->calls.base;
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

static uint64_t address(const void *p)
{
    return (uint64_t)(uintptr_t)p;
}

static uint32_t call_by(const Cut *c, const uint8_t *field, uint32_t fn)
{
    const uint8_t *to = fn & X64_HELP ? c->map + c->stub[fn & ~X64_HELP] : c->run->at[fn];
    return (uint32_t)(to - (field + 4));
}

static void call_put(const Cut *c, uint8_t *field, uint32_t fn)
{
    const uint32_t by = call_by(c, field, fn);
    memcpy(field, &by, 4);
}

static uint8_t *put(uint8_t *to, const void *bytes, size_t n)
{
    memcpy(to, bytes, n);
    return to + n;
}

// Where the code calls what is C: for each instruction, who does it goes in rax, and what is the
// same for all of them follows (x64.h, X64_HELP). A stop with no pairs says so.
static void stubs_put(Cut *c)
{
    static const uint8_t none[] = {0x31, 0xd2}, start[] = {0x49, 0x89, 0xf8, 0x57, 0x55, 0x48,
                                                           0x89, 0xe5, 0x48, 0x83, 0xe4, 0xf0},
                         end[] = {0xff, 0xd0, 0x48, 0x89, 0xec, 0x5d, 0x5f, 0xc3};
    const uint8_t rdi[] = {0x48, 0xbf}, rax[] = {0x48, 0xb8}; // mov, and 8 bytes
    uint8_t *to = c->map;
    const uint64_t run = address(c->run);
    to = put(to, start,
             sizeof(start)); // mov r8, rdi; push rdi; push rbp; mov rbp, rsp; and rsp, -16
    to = put(put(to, rdi, 2), &run, 8);
    to = put(to, end, sizeof(end)); // call rax; mov rsp, rbp; pop rbp; pop rdi; ret
    for (uint32_t op = 0; op < MIR__COUNT; op++)
    {
        if (!helps[op])
        {
            continue;
        }
        uint64_t who;
        memcpy(&who, &helps[op], sizeof(who));
        c->stub[op] = (uint32_t)(to - c->map);
        to = op == MIR_trap || op == MIR_hold || op == MIR_stack ? put(to, none, 2) : to;
        to = put(put(to, rax, 2), &who, 8);
        const int32_t by = (int32_t)(c->map - (to + 5));
        *to++ = 0xe9;
        to = put(to, &by, 4);
    }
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
        const X64Call *x = &p->calls[k];
        call_put(c, to + x->at, x->fn);
        if (c->kept)
        {
            calls_of(c)[has(c)[i].calls.from + k] =
                (X64Call){(uint32_t)(to - c->text) + x->at, x->fn};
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
    STUBS = 512,           // bytes in front of the code
    LOW = 1 << 20,         // what is left of the stack when it is full, for the C that is called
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
    // Functions that check nothing are on the stack once each, at most, between two that check; and
    // so are, all along it, those that no recursion goes by.
    for (uint32_t i = 0; i < p->nfuncs; i++)
    {
        c->once += x64_frame_most(&p->funcs[i]);
    }
    c->once_most = c->once + (kept ? (size_t)GROWS_ONCE : 0);
    const size_t margin = c->once_most + LOW;
    const size_t stack = whole_pages(p->stack + c->once_most + margin);
    if (margin > INT32_MAX)
    {
        return NULL;
    }
    c->stack = (int64_t *)(void *)pages(stack);
    for (uint32_t op = 0; op < MIR__COUNT; op++)
    {
        c->help[op] = helps[op] != NULL;
    }
    c->with = (X64Program){.run = &run,
                           .boundary = offsetof(Run, boundary),
                           .keep = offsetof(Run, keep),
                           .margin = (int32_t)margin,
                           .data = address(run.data),
                           .bss = address(run.bss),
                           .help = c->help,
                           .poison = getenv("MODAL3_CUT_POISON") != NULL,
                           .plain = getenv("MODAL3_CUT_PLAIN") != NULL};
    if (kept)
    {
        c->at = region_own(), c->own_of = region_own(), c->calls = region_own();
        run.at = (void **)(void *)c->at.base;
    }
    else
    {
        run.at = grow(NULL, (p->nfuncs + 1) * sizeof(void *));
    }
    Pieces *made = pieces_make(&c->with, p, tear);
    ptime_mark("cut: code");
    if (!made)
    {
        return NULL;
    }
    c->piece = pieces_of(made);
    size_t len = 0;
    uint32_t ncalls = 0;
    for (uint32_t i = 0; i < p->nfuncs; i++)
    {
        const Piece *x = &c->piece[i];
        size_t size = ((size_t)x->size + UNIT - 1) & ~(size_t)(UNIT - 1);
        run.at[i] = (void *)(uintptr_t)len;
        if (kept)
        {
            has(c)[i] = (Has){{(uint32_t)(len / UNIT), (uint32_t)(size / UNIT)},
                              {ncalls, x->ncalls},
                              (uint32_t)x64_frame_most(&p->funcs[i]),
                              x->size};
            ncalls += x->ncalls;
        }
        len += size;
    }
    if (len > INT32_MAX - (kept ? (size_t)GROWS : 0)) // (a call reaches 2 GB)
    {
        return NULL;
    }
    c->len = len;
    c->code = (Region){.reserved = whole_pages(STUBS + len + (kept ? (size_t)GROWS : 0)) - STUBS};
    c->map = pages(STUBS + c->code.reserved);
    c->text = c->map + STUBS;
    stubs_put(c);
    c->code.base = (char *)c->text, c->code.used = len;
    if (kept)
    {
        region_alloc(&c->calls, ncalls * sizeof(X64Call), _Alignof(X64Call));
        c->code_at = (Blocks){.region = &c->code, .origin = c->code.base, .unit = UNIT};
        c->calls_at =
            (Blocks){.region = &c->calls, .origin = c->calls.base, .unit = sizeof(X64Call)};
    }
    for (uint32_t i = 0; i < p->nfuncs; i++)
    {
        run.at[i] = c->text + (uintptr_t)run.at[i];
    }
    ptime_mark("cut: addresses");
    tear_run(tear, p->nfuncs, 64, place_job, c);
    pieces_end(made);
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
    if (mprotect(c->map, STUBS + c->code.reserved, PROT_READ | PROT_EXEC) != 0)
    {
        return 1;
    }
    run->text = c->text, run->text_end = c->text + c->code.used;
    // (A program kept open has room for more; what a recursion may take is the same in both.)
    const size_t taken = (size_t)p->stack + c->once + (size_t)c->with.margin;
    void *calls_end = (uint8_t *)c->stack + (taken + 15) / 16 * 16;
    run->calls_end = calls_end;
    signals();
    if (p->init != UINT32_MAX)
    {
        cut_enter(run->at[p->init], c->stack, calls_end);
    }
    cut_enter(run->at[p->entry], c->stack, calls_end);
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
    X64 **with = &c->again;
    X64Made made, *m = &made;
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
        c->once += x64_frame_most(f) - x->frame;
        if (!x64_make(with, &c->with, f, fns[i], m) || c->once > c->once_most)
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
                (X64Call){(uint32_t)(to - c->text) + m->calls[k].at, m->calls[k].fn};
        }
        x->frame = (uint32_t)x64_frame_most(f), x->size = (uint32_t)m->len;
    }
    for (uint32_t i = 0; i < n; i++) // (whom they call may have another place by now)
    {
        const Block *x = &has(c)[fns[i]].calls;
        for (uint32_t k = 0; k < x->n; k++)
        {
            const X64Call *at = &calls_of(c)[x->from + k];
            call_put(c, c->text + at->at, at->fn);
        }
    }
    const X64Call *at = calls_of(c), *end = at + c->calls.used / sizeof(X64Call);
    for (; any && at < end; at++)
    {
        if (!(at->fn & X64_HELP) && moved[at->fn]) // (nor one that was given back)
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
    X64 **with = &c->again;
    X64Made made, *m = &made;
    for (uint32_t i = 0; i < c->prog->nfuncs; i++)
    {
        const Has *x = &has(c)[i];
        const uint8_t *at = c->run->at[i];
        if (!x64_make(with, &c->with, &c->prog->funcs[i], i, m) || m->len != x->size ||
            m->ncalls != x->calls.n || at != block_at(&c->code_at, x->code))
        {
            return i;
        }
        for (uint32_t k = 0; k < m->ncalls; k++)
        {
            const uint32_t by = call_by(c, at + m->calls[k].at, m->calls[k].fn);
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
