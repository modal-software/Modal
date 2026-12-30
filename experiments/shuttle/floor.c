// what a program that understands nothing spends on this text, on one core: see every byte once, and write as many bytes of code as come out
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <immintrin.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
int main(int c, char **v)
{
    size_t out = (size_t)atol(v[2]); double b[5] = {1e9, 1e9, 1e9, 1e9, 1e9}; uint64_t words = 0; volatile uint64_t keep = 0;
    for (int r = 0; r < 25; r++) {
        double t0 = now(); int fd = open(v[1], O_RDONLY); struct stat st; fstat(fd, &st); size_t n = (size_t)st.st_size;
        char *p = mmap(0, n, PROT_READ, MAP_PRIVATE | MAP_POPULATE, fd, 0); // the pages the system already has: nothing is copied
        double t1 = now(); uint64_t w = 0, last = 0; // where a word begins, 16 bytes at a time: the masks only
        __m128i bias = _mm_set1_epi8(32);
        for (size_t i = 0; i + 16 <= n; i += 16) {
            __m128i x = _mm_loadu_si128((__m128i *)(p + i)), l = _mm_or_si128(x, bias);
            __m128i let = _mm_and_si128(_mm_cmpgt_epi8(l, _mm_set1_epi8('a' - 1)), _mm_cmplt_epi8(l, _mm_set1_epi8('z' + 1))), dig = _mm_and_si128(_mm_cmpgt_epi8(x, _mm_set1_epi8('0' - 1)), _mm_cmplt_epi8(x, _mm_set1_epi8('9' + 1)));
            uint32_t m = (uint32_t)_mm_movemask_epi8(_mm_or_si128(let, dig)); w += (uint64_t)__builtin_popcount(m & ~(m << 1 | (uint32_t)last)); last = m >> 15;
        }
        double t2 = now(); uint32_t *at = mmap(0, n * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); size_t k = 0; last = 0; // the same, and a list of where each one is
        for (size_t i = 0; i + 16 <= n; i += 16) {
            __m128i x = _mm_loadu_si128((__m128i *)(p + i)), l = _mm_or_si128(x, bias);
            __m128i let = _mm_and_si128(_mm_cmpgt_epi8(l, _mm_set1_epi8('a' - 1)), _mm_cmplt_epi8(l, _mm_set1_epi8('z' + 1))), dig = _mm_and_si128(_mm_cmpgt_epi8(x, _mm_set1_epi8('0' - 1)), _mm_cmplt_epi8(x, _mm_set1_epi8('9' + 1)));
            uint32_t m = (uint32_t)_mm_movemask_epi8(_mm_or_si128(let, dig)), s = m & ~(m << 1 | (uint32_t)last) & 0xffff; last = m >> 15; while (s) at[k++] = (uint32_t)i + (uint32_t)__builtin_ctz(s), s &= s - 1;
        }
        double t3 = now(); char *q = mmap(0, out, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); memset(q, 0xc3, out); double t4 = now();
        keep += w + k + (uint64_t)q[7]; words = w; double d[] = {t1 - t0, t2 - t1, t3 - t2, t4 - t3}; for (int i = 0; i < 4; i++) if (d[i] < b[i]) b[i] = d[i];
        munmap(q, out); munmap(at, n * 2); munmap(p, n); close(fd);
    }
    printf("open %.2f ms  look at every byte %.2f  and list the %lu words %.2f  write %zu bytes of code %.2f\n", b[0], b[1], words, b[2], out, b[3]);
}
