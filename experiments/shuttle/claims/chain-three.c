#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#pragma GCC diagnostic ignored "-Wunused"
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64; typedef int64_t i64;
static inline i64 ADD(i64 A, i64 B, int S) { (void)S; return (i64)((u64)A + (u64)B); }
static inline i64 SUB(i64 A, i64 B, int S) { (void)S; return (i64)((u64)A - (u64)B); }
static inline i64 MUL(i64 A, i64 B, int S) { (void)S; return (i64)((u64)A * (u64)B); }
static inline i64 DIV(i64 A, i64 B, int S) { (void)S; return !S ? (i64)((u64)A / (u64)B) : B == -1 ? (i64)(0 - (u64)A) : A / B; }
static inline i64 SHL(i64 A, i64 B, int S) { (void)S; return (i64)((u64)A << B); }
static inline i64 SHR(i64 A, i64 B, int S) { (void)S; return (i64)((u64)A >> B); }
static inline i64 EQ(i64 A, i64 B, int S) { (void)S; return A == B; }
static inline i64 NE(i64 A, i64 B, int S) { (void)S; return A != B; }
static inline i64 LT(i64 A, i64 B, int S) { (void)S; return S ? A < B : (u64)A < (u64)B; }
static inline i64 GE(i64 A, i64 B, int S) { (void)S; return S ? A >= B : (u64)A >= (u64)B; }
static inline i64 LE(i64 A, i64 B, int S) { (void)S; return S ? A <= B : (u64)A <= (u64)B; }
static inline i64 GT(i64 A, i64 B, int S) { (void)S; return S ? A > B : (u64)A > (u64)B; }
static _Noreturn void stop(int l, int c, long long n) { fflush(stdout); fprintf(stderr, "claims/chain.modal:%d:%d: ", l, c); if (n) fprintf(stderr, "index out of range (0 to %lld)\n", n - 1); else fprintf(stderr, "division by zero\n"); exit(1); }
static void put(i64 v, int k) { if (k == 2) fputs(v ? "true" : "false", stdout); else if (k) printf("%" PRId64, v); else printf("%" PRIu64, (u64)v); }
_Alignas(16) static u8 data[94] = {[80]=32,[81]=78,};
static i64 f0(i64 p0);
static i64 f1(void);
static i64 f0(i64 p0)
{
    _Alignas(16) u64 frame[1501]; (void)frame;
    i64 n0;
    i64 n3;
    i64 n17;
    i64 n18;
    i64 n24;
    i64 n25;
    i64 n26;
    i64 n37;
    i64 n38;
    i64 n50;
    i64 n51;
    i64 n59;
    i64 n61;
    i64 v0;
    i64 v1 = (i64)(frame + 0);
    i64 v2;
    i64 v3;
    i64 v4;
    i64 v5 = (i64)(frame + 500);
    i64 v6;
    i64 v7 = (i64)(frame + 1000);
    i64 v8;
    i64 v9;
    n0 = p0;
    memset(frame + 0, 0, 4000);
    v0 = INT64_C(0);
    n3 = INT64_C(7);
    h4:;
    
    ((u32 *)v1)[v0] = (u32)n3;
    if (v0 == INT64_C(999)) goto l0; v0++;
    
    
    
    goto h4;
    l0:;
    v2 = INT64_C(0);
    v3 = INT64_C(1);
    
    if (!LE(v3, n0, 0)) goto l1;
    n17 = INT64_C(1000000);
    n18 = INT64_C(9);
    h19:;
    
    v4 = INT64_C(0);
    h22:;
    
    n24 = ((u32 *)v1)[v4];
    n25 = (u32)MUL(n24, INT64_C(3), 0);
    n26 = (u32)ADD(n25, INT64_C(1), 0);
    ((u32 *)v5)[v4] = (u32)n26;
    if (v4 == INT64_C(999)) goto l2; v4++;
    
    
    
    goto h22;
    l2:;
    v6 = INT64_C(0);
    h35:;
    
    n37 = ((u32 *)v5)[v6];
    n38 = (u32)ADD(n37, INT64_C(-5), 0);
    ((u32 *)v7)[v6] = (u32)n38;
    if (v6 == INT64_C(999)) goto l3; v6++;
    
    
    
    goto h35;
    l3:;
    v8 = INT64_C(0);
    v9 = INT64_C(0);
    h48:;
    
    n50 = ((u32 *)v7)[v9];
    n51 = (u64)ADD(v8, n50, 0);
    v8 = n51;
    if (v9 == INT64_C(999)) goto l4; v9++;
    
    
    
    goto h48;
    l4:;
    n59 = (u64)ADD(v2, v8, 0);
    v2 = n59;
    n61 = (u64)DIV(v3, n17, 0);
    if ((u64)n61 >= 1000u) stop(15, 11, 1000);
    
    ((u32 *)v1)[n61] = (u32)n18;
    if (v3 == n0) goto l1; v3++;
    
    
    
    
    
    
    
    
    goto h19;
    l1:;
    return v2;
}
static i64 f1(void)
{
    _Alignas(16) u64 frame[1]; (void)frame;
    i64 n0;
    i64 n2;
    n0 = *(u64 *)(data + 80);
    
    n2 = f0(n0);
    
    put(n2, 0);
    fwrite("\012", 1, 1, stdout);
    return INT64_C(0);
}
int main(void) { int r = (int)(f1() & 255); fflush(stdout); return r; }
