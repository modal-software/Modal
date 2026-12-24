// vec.c (v3): see vec.h.
#include "v3/base/vec.h"

void vec_room_(Region *r, void **data, uint32_t *cap, uint32_t want, size_t elem, size_t align)
{
    uint32_t old = *cap;
    if (want <= old)
    {
        return;
    }
    want = want < 2 * old ? 2 * old : want < 16 ? 16 : want;
    char *end = (char *)*data + (size_t)old * elem;
    if (*data && end == r->base + r->used)
    {
        // The last thing in the region: extend it where it is.
        region_alloc(r, (size_t)(want - old) * elem, 1);
    }
    else
    {
        void *moved = region_alloc(r, (size_t)want * elem, align);
        if (old)
        {
            memcpy(moved, *data, (size_t)old * elem);
        }
        *data = moved;
    }
    *cap = want;
}

void vec_grow_(Region *r, void **data, uint32_t *cap, size_t elem, size_t align)
{
    vec_room_(r, data, cap, *cap + 1, elem, align);
}
