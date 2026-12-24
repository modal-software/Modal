// order.h (v2): the order an expression runs in, and when it shows (study §1.3, R89). Shared by
// every backend, so that the same program does the same things in the same order on all of them.
#ifndef MODAL_V2_ORDER_H
#define MODAL_V2_ORDER_H

#include "v2/compiler/cx.h"

// What evaluating a node can do that another operand could observe: call a function (and so run
// its effects), or stop the program by itself (a division, an index), whose message says where;
// and ORDER_READS, that it reads what a call can write. Conservative: a node it does not look
// into does both.
enum
{
    ORDER_CALLS = 1,
    ORDER_STOPS = 2,
    ORDER_READS = 4,
};

// Does the function being written take the address of one of its number locals (`&k`)? Only then
// can a call write to one. 1 until a backend that knows says otherwise.
extern int order_boxes;

int order_effects(const Unit *u, NodeId id);

// The same of finding a place, to write to it or to take its address: what it holds is not read.
int order_place_effects(const Unit *u, NodeId id);

// Does it show which of the two runs first?
int order_shows(int l, int r);

// `place = value`, when the order shows: the place is found, and its limits checked, before the
// value is computed. A call in the value can give an array of the place another memory or another
// length (`xs[0] = grow(&xs)`), and the address found before is then of memory that may be gone.
// order_held says when that can be, and which parts of the place are computed only once: every
// index, and the reference or the call the place starts from. They go to out, in the order they
// run, and the place is found again with them after the value. Returns how many they are (more
// than ORDER_HELD: out holds the first ones), or 0 when the address found before stays right.
#define ORDER_HELD 32
uint32_t order_held(const Unit *u, NodeId place, NodeId value, NodeId out[ORDER_HELD]);

#endif // MODAL_V2_ORDER_H
