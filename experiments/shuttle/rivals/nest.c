#include <stdint.h>
#include <stdio.h>
typedef uint64_t u64;
u64 seed = 30000000;
static u64 step(u64 x, u64 m) { if (x > m) return x / 2 + 1; return x * 3 + m; }
static u64 row(u64 n, u64 a, u64 b, u64 c, u64 d) {
    u64 s = a;
    for (u64 i = 1; i <= n; i++) { s = s + step(i + a, b) * c + d; s = s + step(s, c) + i * b; }
    return s;
}
int main(void) { printf("%llu\n", (unsigned long long)row(seed, 3, 5, 7, 11)); }
