#include <stdint.h>
#include <stdio.h>
typedef uint32_t u32;
u32 wide = 640, high = 480, many = 300;
static u32 paint(u32 turn) {
    u32 sum = 0;
    for (u32 y = 0; y <= high; y++) for (u32 x = 0; x <= wide; x++) { u32 p = (turn * wide / 7 + y * wide / 3) * 2 + x; sum = sum + p * p; }
    return sum;
}
int main(void) { u32 s = 0; for (u32 t = 0; t <= many; t++) s = s + paint(t); printf("%u\n", s); }
