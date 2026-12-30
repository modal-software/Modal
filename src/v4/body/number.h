// number.h: see number.c.
#ifndef V4_BODY_NUMBER_H
#define V4_BODY_NUMBER_H

#include "v4/body/read.h"

__int128 number_least(int ty);
__int128 number_most(int ty);
GateVal number_as(Reader *r, __int128 n, int ty, uint32_t at); // or it does not fit
Expr number_op(Reader *r, int op, const Expr *a, const Expr *b, uint32_t at);
// e as the argument `which` (from 1) of f.
GateVal number_argument(Reader *r, Expr e, const Param *p, uint32_t which, const Type *f);

#endif
