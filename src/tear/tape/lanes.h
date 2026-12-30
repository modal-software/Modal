// lanes.h: what the lines LANE mean: the loop that adds up or writes elements, done for four of
// them at once (lanes.c writes it, tear/back/lanes_x64.c makes the code). In a LANE, `cc` says what
// the line is, and a and b count from the first LANE:
//   CONST            b: the same number in all four
//   PARAM            a: a ref from outside, the same in all four
//   LOADX, STOREX    b: how far into which place; STOREX: a: the value
//   ADD SUB MUL SHL SHR   a and b (imm: b is a number)
//   EQ, GT           a and b, with a sign: all ones where it holds, zero where it does not
//   CSET, JF         a where the mask b holds (CSET), or where it does not (JF), and zero elsewhere
// All are of 32 bits. LANES: `a` lines, for `b` elements (a multiple of four); ty: the type of the
// sum of the last line, NIL when it writes; cc: what is added has a sign.
#ifndef TEAR_TAPE_LANES_H
#define TEAR_TAPE_LANES_H

#define LANES_MOST 12 // lines, one register each

#endif
