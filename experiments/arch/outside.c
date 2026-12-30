// outside.c: a program that is improved from outside while it runs. The parent holds the code in a
// memfd it can write; the child has the same pages mapped to be read and run only, the file is sealed
// against any other writing view, and the child gives up the right to make writable code (MDWE).
//
//   outside flip SECONDS     the parent rewrites an aligned call field as fast as it can while the
//                            child runs through it; every turn has to add one, whichever it called
//   outside split SECONDS    the same with the field across a cache line (why it has to be aligned)
//   outside delay TIMES      from the parent's store to the first run of the new target in the child
//   outside weave MODE       MODE slow, fast: one version all the way; outside: the parent takes
//                            samples of the child with the processor's clock, finds the function that
//                            is running, and points the call to the version with the body in its place
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/perf_event.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef F_SEAL_FUTURE_WRITE
#define F_SEAL_FUTURE_WRITE 0x0010
#endif
#ifndef PR_SET_MDWE
#define PR_SET_MDWE 65
#endif

typedef uint64_t u64;
typedef uint8_t u8;
#define WOVEN __attribute__((section("woven"), noinline, noclone, used))
#define SIZE (1 << 20)
extern u8 __start_woven[], __stop_woven[];

typedef struct { volatile u64 seen, go, turns, sum, out; } Shared;

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

// the two versions of the work: with the call, and with the callee's body in its place
WOVEN static u64 mix(u64 a, u64 b) { return a > b ? a - b : b * 3 + a; }
WOVEN static u64 slow(u64 n, u64 t) {
    volatile u64 u = t | 7, v = 11;  // volatile: every value goes through the frame, as in modal3 today
    for (u64 i = 0; i < n; i++) { t += mix(u, v) + 16; u += 7; v += 11 + t / 8; }
    return t;
}
WOVEN static u64 fast(u64 n, u64 t) {
    u64 u = t | 7, v = 11;
    for (u64 i = 0; i < n; i++) { t += (u > v ? u - v : v * 3 + u) + 16; u += 7; v += 11 + t / 8; }
    return t;
}

// chunk(times, n): calls through one field, which starts at `slow`; the field is aligned to 4
__asm__(".pushsection woven,\"ax\",@progbits\n.p2align 6\n.globl chunk\nchunk:\n"
        "  push %rbx\n  push %r12\n  push %r13\n  mov %rdi,%rbx\n  mov %rsi,%r12\n  xor %r13d,%r13d\n"
        "1: mov %r12,%rdi\n  mov %r13,%rsi\n"
        "  .p2align 2\n  nop\n  nop\n  nop\n.byte 0xe8\n.globl chunk_field\nchunk_field: .long slow - . - 4\n"
        "  mov %rax,%r13\n  dec %rbx\n  jnz 1b\n  mov %r13,%rax\n  pop %r13\n  pop %r12\n  pop %rbx\n  ret\n"
        ".popsection\n");
extern u64 chunk(u64, u64);
extern u8 chunk_field[];

static void must(int ok, const char *what) { if (!ok) { perror(what); exit(2); } }

static int fd;
static u8 *writer;  // the parent's view
static Shared *sh;

static void open_code(void) {
    fd = memfd_create("woven", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    must(fd >= 0 && !ftruncate(fd, SIZE), "memfd");
    writer = mmap(0, SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    must(writer != MAP_FAILED, "writer");
    must(!madvise(writer, SIZE, MADV_DONTFORK), "dontfork");
    must(!fcntl(fd, F_ADD_SEALS, F_SEAL_FUTURE_WRITE | F_SEAL_SHRINK | F_SEAL_GROW), "seal");
    sh = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
}

static u8 *runner(void) {  // in the child
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    must(!prctl(PR_SET_MDWE, 1, 0, 0, 0), "mdwe");
    u8 *x = mmap(0, SIZE, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
    must(x != MAP_FAILED, "runner");
    must(mmap(0, SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) == MAP_FAILED, "a second writing view opened");
    must(mprotect(x, SIZE, PROT_READ | PROT_WRITE | PROT_EXEC) != 0, "the code became writable");
    return x;
}

static void put32(u8 *at, int64_t v) { *(volatile int32_t *)at = (int32_t)v; }

// loop at 0: call field at `f`; two targets that both add one to rax. Their places differ in the low
// half of the field and in the high half, so a field half written leads to neither (int3: a signal)
static void flip(double seconds, int split) {
    enum { ONE = 0x1100, TWO = 0x52334 };
    u8 *c = writer;
    memset(c, 0xcc, SIZE);
    int f = split ? 64 - 2 : 64;  // the field's first byte
    int top = f - 1;
    // start: xor eax,eax; jmp top
    c[0] = 0x31; c[1] = 0xc0; c[2] = 0xe9; put32(c + 3, top - 7);
    c[top] = 0xe8; memcpy(c + f, &(int32_t){ONE - f - 4}, 4);
    u8 *q = c + f + 4;
    *q++ = 0x48; *q++ = 0xff; *q++ = 0xcf;                    // dec rdi
    *q++ = 0x0f; *q++ = 0x85; { int32_t d = (int32_t)(c + top - (q + 4)); memcpy(q, &d, 4); q += 4; }
    *q++ = 0xc3;
    memcpy(c + ONE, "\x48\xff\xc0\xc3", 4);                    // inc rax; ret
    memcpy(c + TWO, "\x48\x83\xc0\x01\xc3", 5);                // add rax,1; ret
    pid_t p = fork();
    if (!p) {
        u64 (*loop)(u64) = (u64 (*)(u64))(void *)runner();
        sh->go = 1;
        while (!sh->seen) { u64 n = 1000000; sh->sum += loop(n); sh->turns += n; }
        _exit(0);
    }
    while (!sh->go) usleep(100);
    double t0 = now();
    u64 writes = 0;
    int st = 0, dead = 0;
    while (now() - t0 < seconds * 1e3 && !dead) {
        for (int i = 0; i < 1000; i++) {
            put32(c + f, TWO - f - 4);
            for (int k = 0; k < 20; k++) __asm__ volatile("pause");
            put32(c + f, ONE - f - 4);
            for (int k = 0; k < 20; k++) __asm__ volatile("pause");
            writes += 2;
        }
        dead = waitpid(p, &st, WNOHANG) == p;
    }
    sh->seen = 1;
    if (!dead) waitpid(p, &st, 0);
    printf("%s: %lu writes, %lu turns, %s, child %s %d\n", split ? "across a line" : "aligned", writes, sh->turns,
           sh->sum == sh->turns ? "every turn added one" : "WRONG SUM", WIFSIGNALED(st) ? "died of signal" : "left with",
           WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st));
}

static int by_value(const void *a, const void *b) { double x = *(double *)a, y = *(double *)b; return (x > y) - (x < y); }

// target ONE: ret; target TWO: mov [rsi],rdi-not-zero ; ret
static void delay(int times) {
    enum { ONE = 0x1100, TWO = 0x2300 };
    u8 *c = writer;
    memset(c, 0xcc, SIZE);
    int f = 64;
    c[f - 1] = 0xe8; put32(c + f, ONE - f - 4);
    c[f + 4] = 0xeb; c[f + 5] = (u8)-7;                        // jmp to the call
    c[ONE] = 0xc3;
    memcpy(c + TWO, "\x48\xc7\x06\x01\x00\x00\x00\xc3", 8);    // mov qword [rsi],1; ret
    pid_t p = fork();
    if (!p) {
        u8 *x = runner();
        sh->go = 1;
        ((void (*)(u64, volatile u64 *))(void *)(x + f - 1))(0, &sh->seen);
        _exit(0);
    }
    while (!sh->go) usleep(100);
    double *t = malloc(sizeof(double) * (size_t)times);
    for (int i = 0; i < times; i++) {
        put32(c + f, ONE - f - 4);
        usleep(50);
        sh->seen = 0;
        double t0 = now();
        put32(c + f, TWO - f - 4);
        while (!sh->seen) __asm__ volatile("pause");
        t[i] = (now() - t0) * 1e3;
    }
    kill(p, SIGKILL); waitpid(p, 0, 0);
    qsort(t, (size_t)times, sizeof *t, by_value);
    printf("from the store to the new target running: median %.2f us, 99%% %.2f us, most %.2f us (%d times)\n",
           t[times / 2], t[times * 99 / 100], t[times - 1], times);
}

static int sampler(pid_t p, u64 hz, struct perf_event_mmap_page **ring) {
    struct perf_event_attr a = { .size = sizeof a, .type = PERF_TYPE_HARDWARE, .config = PERF_COUNT_HW_CPU_CYCLES,
        .freq = 1, .sample_freq = hz, .sample_type = PERF_SAMPLE_IP, .exclude_kernel = 1, .exclude_hv = 1,
        .watermark = 0, .wakeup_events = 1 };
    int e = (int)syscall(SYS_perf_event_open, &a, p, -1, -1, PERF_FLAG_FD_CLOEXEC);
    if (e < 0) { a.type = PERF_TYPE_SOFTWARE; a.config = PERF_COUNT_SW_TASK_CLOCK;
                 e = (int)syscall(SYS_perf_event_open, &a, p, -1, -1, PERF_FLAG_FD_CLOEXEC); printf("(software clock) "); }
    must(e >= 0, "perf_event_open");
    *ring = mmap(0, 9 * 4096, PROT_READ | PROT_WRITE, MAP_SHARED, e, 0);
    must(*ring != MAP_FAILED, "ring");
    return e;
}

static void weave(const char *mode, u64 hz) {
    size_t len = (size_t)(__stop_woven - __start_woven);
    memcpy(writer, __start_woven, len);
    u8 *field = writer + (chunk_field - __start_woven);
    int64_t to_fast = (int64_t)((u8 *)fast - chunk_field) - 4;
    if (!strcmp(mode, "fast")) put32(field, to_fast);
    if ((uintptr_t)field % 4) { printf("the field is not aligned\n"); exit(2); }
    enum { TIMES = 400, TURNS = 500000 };
    pid_t p = fork();
    if (!p) {
        u8 *x = runner();
        u64 (*go)(u64, u64) = (u64 (*)(u64, u64))(void *)(x + ((u8 *)chunk - __start_woven));
        sh->seen = (u64)(uintptr_t)x;
        while (!sh->go) usleep(50);
        double t0 = now();
        sh->out = go(TIMES, TURNS);
        sh->turns = (u64)((now() - t0) * 1e3);
        _exit(0);
    }
    while (!sh->seen) usleep(50);
    double found = 0, t0;
    u64 samples = 0;
    if (!strcmp(mode, "outside") || !strcmp(mode, "watch")) {
        struct perf_event_mmap_page *r;
        int e = sampler(p, hz, &r);
        u8 *data = (u8 *)r + 4096;
        u64 tail = 0, in_slow = 0;
        u64 lo = sh->seen + (u64)((u8 *)mix - __start_woven), hi = sh->seen + (u64)((u8 *)fast - __start_woven);
        sh->go = 1; t0 = now();
        while (waitpid(p, 0, WNOHANG) != p) {
            struct pollfd w = { e, POLLIN, 0 };
            poll(&w, 1, 20);
            u64 head = __atomic_load_n(&r->data_head, __ATOMIC_ACQUIRE);
            while (tail < head) {
                struct perf_event_header *h = (void *)(data + tail % (8 * 4096));
                u64 ip = *(u64 *)(data + (tail + sizeof *h) % (8 * 4096));
                if (h->type == PERF_RECORD_SAMPLE) { samples++; in_slow += ip >= lo && ip < hi; }
                tail += h->size;
            }
            __atomic_store_n(&r->data_tail, tail, __ATOMIC_RELEASE);
            if (!found && in_slow >= 8 && !strcmp(mode, "outside")) { put32(field, to_fast); found = now() - t0; ioctl(e, PERF_EVENT_IOC_DISABLE, 0); }
        }
    } else { sh->go = 1; waitpid(p, 0, 0); }
    printf("%-8s %7.1f ms  result %lu", mode, (double)sh->turns / 1e3, sh->out);
    if (samples) printf("  samples %lu", samples);
    if (found) printf("  call changed at %.2f ms", found);
    printf("\n");
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    open_code();
    if (!strcmp(argv[1], "flip")) flip(atof(argv[2]), 0);
    if (!strcmp(argv[1], "split")) flip(atof(argv[2]), 1);
    if (!strcmp(argv[1], "delay")) delay(atoi(argv[2]));
    if (!strcmp(argv[1], "weave")) weave(argv[2], argc > 3 ? strtoull(argv[3], 0, 10) : 4000);
}
