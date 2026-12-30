#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
typedef uint32_t u32;
typedef u32 (*step)(u32, u32);
u32 seed = 300000000, which = 1;
static u32 near_(u32 t, u32 x) { return t + x * 3 + 1; }
static u32 far_(u32 t, u32 x) { return (t ^ x) * 5; }
static step table[256];
int main(int argc, char **argv) {
    if (argc > 1) seed = (u32)atoi(argv[1]);
    for (int i = 0; i < 256; i++) table[i] = which ? near_ : far_; // which one is known only when it runs, and it is always the same
    u32 t = 0;
    for (u32 i = 0; i < seed; i++) t = table[i & 255](t, i);
    printf("%u\n", t);
}
