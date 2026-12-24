// race.c: ten small kernels, one per -DKER=n; the driver compiles each with several strategies.
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define N 4096
static uint32_t a[N], b[N]; static double A[160][160], B[160][160], C[160][160]; static uint8_t t[1 << 16]; static uint32_t h[256];
__attribute__((noinline)) uint64_t kernel(uint32_t n, uint32_t *restrict x, uint32_t *restrict y)
{
#if KER == 0
    uint64_t s = 0; for (uint32_t i = 0; i < n; i++) s += x[i]; return s;
#elif KER == 1
    uint32_t s = 0; for (uint32_t i = 0; i < n; i++) s += x[i] * y[i]; return s;
#elif KER == 2
    (void)x; (void)y; n = 160; for (uint32_t i = 0; i < n; i++) for (uint32_t j = 0; j < n; j++) { double s = 0; for (uint32_t k = 0; k < n; k++) s += A[i][k] * B[k][j]; C[i][j] = s; } return (uint64_t)C[3][5];
#elif KER == 3
    (void)x; (void)y; uint64_t c = 0; memset(t, 0, sizeof t); for (uint32_t i = 2; i < sizeof t; i++) if (!t[i]) { c++; for (uint32_t j = i * 2; j < sizeof t; j += i) t[j] = 1; } return c + n;
#elif KER == 4
    (void)y; uint64_t v = 1469598103934665603ull; for (uint32_t i = 0; i < n; i++) v = (v ^ x[i]) * 1099511628211ull; return v;
#elif KER == 5
    uint64_t f = 0; for (uint32_t q = 0; q < n; q++) { uint32_t lo = 0, hi = n, k = y[q] % (n * 3); while (lo < hi) { uint32_t m = (lo + hi) / 2; if (m * 3 < k) lo = m + 1; else hi = m; } f += lo; } (void)x; return f;
#elif KER == 6
    memcpy(y, x, n * 4 / 8); n /= 8; for (uint32_t i = 1; i < n; i++) { uint32_t v = y[i], j = i; while (j && y[j - 1] > v) { y[j] = y[j - 1]; j--; } y[j] = v; } return y[n / 2];
#elif KER == 7
    (void)x; (void)y; uint64_t m = 0; for (uint32_t i = 1; i < n; i++) { uint64_t c = i, s = 0; while (c != 1) { c = c & 1 ? c * 3 + 1 : c / 2; s++; } if (s > m) m = s; } return m;
#elif KER == 8
    (void)y; memset(h, 0, sizeof h); for (uint32_t i = 0; i < n; i++) h[x[i] & 255]++; uint64_t s = 0; for (int i = 0; i < 256; i++) s += (uint64_t)h[i] * i; return s;
#else
    uint64_t s = 0; for (uint32_t i = 0; i < n; i++) if (x[i] & 1) s += y[i]; else s ^= x[i]; return s;
#endif
}
int main(void)
{
    static const int reps[] = { 20000, 20000, 4, 60, 8000, 150, 200, 40, 8000, 8000 };
    uint64_t r = 88172645463325252ull; for (int i = 0; i < N; i++) { r ^= r << 13; r ^= r >> 7; r ^= r << 17; a[i] = (uint32_t)r; b[i] = (uint32_t)(r >> 32); }
    for (int i = 0; i < 160; i++) for (int j = 0; j < 160; j++) A[i][j] = i + j, B[i][j] = i - j;
    double best = 1e9; uint64_t s = 0; uint32_t *volatile pa = a, *volatile pb = b; volatile uint32_t n = N;
    for (int k = 0; k < 9; k++) { struct timespec p, q; clock_gettime(CLOCK_MONOTONIC, &p); for (int i = 0; i < reps[KER]; i++) s += kernel(n, pa, pb); clock_gettime(CLOCK_MONOTONIC, &q);
        double ms = (q.tv_sec - p.tv_sec) * 1e3 + (q.tv_nsec - p.tv_nsec) / 1e6; if (ms < best) best = ms; }
    printf("%.3f %lu\n", best, (unsigned long)s); return 0;
}
