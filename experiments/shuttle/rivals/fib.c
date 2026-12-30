#include <stdint.h>
#include <stdio.h>
typedef uint64_t u64; typedef uint32_t u32;
u64 seed = 38;
static u64 fib(u64 n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
int main(void) { printf("%llu\n", (unsigned long long)fib(seed)); }
