#include <stdint.h>
#include <stdio.h>
typedef uint64_t u64;
u64 seed = 7;
static u64 mix(u64 a, u64 b) { if (a > b) return a - b; return b * 3 + a; }
static u64 work(u64 n, u64 k, u64 p, u64 q) {
    u64 t = 0, u = k, v = p;
    for (u64 i = 1; i <= n; i++) { t = t + mix(u, v) + q; u = u + k; v = v + p + t / 8; }
    return t + u + v;
}
int main(void) { printf("%llu\n", (unsigned long long)work(100000000, seed, seed + 4, seed + 9)); }
