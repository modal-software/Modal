// mir.h (v2): the mid-level IR. A checked function, lowered for the machine-code backends.
//
// Between the checked tree and a code generator sits one flat array of three-address
// instructions per function (Cranelift and QBE keep the same shape): every operand is a frame
// slot, every operation has the exact integer variant it computes in, and every decision about
// C semantics (promotions, conversions, short-circuit evaluation, constant folding) was taken
// here, once, for every target. A backend only maps instructions to machine code.
//
// The frame of a function, in 8-byte slots:
//
//   [ self, params ][ locals and temporaries ][ constructor values ][ call window ... )
//   0                                          perm_base             frame_size
//
// A call puts its arguments at frame_size + i: that is the callee's frame, and its slots from 0
// hold the result when the call returns (register windows, as in Lua).
//
// A struct value takes ceil(size / 8) consecutive slots, holding its C layout (sema/layout.c);
// a struct parameter or result takes as many window slots. Every struct object in memory is
// such a block, so copying one is copying whole slots. Memory is read and written in the width
// of the field (LOAD and STORE carry the variant), never as whole slots.
#ifndef MODAL_V2_MIR_H
#define MODAL_V2_MIR_H

#include "v2/compiler/cx.h"
#include <stdio.h>
#include <stdlib.h>

typedef uint32_t MirSlot;

typedef enum
{
    MIR_CONST,  // d = imm
    MIR_COPY,   // d = a
    MIR_ADDR,   // d = address of slot a (imm: the slots of the block it points into)
    MIR_ZERO,   // slots a .. a + imm - 1 = 0
    MIR_LOAD,   // d = the `var` at (a + imm), extended to a slot
    MIR_STORE,  // the `var` at (a + imm) = b
    MIR_BIN,    // d = a <sub> b, in variant `var`
    MIR_BINI,   // d = a <sub> imm, in variant `var` (imm fits in 16 bits)
    MIR_NEG,    // d = -a, in variant `var`
    MIR_NOT,    // d = !a
    MIR_NORM,   // d = a converted to variant `var`
    MIR_LABEL,  // imm = label number
    MIR_JZ,     // if a == 0: go to label imm
    MIR_JNZ,    // if a != 0: go to label imm
    MIR_CALL,   // call function `imm` (a SymId); its frame starts at frame_size (sub: MIR_CALL_TAIL)
    MIR_RET,    // return (the result, if any, is already in slot 0)
    MIR_STR,    // d = address of string `imm` (an index in MirFunc.strings)
    MIR_WRITE,  // write a, as `sub` (MirWrite)
    MIR_GLOAD,  // d = module-level variable imm
    MIR_GSTORE, // module-level variable imm = a
    MIR_TRAP,   // end the program: a holds the address of its message (a division by zero);
                // sub MIR_TRAP_PART: write that message part to the error output, and go on
    MIR_JUMP,   // go to label imm (a match's arm to its end; a tail call to the function itself,
                // which self_loops makes a loop)
    MIR_GADDR,  // d = the address of module-level slot imm: data that holds addresses (descriptors)
    MIR_DESC,   // d = the address of the descriptor of type imm, in the compiler (comptime.c)
    MIR_MOVE,   // slots d .. d + imm - 1 = slots a .. a + imm - 1 (as memmove: they may overlap);
                // an array or a struct of many slots, in one instruction (copy_slots)
    MIR_LOADN,  // slots d .. d + imm - 1 = the imm words at the address in slot a (a mutable array
                // parameter's own copy, one instruction for any length)
    MIR__COUNT,
} MirOp;

// LOAD / STORE `sub`: a device register (a field placed with `@`). It is done exactly as written,
// in its order: never forwarded, merged or removed, and nothing is moved across it.
#define MIR_MEM_DEVICE 1

// Above this many slots a copy is one MIR_MOVE (a block copy) instead of a MIR_COPY per slot.
#define MOVE_MIN 16

// MIR_TRAP `sub`: one part of a message (`trap(a, b)` writes a, then b, then ends). It ends no
// block; only the final trap (sub 0) does.
#define MIR_TRAP_PART 1
// A branch of a fork that can fail (study G2 to G4: the others run all the same, and the failure
// of the first in the text goes on after them). A fork has a block of its frame: word 0 its
// state (0: no branch failed yet, 1: a panic, 2: a declared error, in word 1), word 2 set when a
// panic came back to a MIR_CALL_FORK, then the message, as build.modal's `fork_message` says
// (build_fork_message):
//   N bytes  word 3: N << FORK_CAP and the length so far, then, whole, the length with the panic's
//            number in the top byte, as any message; its bytes from word 4
//   "all"    word 3: the message, in memory of its own (FORK_OWNED in its length word)
//   0        word 3: the first part, word 4 the last one, where the program has them. A
//            part made while it runs (FORK_MADE) is not there: the word before it is the text
//            that stands for the whole message, its place and what it was
// MIR_TRAP_OPEN: a holds the block's address: the MIR_CALL_FORK or MIR_TRAP_KEEP that follows is
// of that fork. MIR_TRAP_KEEP: the message at a is kept in the block, unless a branch failed
// before (a part, or the last one, which has the panic's number: then the state is 1).
#define MIR_TRAP_OPEN 2
#define MIR_TRAP_KEEP 3
#define FORK_TEXT 1024             // fork_message's default
#define FORK_TEXT_MAX (64u << 10)  // and the most it may be, in bytes
#define FORK_CAP 28
#define FORK_OWNED (1ull << 55)
#define FORK_MADE (0xffull << 56)  // (a panic's number is never 255)
// MIR_CALL `sub`: a tail call (`return g(...)` as the function's last act). The arguments are in
// the window as for any call; the backend moves them to slots 0 .. b - 1 (b: the callee's
// parameter slots) and goes to the callee in this function's place, which returns to this
// function's caller with the result in slot 0. Its frame is this one's: the depth does not grow,
// so recursion through tail calls runs in constant stack (Modal's loops are recursion).
#define MIR_CALL_TAIL 1
// MIR_CALL sub MIR_CALL_GUARD: a boundary (`n, e := f()`, guards.md §5). A panic below comes back
// here: the callee's value slots (var >> 1 of them) are zero and its error slot (the one after
// them) holds the panic's number. var & 1: the callee says `, error` (else the error slot is 0
// when it returns). MIR_TRAP's imm is its panic's number.
#define MIR_CALL_GUARD 2
// MIR_STR sub MIR_STR_BYTES: d = the address of the string's bytes, with no length word before
// them (a []u8's first slot; its length is a constant of its own).
#define MIR_STR_BYTES 1
// MIR_CALL sub MIR_CALL_SYS: a system call (std.sys.call; imm is 0, no function). Its number and
// six arguments are the window's slots 0 to 6, and its result comes back in slot 0, as a call's.
#define MIR_CALL_SYS 3
// MIR_CALL sub MIR_CALL_FORK: a call in a branch of a fork. A panic below is kept in the fork's
// block (as MIR_TRAP_KEEP) and comes back here, with the block's word 2 set and no result.
#define MIR_CALL_FORK 4
#define MIR_IS_TAIL(in) ((in)->op == MIR_CALL && (in)->sub == MIR_CALL_TAIL)
#define MIR_ENDS(in) ((in)->op == MIR_RET || ((in)->op == MIR_TRAP && (in)->sub == 0) || MIR_IS_TAIL(in))
// Has a label as a target (imm); and does the code after it not follow from it?
#define MIR_BRANCHES(in) ((in)->op == MIR_JZ || (in)->op == MIR_JNZ || (in)->op == MIR_JUMP)
#define MIR_NO_FALLTHROUGH(in) (MIR_ENDS(in) || (in)->op == MIR_JUMP)

typedef enum
{
    MB_ADD,
    MB_SUB,
    MB_MUL,
    MB_DIV,
    MB_EQ,
    MB_NE,
    MB_LT,
    MB_LE,
    MB_GT,
    MB_GE,
    MB__COUNT,
} MirBinOp;

typedef enum
{
    MW_STR,
    MW_INT,
    MW_UINT,
    MW_BOOL,
    MW_SPACE, // no operand
    MW_NL,    // no operand
    MW_BYTE,  // one byte (std.sys.put)
} MirWrite;

// The integer variants: the C types the C backend's output computes in. A slot holds its value
// zero-extended (unsigned) or sign-extended (signed) to 64 bits.
typedef enum
{
    MV_U8,
    MV_U16,
    MV_U32,
    MV_U64,
    MV_I8,
    MV_I16,
    MV_I32,
    MV_I64,
    MV__COUNT,
} MirVariant;

typedef struct
{
    uint8_t op;  // MirOp
    uint8_t sub; // MirBinOp or MirWrite
    uint8_t var; // MirVariant
    MirSlot d, a, b;
    uint64_t imm;
} MirInst;

typedef struct
{
    const uint8_t *bytes;
    size_t len;
    uint8_t panic; // a panic's message: its number, which the native code keeps in the length
                   // word's top byte (guards.md §5: no instruction at the trap for it)
} MirString;

typedef struct MirFunc
{
    Unit *u;
    SymId sym;
    MirInst *code;
    size_t n, cap;
    MirString *strings;
    size_t nstrings, strings_cap;
    uint32_t nlabels;
    uint32_t frame_size; // slots before the call window
    uint8_t returns;     // has a result in slot 0
    uint32_t ret_slots;  // the slots the result takes (a struct: several; none: 0)
    uint32_t param_slots; // slots 0 .. param_slots - 1 are the parameters, which the caller writes
    // Why it could not be lowered (mir_lower returned 0): the token and what is missing.
    uint32_t fail_tok;
    const char *fail_what;
    const char *label; // a function the compiler made (an output routine): its name for --mir
} MirFunc;

// Lowers a checked function whose body is in memory. Returns 0 after reporting what cannot be
// lowered yet. The function lives in its own region until the next call.
int mir_lower(Unit *u, SymId fn, MirFunc *out);

void audit_function(const MirFunc *f); // --audit: its calls, writes and guards (sema/audit.c)
SymId mir_entry_routine(void); // the program's entry when it has descriptors (else 0: main)
void mir_reset(void); // a fresh compilation: no kept bodies, globals or output routines

// A module-level initializer as a function returning it (slot 0), for the compiler to run.
int mir_lower_expr(Unit *u, NodeId expr, TypeId type, SymId fn, MirFunc *out);
// A lowering inside a lowering (the optimizer runs a callee in the compiler): begin keeps the
// current function's MIR and the lowering state, end gives them back. 0: already nested.
uint32_t mir_param_slots(SymId fn); // the slots a call to fn fills (from its signature)
int mir_nest_begin(void);
void mir_nest_end(void);
// The optimizer's question to the compiler (sema/comptime.c): run `fn` on these argument slots.
// 1: it ran without effects; its result is in result[0 .. *nresult). 0: the call stays.
int comptime_fold_call(SymId fn, const uint64_t *args, uint32_t nargs, uint64_t *result, uint32_t *nresult);
uint32_t comptime_folded(void);    // calls the optimizer replaced by their result (--stats)
int comptime_param_slots(SymId fn); // the argument slots fn takes, or -1 if it cannot be folded

// Can this function be generated at all? (report: say why not)
int mir_lowerable(Unit *u, SymId fn, int report);

// Compile-time arithmetic in a variant, exactly as the generated code computes it.
uint64_t mir_normalize(uint64_t v, int variant);
// a <op> b in variant v, as the generated code computes it; 0 if it must not be folded.
int mir_compute(int op, int v, uint64_t a, uint64_t b, uint64_t *out);
// The optimizer (mir/opt.c): run by mir_lower on every function before it is kept or emitted.
void mir_optimize(MirFunc *f);
// Orders the blocks so the hot path falls through and cold code goes last (layout.c). f's code
// moves to the pass's buffer, valid until its next call.
void mir_layout(MirFunc *f);
#define MIR_BLOCK_STARTS 1
#define MIR_BLOCK_FALLS 2
long mir_layout_marks(const MirFunc *f, uint8_t *mark); // layout.c: where block counters go
int mir_layout_profile(MirFunc *f, const uint64_t *cnt, size_t n); // the blocks by those counts

void mir_print(const MirFunc *f, FILE *out); // --mir

// Function merging (mir/merge.c): functions that differ only in their constants, counted and
// never changed: MODAL_MERGE=1 (2: with the largest by name). observe takes each function the
// backend gets; report writes the counts to the error output at the end of code generation.
void mir_merge_observe(const MirFunc *f);
void mir_merge_report(void);
int mir_merge_on(void);                 // MODAL_MERGE is set
void mir_merge_generated(uint64_t ns);  // the backend's time on the function observed last

// The output routines the program's calls need (one per `put` method and kind of value, made
// when a call first needs it): lowers the next one into *out. Returns 0 when none is left.
int mir_next_helper(MirFunc *out);

// Pattern clauses as one function (native backends; registry.c codegen_function): hold keeps a
// clause that ends by going on to its next one (1: held, do not generate it yet); merge gives the
// held clause waiting for g joined with g (call again with the result, for a chain); release
// gives what is still held at the end, as it was.
int mir_clause_hold(const MirFunc *f);
int mir_clause_merge(const MirFunc *g, MirFunc *out);
int mir_clause_release(MirFunc *out);
// The slots of an instruction from slot `from` up moved to `to` (a frame grown or shrunk: its
// window moves with it).
void mir_reframe(MirInst *in, uint32_t from, uint32_t to);
// For the cache (registry.c): the clause held last as bytes, each function it calls by ref(callee)
// (*out: malloc'd), and held again from them; the same bytes with each index replaced by its symbol.
size_t mir_clause_export(uint32_t (*ref)(SymId), uint8_t **out);
int mir_clause_import(SymId fn, const uint8_t *bytes, size_t len, SymId (*sym)(uint32_t));
size_t mir_clause_named(const uint8_t *bytes, size_t len, SymId (*sym)(uint32_t), uint8_t **out);
SymId mir_clause_waiting(SymId fn); // the held clause mir_clause_merge would join fn to (0: none)
void mir_clause_joined(SymId fn);   // it was, by code put back: it waits no more
int mir_clause_full(void);          // no more clauses can be held

// Module-level variables live at the bottom of the value stack: how many there are (for the
// entry, which puts main's frame after them).
uint32_t mir_global_count(void);
// n more slots after them (the profile's counters, registry.c): the first one's index.
uint32_t mir_global_reserve(uint32_t n);

// The program's own profile (MODAL_PROFILE_USE, registry.c): the entries and loop turns measured
// for function fn of unit u (its first clause). 0: no profile, or the profile does not know it.
// A function the profile measured hot: entries (and, with turns, loop turns) of MIR_PROFILE_HOT
// or more. (-D sets it, for experiments.)
#ifndef MIR_PROFILE_HOT
#define MIR_PROFILE_HOT 1024
#endif
int mir_profile_hot(const Unit *u, SymId fn, int with_turns);
uint64_t mir_profile_hash(void); // of the profile's files (0: none): part of the cache's keys

#endif // MODAL_V2_MIR_H
