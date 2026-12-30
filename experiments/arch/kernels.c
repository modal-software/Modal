// kernels.c: functions compiled by another compiler, to be taken as pieces by foreign.c. `mean` calls
// `sum`, which is not here: a hole that somebody else answers. `sum_any` and `sum_avx2` can both
// answer it. `mean` also reads a table of constants, a hole to data. Nothing here is linked.
#include <stdint.h>

uint64_t sum(const uint32_t *v, uint64_t n);

static const uint64_t scale[8] = {1, 3, 5, 7, 11, 13, 17, 19};
uint64_t mean(const uint32_t *v, uint64_t n) { return n ? sum(v, n) / n * scale[n & 7] : 0; }

uint64_t sum_any(const uint32_t *v, uint64_t n)
{
    uint64_t s = 0;
    for (uint64_t i = 0; i < n; i++) s += (uint64_t)v[i] * v[i];
    return s;
}

__attribute__((target("avx2"))) uint64_t sum_avx2(const uint32_t *v, uint64_t n)
{
    uint64_t s = 0;
    for (uint64_t i = 0; i < n; i++) s += (uint64_t)v[i] * v[i];
    return s;
}
