#include <stdint.h>
#include <stdio.h>
typedef uint64_t u64; typedef uint32_t u32;
u64 seed = 200;
static u64 sum(u64 n) {
    u32 xs[100000];
    for (u64 i = 0; i <= 99999; i++) xs[i] = 7;
    u64 t = 0;
    for (u64 r = 1; r <= n; r++) for (u64 i = 0; i <= 99999; i++) if (xs[i] > 3) t = t + r;
    return t;
}
int main(void) { printf("%llu\n", (unsigned long long)sum(seed)); }
