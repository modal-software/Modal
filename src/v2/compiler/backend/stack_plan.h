// stack_plan.h (v2): which functions check the stack before they run (panic.stack, guards.md §5).
#ifndef MODAL_V2_STACK_PLAN_H
#define MODAL_V2_STACK_PLAN_H

#include <stddef.h>
#include <stdint.h>

typedef struct
{
    uint32_t to;
    uint8_t tail; // the callee takes the caller's place: the stack does not grow
} StackEdge;

// A program's calls: function f's are edges[first[f] .. first[f + 1]).
typedef struct
{
    size_t n;
    const uint32_t *first; // n + 1 of them
    const StackEdge *edges;
    int inside;      // the check is in the body, before the calls it makes, not where f is entered
    int few;         // (inside) as few checks as cover every turn: less to check, more needed at each
    uint8_t *guard;  // out: f checks the stack (inside: before its calls; else: when called, not tail-called)
    uint32_t *order; // out: what root reaches, callees first
    uint32_t *group; // out, when given: the recursion f is of, from 1 (0: none that grows the stack)
    size_t norder;
} StackPlan;

// Finds the recursions that grow the stack, from root. guard and order hold n entries, given by
// the caller. Returns how many functions are guarded (0: the depth of the program is known).
size_t stack_plan(StackPlan *p, uint32_t root);

// What each function needs below it until the next check: own[f] itself, call[f] for each call it
// makes plus what the callee needs, unless the callee checks for itself.
void stack_plan_needs(const StackPlan *p, const uint64_t *own, const uint64_t *call, uint64_t *need);

#endif // MODAL_V2_STACK_PLAN_H
