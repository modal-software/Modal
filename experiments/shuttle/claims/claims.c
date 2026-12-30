#define _GNU_SOURCE
// The owner's proposal of 28/12 (five ideas), each doubtful point measured on its own.
//   gcc -O2 -std=gnu2x -pthread claims.c -o claims
//   ./claims text FILE    an editor lost track of the file: find what changed
//   ./claims region       a short-lived block: stack, region used again, malloc, pages of the system
//   ./claims divide       a divisor known only when the program runs
//   ./claims seal         may a page that was written become executable?
//   ./claims chain        map, map, fold: three loops, one, one in lanes, and in four threads
#include <errno.h>
#include <immintrin.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <time.h>
#include <unistd.h>
#ifndef PR_SET_MDWE
#define PR_SET_MDWE 65
#define PR_MDWE_REFUSE_EXEC_GAIN 1
#endif
typedef uint64_t u64;
typedef uint32_t u32;
typedef unsigned char u8;

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3; // us
}
#define BEST(n, out, ...)                                                                          \
    do {                                                                                           \
        out = 1e30;                                                                                \
        for (int r_ = 0; r_ < (n); r_++) {                                                         \
            double t_ = now();                                                                     \
            __VA_ARGS__;                                                                           \
            t_ = now() - t_;                                                                       \
            if (t_ < out) out = t_;                                                                \
        }                                                                                          \
    } while (0)
#define KEEP(x) __asm__ volatile("" : : "r,m"(x) : "memory")

// ---- text ----
static u64 mix(u64 a, u64 b) {
    __uint128_t m = (__uint128_t)a * b;
    return (u64)m ^ (u64)(m >> 64);
}
static u64 hash64(const u8 *p) { // wyhash's step over one block of 64 bytes
    u64 w[8], h = 0xa0761d6478bd642full;
    memcpy(w, p, 64);
    for (int i = 0; i < 8; i += 2) h = mix(w[i] ^ h, w[i + 1] ^ 0xe7037ed1a0b428dbull);
    return h;
}
static void hash_all(const u8 *p, size_t blocks, u64 *out) {
    for (size_t i = 0; i < blocks; i++) out[i] = hash64(p + i * 64);
}
static void ends(const u8 *a, size_t na, const u8 *b, size_t nb, size_t *head, size_t *tail) {
    size_t n = na < nb ? na : nb, i = 0, j = 0;
    while (i + 64 <= n && !memcmp(a + i, b + i, 64)) i += 64;
    while (i < n && a[i] == b[i]) i++;
    while (j + 64 <= n - i && !memcmp(a + na - j - 64, b + nb - j - 64, 64)) j += 64;
    while (j < n - i && a[na - j - 1] == b[nb - j - 1]) j++;
    *head = i, *tail = j;
}
static int text(const char *file) {
    FILE *f = fopen(file, "rb");
    if (!f) return perror(file), 1;
    fseek(f, 0, SEEK_END);
    size_t n = (size_t)ftell(f);
    rewind(f);
    u8 *old = calloc(1, n + 256), *new = calloc(1, n + 256);
    if (fread(old, 1, n, f) != n) return 1;
    fclose(f);
    u64 *ho = malloc((n / 64 + 4) * 8), *hn = malloc((n / 64 + 4) * 8);
    hash_all(old, (n + 63) / 64, ho);
    printf("%zu bytes; the hashes of its blocks take %zu\n", n, (n + 63) / 64 * 8);
    struct { const char *name; int grow; } kinds[] = {{"a digit changed", 0}, {"one byte put in the middle", 1}};
    for (int k = 0; k < 2; k++) {
        size_t at = n / 2, m = n + (size_t)kinds[k].grow;
        memcpy(new, old, at);
        memcpy(new + at + kinds[k].grow, old + at, n - at);
        new[at] = '#';
        double th, te;
        size_t head = 0, tail = 0, bad = 0;
        BEST(30, th, { hash_all(new, (m + 63) / 64, hn); KEEP(hn); });
        for (size_t i = 0; i < (m + 63) / 64; i++) bad += hn[i] != ho[i];
        BEST(30, te, { ends(old, n, new, m, &head, &tail); KEEP(head); });
        printf("  %-28s blocks of 64: %7.1f us, %zu of %zu blocks differ | from both ends: %7.1f us, %zu bytes differ\n",
               kinds[k].name, th, bad, (m + 63) / 64, te, m - head - tail);
    }
    return 0;
}

// ---- region ----
__attribute__((noinline)) static u64 use(u8 *p, size_t n) { // writes a word every 64 bytes
    for (size_t i = 0; i + 8 <= n; i += 64) *(u64 *)(p + i) = i;
    KEEP(p);
    return p[n / 2];
}
__attribute__((noinline)) static u64 on_stack(size_t n) {
    u8 b[n];
    return use(b, n);
}
static int region(void) {
    static u8 kept[1 << 20];
    printf("ns to take a block, write a word in every 64 bytes, and give it back (between brackets, without the writes)\n");
    printf("%10s %18s %18s %18s %18s\n", "bytes", "stack", "region used again", "malloc", "mmap + munmap");
    size_t sizes[] = {256, 4096, 65536, 262144};
    for (int s = 0; s < 4; s++) {
        size_t n = sizes[s];
        int turns = n > 9999 ? 2000 : 20000;
        volatile u64 sink = 0;
        double base, t[4];
        BEST(15, base, for (int i = 0; i < turns; i++) sink += use(kept, n));
        BEST(15, t[0], for (int i = 0; i < turns; i++) sink += on_stack(n));
        size_t used = 0;
        BEST(15, t[1], for (int i = 0; i < turns; i++) {
            size_t at = used;
            used += n;
            if (used > sizeof kept) abort();
            sink += use(kept + at, n);
            used = at;
            KEEP(&used);
        });
        BEST(15, t[2], for (int i = 0; i < turns; i++) { u8 *p = malloc(n); sink += use(p, n); free(p); });
        BEST(15, t[3], for (int i = 0; i < turns; i++) {
            u8 *p = mmap(0, n, 3, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            sink += use(p, n);
            munmap(p, n);
        });
        printf("%10zu", n);
        for (int k = 0; k < 4; k++) printf(" %9.1f (%6.1f)", t[k] * 1e3 / turns, (t[k] - base) * 1e3 / turns);
        puts("");
    }
    return 0;
}

// ---- divide ----
typedef struct { u64 m; int s1, s2; } By; // Granlund and Montgomery, 32 bits
static By by(u32 d) {
    int l = d > 1 ? 32 - __builtin_clz(d - 1) : 0;
    return (By){(((1ull << l) - d) << 32) / d + 1, l < 1 ? l : 1, l > 1 ? l - 1 : 0};
}
static inline u32 over(u32 n, By b) {
    u32 t = (u32)((b.m * n) >> 32);
    return (t + ((n - t) >> b.s1)) >> b.s2;
}
static int divide(void) {
    enum { N = 4096, TURNS = 2000 };
    static u32 x[N];
    volatile u32 vd = 1000003, vsmall = 10;
    for (int i = 0; i < N; i++) x[i] = (u32)i * 2654435761u;
    for (u32 d = 1; d < 3000; d++) for (int i = 0; i < 64; i++) if (over(x[i], by(d)) != x[i] / d) return puts("wrong"), 1;
    volatile u64 sink;
    double t[3];
    u32 d = vd;
    (void)vsmall;
    BEST(15, t[0], for (int r = 0; r < TURNS; r++) { u64 s = 0; for (int i = 0; i < N; i++) { u32 q = x[i] / d; KEEP(q); s += q; } sink = s; });
    BEST(15, t[1], for (int r = 0; r < TURNS; r++) { By b = by(d); u64 s = 0; for (int i = 0; i < N; i++) { u32 q = over(x[i], b); KEEP(q); s += q; } sink = s; });
    BEST(15, t[2], for (int r = 0; r < TURNS; r++) { u64 s = 0; for (int i = 0; i < N; i++) { u32 q = x[i] / 1000003u; KEEP(q); s += q; } sink = s; });
    (void)sink;
    double k = 1e3 / ((double)N * TURNS);
    printf("ns a division of u32: by a value %.2f | the program prepares the divisor before the loop %.2f | written in the code %.2f\n", t[0] * k, t[1] * k, t[2] * k);
    return 0;
}

// ---- seal ----
static const char *attempt(int how) {
    static const u8 code[] = {0xb8, 42, 0, 0, 0, 0xc3}; // mov eax, 42; ret
    if (how == 0) { // written, then mprotect to run
        u8 *p = mmap(0, 4096, 3, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        memcpy(p, code, sizeof code);
        if (mprotect(p, 4096, PROT_READ | PROT_EXEC)) return strerror(errno);
        return ((int (*)(void))p)() == 42 ? "runs" : "wrong";
    }
    int fd = memfd_create("code", 0); // two views of one memory
    if (fd < 0 || ftruncate(fd, 4096)) return strerror(errno);
    u8 *w = mmap(0, 4096, 3, MAP_SHARED, fd, 0), *x = mmap(0, 4096, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
    if (x == MAP_FAILED) return strerror(errno);
    memcpy(w, code, sizeof code);
    return ((int (*)(void))x)() == 42 ? "runs" : "wrong";
}
static int seal(void) {
    printf("plain process:                write then mprotect: %s | two views (memfd): %s\n", attempt(0), attempt(1));
    u8 *p = mmap(0, 4096, 3, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    double t;
    BEST(200, t, { mprotect(p, 4096, PROT_READ | PROT_WRITE); p[0]++; mprotect(p, 4096, PROT_READ | PROT_EXEC); });
    printf("one change of a page, RW and back to RX: %.2f us\n", t);
    if (prctl(PR_SET_MDWE, PR_MDWE_REFUSE_EXEC_GAIN, 0, 0, 0)) return perror("PR_SET_MDWE"), 1;
    printf("PR_SET_MDWE (the hardened one): write then mprotect: %s | two views (memfd): %s\n", attempt(0), attempt(1));
    return 0;
}

// ---- chain ----
// map, map, fold of fuse.py, the way each idea leaves it: xs[i] * 3 + 1, minus 5, count those above 3
#define NOVEC __attribute__((noinline, optimize("no-tree-vectorize")))
NOVEC static u64 three(const u32 *x, u32 *y, u32 *z, size_t n) {
    u64 t = 0;
    for (size_t i = 0; i < n; i++) y[i] = x[i] * 3 + 1;
    for (size_t i = 0; i < n; i++) z[i] = y[i] - 5;
    for (size_t i = 0; i < n; i++) t += z[i];
    return t;
}
NOVEC static u64 fused(const u32 *x, size_t n) {
    u64 t = 0;
    for (size_t i = 0; i < n; i++) t += (u32)(x[i] * 3 + 1 - 5);
    return t;
}
__attribute__((noinline, target("avx2"))) static u64 lanes(const u32 *x, size_t n) {
    const __m256i low = _mm256_set1_epi64x(0xffffffff), four = _mm256_set1_epi32(4);
    __m256i c[4] = {0};
    size_t i = 0;
    for (; i + 32 <= n; i += 32)
        for (int k = 0; k < 4; k++) {
            __m256i v = _mm256_loadu_si256((const __m256i *)(x + i + 8 * k));
            v = _mm256_sub_epi32(_mm256_add_epi32(_mm256_add_epi32(v, v), v), four);
            c[k] = _mm256_add_epi64(c[k], _mm256_add_epi64(_mm256_and_si256(v, low), _mm256_srli_epi64(v, 32)));
        }
    u64 a[4], t = 0;
    _mm256_storeu_si256((__m256i *)a, _mm256_add_epi64(_mm256_add_epi64(c[0], c[1]), _mm256_add_epi64(c[2], c[3])));
    t = a[0] + a[1] + a[2] + a[3];
    for (; i < n; i++) t += (u32)(x[i] * 3 + 1 - 5);
    return t;
}
typedef struct { const u32 *x; size_t n; int turns; u64 t; } Part;
static void *part(void *p) {
    Part *a = p;
    for (int r = 0; r < a->turns; r++) { KEEP(a->x); a->t += lanes(a->x, a->n); }
    return 0;
}
static int chain(void) { // the threads do all their turns without waiting for each other: a ceiling, and only fair for long arrays
    printf("ns an element, one core but the last: %8s %14s %8s %16s %18s\n", "", "three loops", "fused", "fused in lanes", "and 4 threads");
    size_t sizes[] = {1000, 30000, 300000, 8000000};
    for (int s = 0; s < 4; s++) {
        size_t n = sizes[s];
        int turns = (int)(40000000 / n);
        u32 *x = malloc(n * 4), *y = malloc(n * 4), *z = malloc(n * 4);
        for (size_t i = 0; i < n; i++) x[i] = (u32)i * 2654435761u >> 28, y[i] = z[i] = 0;
        u64 a = 0, b = 0, c = 0, d = 0;
        double t[4];
        BEST(5, t[0], { a = 0; for (int r = 0; r < turns; r++) { KEEP(x); a += three(x, y, z, n); } });
        BEST(5, t[1], { b = 0; for (int r = 0; r < turns; r++) { KEEP(x); b += fused(x, n); } });
        BEST(5, t[2], { c = 0; for (int r = 0; r < turns; r++) { KEEP(x); c += lanes(x, n); } });
        BEST(5, t[3], {
            pthread_t h[4];
            Part p[4];
            d = 0;
            for (int k = 0; k < 4; k++) p[k] = (Part){x + n / 4 * k, k < 3 ? n / 4 : n - n / 4 * 3, turns, 0}, pthread_create(&h[k], 0, part, &p[k]);
            for (int k = 0; k < 4; k++) pthread_join(h[k], 0), d += p[k].t;
        });
        if (a != b || b != c || c != d) return puts("wrong"), 1;
        double u = 1e3 / ((double)n * turns);
        printf("%10zu elements %33.3f %8.3f (%4.1fx) %8.3f (%4.1fx)", n, t[0] * u, t[1] * u, t[0] / t[1], t[2] * u, t[0] / t[2]);
        n < 300000 ? puts("") : printf(" %10.3f (%4.1fx)\n", t[3] * u, t[0] / t[3]);
        free(x), free(y), free(z);
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 2 && !strcmp(argv[1], "text")) return text(argv[2]);
    if (argc > 1 && !strcmp(argv[1], "region")) return region();
    if (argc > 1 && !strcmp(argv[1], "divide")) return divide();
    if (argc > 1 && !strcmp(argv[1], "seal")) return seal();
    if (argc > 1 && !strcmp(argv[1], "chain")) return chain();
    return fputs("claims text FILE | region | divide | seal | chain\n", stderr), 2;
}
