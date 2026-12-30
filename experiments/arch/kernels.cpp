// kernels.cpp: the same sum in C++, by a template, another answer to the hole `mean` leaves (foreign.sh).
#include <cstdint>

template <typename Wide, typename T> static Wide squares(const T *v, uint64_t n)
{
    Wide s = 0;
    for (uint64_t i = 0; i < n; i++) s += static_cast<Wide>(v[i]) * v[i];
    return s;
}

extern "C" uint64_t sum_cpp(const uint32_t *v, uint64_t n) { return squares<uint64_t>(v, n); }
