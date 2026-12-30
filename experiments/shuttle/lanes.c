// how far this machine goes when a loop says it is parallel: one at a time, in lanes (AVX2, picked while running), and in lanes on four cores
// gcc -O2 -std=gnu2x -pthread -ffp-contract=off lanes.c -o lanes
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <pthread.h>
#include <immintrin.h>
#define V __attribute__((target("avx2,fma")))
#define AUTO __attribute__((optimize("O3"), target("avx2,fma"), noinline)) // the same text, and gcc finds the lanes by itself
#define ONE __attribute__((optimize("no-tree-vectorize"), noinline))
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
typedef struct { int k; void *(*f)(void *); size_t lo, hi; double out; } Job;
static uint8_t *b; static uint32_t *u; static float *x, *y; static size_t N; static int reps;
// 1: how many bytes are over a limit.  2: the sum of the 32-bit numbers over a limit.  3: y = a x + y.  4: mandelbrot
ONE static double count1(size_t lo, size_t hi) { uint64_t n = 0; for (size_t i = lo; i < hi; i++) n += b[i] > 100; return (double)n; }
AUTO static double count3(size_t lo, size_t hi) { uint64_t n = 0; for (size_t i = lo; i < hi; i++) n += b[i] > 100; return (double)n; }
V static double count8(size_t lo, size_t hi) { __m256i s = _mm256_setzero_si256(), l = _mm256_set1_epi8((char)(100 ^ 0x80)), f = _mm256_set1_epi8((char)0x80); size_t i = lo; while (i + 32 <= hi) { __m256i c = _mm256_setzero_si256(); for (int k = 0; k < 255 && i + 32 <= hi; k++, i += 32) c = _mm256_sub_epi8(c, _mm256_cmpgt_epi8(_mm256_xor_si256(_mm256_loadu_si256((void *)(b + i)), f), l)); s = _mm256_add_epi64(s, _mm256_sad_epu8(c, _mm256_setzero_si256())); } uint64_t o[4]; _mm256_storeu_si256((void *)o, s); return (double)(o[0] + o[1] + o[2] + o[3]) + count1(i, hi); }
ONE static double sum1(size_t lo, size_t hi) { uint64_t n = 0; for (size_t i = lo; i < hi; i++) if (u[i] > 1000) n += u[i]; return (double)n; }
AUTO static double sum3(size_t lo, size_t hi) { uint64_t n = 0; for (size_t i = lo; i < hi; i++) if (u[i] > 1000) n += u[i]; return (double)n; }
V static double sum8(size_t lo, size_t hi) { __m256i s = _mm256_setzero_si256(), l = _mm256_set1_epi32(1000), m = _mm256_set1_epi64x(0xffffffff); size_t i = lo; for (; i + 8 <= hi; i += 8) { __m256i a = _mm256_loadu_si256((void *)(u + i)); a = _mm256_and_si256(a, _mm256_cmpgt_epi32(a, l)); s = _mm256_add_epi64(s, _mm256_add_epi64(_mm256_and_si256(a, m), _mm256_srli_epi64(a, 32))); } uint64_t o[4]; _mm256_storeu_si256((void *)o, s); return (double)(o[0] + o[1] + o[2] + o[3]) + sum1(i, hi); }
ONE static double axpy1(size_t lo, size_t hi) { for (size_t i = lo; i < hi; i++) y[i] = 1.0001f * x[i] + y[i]; return 0; }
AUTO static double axpy3(size_t lo, size_t hi) { for (size_t i = lo; i < hi; i++) y[i] = 1.0001f * x[i] + y[i]; return 0; }
V static double axpy8(size_t lo, size_t hi) { __m256 a = _mm256_set1_ps(1.0001f); size_t i = lo; for (; i + 8 <= hi; i += 8) _mm256_storeu_ps(y + i, _mm256_fmadd_ps(a, _mm256_loadu_ps(x + i), _mm256_loadu_ps(y + i))); axpy1(i, hi); return 0; }
#define W 1024
ONE static double man1(size_t lo, size_t hi) { uint64_t n = 0; for (size_t p = lo; p < hi; p++) { float cr = (float)(p % W) / W * 3 - 2, ci = (float)(p / W % W) / W * 2 - 1, r = 0, i = 0; int k = 0; for (; k < 100 && r * r + i * i < 4; k++) { float t = r * r - i * i + cr; i = 2 * r * i + ci; r = t; } n += (uint64_t)k; } return (double)n; }
AUTO static double man3(size_t lo, size_t hi) { uint64_t n = 0; for (size_t p = lo; p < hi; p++) { float cr = (float)(p % W) / W * 3 - 2, ci = (float)(p / W % W) / W * 2 - 1, r = 0, i = 0; int k = 0; for (; k < 100 && r * r + i * i < 4; k++) { float t = r * r - i * i + cr; i = 2 * r * i + ci; r = t; } n += (uint64_t)k; } return (double)n; }
V static double man8(size_t lo, size_t hi) { __m256i n = _mm256_setzero_si256(); uint64_t all = 0; for (size_t p = lo; p + 8 <= hi; p += 8) { __m256 cr = _mm256_sub_ps(_mm256_mul_ps(_mm256_add_ps(_mm256_set1_ps((float)(p % W)), _mm256_setr_ps(0, 1, 2, 3, 4, 5, 6, 7)), _mm256_set1_ps(3.0f / W)), _mm256_set1_ps(2)), ci = _mm256_set1_ps((float)(p / W % W) / W * 2 - 1), r = _mm256_setzero_ps(), i = r; n = _mm256_setzero_si256(); for (int k = 0; k < 100; k++) { __m256 rr = _mm256_mul_ps(r, r), ii = _mm256_mul_ps(i, i), in = _mm256_cmp_ps(_mm256_add_ps(rr, ii), _mm256_set1_ps(4), _CMP_LT_OQ); if (!_mm256_movemask_ps(in)) break; n = _mm256_sub_epi32(n, _mm256_castps_si256(in)); i = _mm256_add_ps(_mm256_mul_ps(_mm256_add_ps(r, r), i), ci); r = _mm256_add_ps(_mm256_sub_ps(rr, ii), cr); } uint32_t o[8]; _mm256_storeu_si256((void *)o, n); for (int q = 0; q < 8; q++) all += o[q]; } return (double)all; }
static double (*const f1[])(size_t, size_t) = {count1, sum1, axpy1, man1}, (*const f3[])(size_t, size_t) = {count3, sum3, axpy3, man3}, (*const f8[])(size_t, size_t) = {count8, sum8, axpy8, man8};
static void *go(void *p) { Job *j = p; double s = 0; for (int r = 0; r < reps; r++) s += f8[j->k](j->lo, j->hi); j->out = s; return 0; }
int main(void)
{
    static const char *const name[] = {"count the bytes over a limit", "add the u32 over a limit", "y = a x + y, floats", "mandelbrot, floats"};
    printf("%-32s%10s%10s%10s%10s   | times faster than `one`: gcc -O3, lanes, lanes on 4 cores\n", "what fits the caches: ms", "one", "gcc -O3", "lanes", "lanes, 4");
    for (int big = 0; big < 2; big++) {
        N = big ? 64u << 20 : 64u << 10; b = aligned_alloc(64, N * 4); u = (void *)b; x = (void *)b; y = aligned_alloc(64, N * 4);
        if (big) printf("%s\n", "what is read from memory: ms");
        for (int k = 0; k < (big ? 3 : 4); k++) {
            size_t n = k == 3 ? W * W : big ? N : N / 8; reps = k == 3 ? 1 : big ? 1 : 4000;
            if (k == 2) for (size_t i = 0; i < N; i++) x[i] = 1.5f, y[i] = 0; else for (size_t i = 0; i < N; i++) u[i] = (uint32_t)(i * 2654435761u) >> (k == 1 ? 20 : 0);
            double t[4] = {1e9, 1e9, 1e9, 1e9}, a, r1 = 0, r8 = 0;
            for (int go_ = 0; go_ < 5; go_++) {
                a = now(); r1 = 0; for (int r = 0; r < reps; r++) r1 += f1[k](0, n); a = now() - a; if (a < t[0]) t[0] = a;
                a = now(); double r3 = 0; for (int r = 0; r < reps; r++) r3 += f3[k](0, n); a = now() - a; if (a < t[3]) t[3] = a; if (k != 2 && r3 != r1) puts("NOT THE SAME");
                a = now(); r8 = 0; for (int r = 0; r < reps; r++) r8 += f8[k](0, n); a = now() - a; if (a < t[1]) t[1] = a;
                Job j[4]; pthread_t th[4]; a = now(); for (int q = 0; q < 4; q++) { j[q] = (Job){k, go, n / 4 * (size_t)q, n / 4 * (size_t)(q + 1), 0}; pthread_create(&th[q], 0, go, &j[q]); } for (int q = 0; q < 4; q++) pthread_join(th[q], 0); a = now() - a; if (a < t[2]) t[2] = a;
            }
            printf("%-32s%10.2f%10.2f%10.2f%10.2f   |%8.1f%8.1f%8.1f   %s\n", name[k], t[0], t[3], t[1], t[2], t[0] / t[3], t[0] / t[1], t[0] / t[2], k == 2 || r1 == r8 ? "" : "NOT THE SAME");
        }
        free(b); free(y);
    }
}
