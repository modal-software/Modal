// key.c FILES BYTES: what it costs to know that the sources of a kept program are the same: asking
// the system about each file, against reading each and naming its content.
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3; }
static uint64_t name_of(const uint8_t *s, size_t n) {
    uint64_t h = n;
    for (; n >= 8; s += 8, n -= 8) {
        uint64_t x; memcpy(&x, s, 8);
        unsigned __int128 m = (unsigned __int128)(h ^ x) * 0x9e3779b97f4a7c15u;
        h = (uint64_t)m ^ (uint64_t)(m >> 64);
    }
    while (n--) h = (h ^ *s++) * 0x100000001b3u;
    return h;
}
int main(int argc, char **argv) {
    if (argc < 3) return 2;
    int n = atoi(argv[1]); size_t len = strtoull(argv[2], 0, 10);
    char dir[] = "/tmp/key-XXXXXX", p[64];
    if (!mkdtemp(dir)) return 1;
    uint8_t *b = malloc(len);
    for (size_t i = 0; i < len; i++) b[i] = (uint8_t)(i * 31);
    for (int i = 0; i < n; i++) { snprintf(p, sizeof p, "%s/%d", dir, i); int f = open(p, O_WRONLY | O_CREAT, 0600); if (write(f, b, len) != (ssize_t)len) return 1; close(f); }
    double a = 1e9, c = 1e9; uint64_t h = 0;
    for (int r = 0; r < 20; r++) {
        double t = now();
        for (int i = 0; i < n; i++) { struct stat s; snprintf(p, sizeof p, "%s/%d", dir, i); h += (uint64_t)(stat(p, &s) ? 0 : s.st_mtim.tv_nsec + s.st_size); }
        double u = now() - t; a = u < a ? u : a;
        t = now();
        for (int i = 0; i < n; i++) { snprintf(p, sizeof p, "%s/%d", dir, i); int f = open(p, O_RDONLY); if (read(f, b, len) != (ssize_t)len) return 1; close(f); h += name_of(b, len); }
        u = now() - t; c = u < c ? u : c;
    }
    for (int i = 0; i < n; i++) { snprintf(p, sizeof p, "%s/%d", dir, i); unlink(p); }
    rmdir(dir);
    printf("%d files of %zu bytes: asking the system %.0f us, reading and naming %.0f us (%lu)\n", n, len, a, c, h & 1);
}
