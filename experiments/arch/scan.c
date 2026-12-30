// scan.c FILE...: what reading a source costs, in parts: the tokens (scanner.c as it is), the tokens
// and the tree, and what is the least any reader pays: a sum of the bytes, and a content name of them.
#include "v3/base/diag.h"
#include "v3/base/region.h"
#include "v3/syntax/parser.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static uint64_t name_of(const char *s, size_t n) {  // 8 bytes at a time, one multiply each (as sym_hash)
    uint64_t h = n;
    for (; n >= 8; s += 8, n -= 8) {
        uint64_t x;
        memcpy(&x, s, 8);
        unsigned __int128 m = (unsigned __int128)(h ^ x) * 0x9e3779b97f4a7c15u;
        h = (uint64_t)m ^ (uint64_t)(m >> 64);
    }
    while (n--) h = (h ^ (uint8_t)*s++) * 0x100000001b3u;
    return h;
}

int main(int argc, char **argv) {
    for (int a = 1; a < argc; a++) {
        FILE *f = fopen(argv[a], "rb");
        if (!f) return 2;
        fseek(f, 0, SEEK_END);
        size_t n = (size_t)ftell(f);
        rewind(f);
        char *s = calloc(n + 64, 1);
        if (fread(s, 1, n, f) != n) return 2;
        fclose(f);
        uint32_t id = diag_add_file(argv[a], s, n);
        double least[4] = {1e9, 1e9, 1e9, 1e9};
        uint32_t tokens = 0;
        uint64_t h = 0;
        int times = n > 1000000 ? 9 : n > 100000 ? 30 : 500;
        for (int k = 0; k < times; k++) {
            TokenList t;
            RegionMark m = region_mark(&regions[REGION_PARSE]);
            double t0 = now();
            scan(id, s, n, &t);
            double t1 = now();
            parse(id, s, &t);
            double t2 = now();
            h += name_of(s, n);
            double t3 = now();
            tokens = t.len;
            region_release(&regions[REGION_PARSE], m);
            double d[] = {t1 - t0, t2 - t1, t3 - t2};
            for (int i = 0; i < 3; i++) least[i] = d[i] < least[i] ? d[i] : least[i];
        }
        printf("%s: %zu bytes, %u tokens (%.1f bytes each)  scan %.3f ms %.2f ns/byte  tree %.3f ms %.2f ns/byte  content name %.3f ms %.1f GB/s (%lu)\n",
               argv[a], n, tokens, (double)n / tokens, least[0], least[0] * 1e6 / (double)n, least[1], least[1] * 1e6 / (double)n, least[2], (double)n / least[2] / 1e6, h & 1);
    }
}
