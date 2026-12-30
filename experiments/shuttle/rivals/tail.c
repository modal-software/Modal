#include <stdint.h>
#include <stdio.h>
typedef uint64_t u64;
u64 seed = 100000000;
static u64 tail(u64 n, u64 acc) { if (n == 0) return acc; return tail(n - 1, acc + n); }
int main(void) { printf("%llu\n", (unsigned long long)tail(seed, 0)); }
