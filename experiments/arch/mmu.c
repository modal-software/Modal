// mmu.c: what the page tables cost and what they give, on this machine.
//   mmu marks PAGES     the first write to a page after it is protected, by who notices it: a signal
//                       handler or userfaultfd's asynchronous protection; against a card the program marks
//   mmu guard           a[i] with the check, without it, and with 4 GB of address space behind a u32 index
//   mmu drop            giving a region back, four ways, and what a pointer that was kept then reads
#define _GNU_SOURCE
#include <fcntl.h>
#include <linux/userfaultfd.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

typedef uint64_t u64;
enum { PAGE = 4096 };
static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e9 + (double)t.tv_nsec;
}
static void must(int ok, const char *what) { if (!ok) { perror(what); exit(2); } }
static char *pages(size_t n) {
    char *p = mmap(0, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    must(p != MAP_FAILED, "mmap");
    madvise(p, n, MADV_NOHUGEPAGE);
    return p;
}

static char *heap;
static uint8_t *card;
static volatile int faults;
static void on_fault(int s, siginfo_t *i, void *c) {
    (void)s, (void)c;
    char *at = (char *)((uintptr_t)i->si_addr & ~(uintptr_t)(PAGE - 1));
    card[(at - heap) / PAGE] = 1;
    faults++;
    mprotect(at, PAGE, PROT_READ | PROT_WRITE);
}

static void marks(size_t n) {
    double t;
    heap = pages(n * PAGE), card = calloc(n, 1);
    memset(heap, 1, n * PAGE);
    struct sigaction s = {.sa_sigaction = on_fault, .sa_flags = SA_SIGINFO};
    sigaction(SIGSEGV, &s, 0);
    size_t *turn = malloc(n * sizeof *turn);
    for (size_t i = 0; i < n; i++) turn[i] = i;
    for (size_t i = n; i-- > 1;) { size_t j = (size_t)rand() % (i + 1), x = turn[i]; turn[i] = turn[j]; turn[j] = x; }

    t = now();
    must(!mprotect(heap, n * PAGE, PROT_READ), "mprotect");
    double arm = now() - t;
    t = now();
    for (size_t i = 0; i < n; i++) *(volatile u64 *)(heap + turn[i] * PAGE + 64) = i;
    double w = now() - t;
    printf("signal and mprotect:   %7.0f ns for each page first written (%d faults), arming %.0f us\n", w / (double)n, faults, arm / 1e3);

    int u = (int)syscall(SYS_userfaultfd, O_CLOEXEC | UFFD_USER_MODE_ONLY);
    struct uffdio_api api = {.api = UFFD_API, .features = UFFD_FEATURE_WP_ASYNC | UFFD_FEATURE_WP_UNPOPULATED};
    if (u >= 0 && !ioctl(u, UFFDIO_API, &api)) {
        struct uffdio_register r = {.range = {(uintptr_t)heap, n * PAGE}, .mode = UFFDIO_REGISTER_MODE_WP};
        must(!ioctl(u, UFFDIO_REGISTER, &r), "register");
        struct uffdio_writeprotect p = {.range = r.range, .mode = UFFDIO_WRITEPROTECT_MODE_WP};
        t = now();
        must(!ioctl(u, UFFDIO_WRITEPROTECT, &p), "writeprotect");
        arm = now() - t;
        t = now();
        for (size_t i = 0; i < n; i++) *(volatile u64 *)(heap + turn[i] * PAGE + 64) = i;
        w = now() - t;
        printf("userfaultfd, async:    %7.0f ns for each page first written, arming %.0f us\n", w / (double)n, arm / 1e3);
    } else perror("userfaultfd");

    char *plain = pages(n * PAGE);
    memset(plain, 1, n * PAGE);
    enum { TIMES = 200 };
    t = now();
    for (int k = 0; k < TIMES; k++)
        for (size_t i = 0; i < n; i++) *(volatile u64 *)(plain + turn[i] * PAGE + 64) = i;
    double bare = (now() - t) / TIMES / (double)n;
    t = now();
    for (int k = 0; k < TIMES; k++)
        for (size_t i = 0; i < n; i++) { *(volatile u64 *)(plain + turn[i] * PAGE + 64) = i; ((volatile uint8_t *)card)[turn[i]] = 1; }
    double marked = (now() - t) / TIMES / (double)n;
    printf("card in the program:   %7.2f ns for each write (the write alone %.2f ns)\n", marked - bare, bare);
}

__attribute__((noipa)) static u64 checked(const uint32_t *a, u64 len, const uint32_t *ix, u64 n) {
    u64 s = 0;
    for (u64 i = 0; i < n; i++) { uint32_t k = ix[i]; if (k >= len) __builtin_trap(); s += a[k]; __asm__("" : "+r"(s)); }
    return s;
}
__attribute__((noipa)) static u64 bare_of(const uint32_t *a, u64 len, const uint32_t *ix, u64 n) {
    (void)len;
    u64 s = 0;
    for (u64 i = 0; i < n; i++) { uint32_t k = ix[i]; s += a[k]; __asm__("" : "+r"(s)); }
    return s;
}

static void guard(void) {
    enum { LEN = 4096, N = 1 << 14, TIMES = 4000 };
    size_t room = ((size_t)1 << 32) * 4;  // every u32 index of a u32
    double t = now();
    char *p = mmap(0, room, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    must(p != MAP_FAILED, "16 GB");
    must(!mprotect(p, LEN * 4, PROT_READ | PROT_WRITE), "open");
    double made = now() - t;
    uint32_t *a = (uint32_t *)(void *)p, *ix = malloc(N * 4);
    for (int i = 0; i < LEN; i++) a[i] = (uint32_t)i;
    for (int i = 0; i < N; i++) ix[i] = (uint32_t)rand() % LEN;
    u64 s = 0;
    double c = 1e9, b = 1e9;
    for (int r = 0; r < 5; r++) {
        t = now(); for (int k = 0; k < TIMES; k++) s += checked(a, LEN, ix, N);
        double x = (now() - t) / TIMES / N; c = x < c ? x : c;
        t = now(); for (int k = 0; k < TIMES; k++) s += bare_of(a, LEN, ix, N);
        x = (now() - t) / TIMES / N; b = x < b ? x : b;
    }
    printf("a[i] checked %.3f ns, not checked (16 GB of PROT_NONE behind it) %.3f ns; the space itself %.1f us (%lu)\n", c, b, made / 1e3, s & 1);
}

#ifndef MADV_GUARD_INSTALL
#define MADV_GUARD_INSTALL 102  // Linux 6.13: the pages go back to the system and the place stays dead
#endif
static int maps(void) {
    FILE *f = fopen("/proc/self/maps", "r");
    int n = 0;
    for (int c; (c = getc(f)) != EOF;) n += c == '\n';
    fclose(f);
    return n;
}
static size_t resident(const char *p, size_t n) {
    unsigned char v[1024];
    size_t in = 0;
    if (mincore((void *)(uintptr_t)p, n, v)) return n;
    for (size_t i = 0; i < n / PAGE; i++) in += v[i] & 1;
    return in * PAGE;
}
static sigjmp_buf out;
static void stale(int s) { siglongjmp(out, s); }

// Four ways to give a region back: the time, whether its memory went back to the system, and what a
// pointer that was kept reads afterwards, once another region was asked for.
static void drop(void) {
    static const char *const names[] = {"munmap", "DONTNEED", "DONTNEED+PROT_NONE", "GUARD_INSTALL"};
    size_t sizes[] = {16 << 10, 256 << 10, 4 << 20};
    enum { TIMES = 400 };
    signal(SIGSEGV, stale);
    for (int way = 0; way < 4; way++) {
        printf("%-19s", names[way]);
        for (int z = 0; z < 3; z++) {
            size_t n = sizes[z], left = 0;
            double t = 0;
            volatile int other = 0, zero = 0, stopped = 0;
            int before = maps();
            static char *kept[TIMES];
            for (volatile int k = 0; k < TIMES; k++) {
                char *a = pages(n);
                memset(a, 'a', n);
                double t0 = now();
                int bad = way == 0 ? munmap(a, n) : way == 3 ? madvise(a, n, MADV_GUARD_INSTALL)
                          : madvise(a, n, MADV_DONTNEED) || (way == 2 && mprotect(a, n, PROT_NONE));
                t += now() - t0;
                must(!bad, names[way]);
                if (way) left += resident(a, n);
                char *b = pages(n);
                memset(b, 'b', n);
                if (sigsetjmp(out, 1)) stopped++;
                else { char c = *(volatile char *)a; other += c == 'b'; zero += !c; }
                munmap(b, n);
                kept[k] = a;
            }
            int more = maps() - before;
            for (int k = 0; way && k < TIMES; k++) munmap(kept[k], n);
            printf(" | %4zu KB %6.1f us, left %zu B, stale read: next region's %d, zero %d, stopped %d; %d maps more",
                   n >> 10, t / TIMES / 1e3, left / TIMES, other, zero, stopped, more);
        }
        printf("\n");
    }
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    if (!strcmp(argv[1], "marks")) marks(argc > 2 ? strtoull(argv[2], 0, 10) : 16384);
    if (!strcmp(argv[1], "guard")) guard();
    if (!strcmp(argv[1], "drop")) drop();
}
