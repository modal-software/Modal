#include <stdint.h>
#include <stdio.h>
typedef uint64_t u64;
u64 seed = 300000;
static u64 steps(u64 n, u64 k) { if (n == 1) return k; if (n / 2 * 2 == n) return steps(n / 2, k + 1); return steps(n * 3 + 1, k + 1); }
int main(void) {
    u64 best = 0;
    for (u64 i = 1; i <= seed; i++) { u64 s = steps(i, 0); if (s > best) best = s; }
    printf("%llu\n", (unsigned long long)best);
}
