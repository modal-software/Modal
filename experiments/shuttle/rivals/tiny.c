#include <stdint.h>
#include <stdio.h>
typedef uint64_t u64;
u64 seed = 400000000;
static u64 inc(u64 x) { return x + 3; }
static u64 twice(u64 x) { return x * 2; }
static u64 work(u64 n) { u64 t = 0; for (u64 i = 1; i <= n; i++) t = twice(t) + inc(i); return t; }
int main(void) { printf("%llu\n", (unsigned long long)work(seed)); }
