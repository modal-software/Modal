// vec.h (v3): a growable array that lives in a region. It grows in place when it is the last
// thing in the region, and moves (once per doubling) otherwise. There is no free: the region is
// dropped whole with its phase.
#ifndef MODAL_V3_VEC_H
#define MODAL_V3_VEC_H

#include "v3/base/region.h"
#include <string.h>

#define VEC(T)                                                                                     \
    struct                                                                                         \
    {                                                                                              \
        T *data;                                                                                   \
        uint32_t len, cap;                                                                         \
    }

void vec_grow_(Region *r, void **data, uint32_t *cap, size_t elem, size_t align);

void vec_room_(Region *r, void **data, uint32_t *cap, uint32_t want, size_t elem, size_t align);

// n more at the end, for whoever knows the place of each to write there.
#define VEC_EXTEND(r, v, n)                                                                        \
    do                                                                                             \
    {                                                                                              \
        vec_room_((r), (void **)&(v)->data, &(v)->cap, (v)->len + (n), sizeof(*(v)->data),         \
                  _Alignof(__typeof__(*(v)->data)));                                               \
        (v)->len += (n);                                                                           \
    } while (0)

#define VEC_PUSH(r, v, x)                                                                          \
    do                                                                                             \
    {                                                                                              \
        if ((v)->len == (v)->cap)                                                                  \
        {                                                                                          \
            vec_grow_((r), (void **)&(v)->data, &(v)->cap, sizeof(*(v)->data),                     \
                      _Alignof(__typeof__(*(v)->data)));                                           \
        }                                                                                          \
        (v)->data[(v)->len++] = (x);                                                               \
    } while (0)

// The elements of v in memory of their own, no more than they take (NULL: there are none).
#define VEC_COPY(r, v)                                                                             \
    ((v)->len ? memcpy(region_alloc((r), (v)->len * sizeof(*(v)->data),                            \
                                    _Alignof(__typeof__(*(v)->data))),                             \
                       (v)->data, (v)->len * sizeof(*(v)->data))                                   \
              : NULL)

#endif
