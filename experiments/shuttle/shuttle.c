// shuttle.c: a compiler with one tape and two sweeps, for a small part of Modal.
//
//   ahead()  reads the text once, left to right, and writes the tape: names, types, constants and every
//            simplification that needs only the PAST (what was already read) happen here.
//   back()   reads the tape once, right to left, and writes machine code, last instruction first: what is
//            alive, what is dead, registers and every choice that needs only the FUTURE happen here.
//
// There is no tree, no second form and no pass over the whole program. x86-64, Linux.
//   shuttle [--run|--lazy|--check|--keep FILE|--kept|--out FILE|--tape|--c|--scan|--prove|--edit NEW|--code FILE] [--no-inline|--patch [--pad=N]|--no-pin|--no-lift|--no-fuse|--no-lanes] [--jobs=N] [--turns=N] [--stats] FILE
#define _GNU_SOURCE
#include <errno.h>
#include <emmintrin.h>
#include <fcntl.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t i64;
typedef int32_t i32;

enum { T_NIL, T_BOOL, T_U8, T_U16, T_U32, T_U64, T_I8, T_I16, T_I32, T_I64, T_LIT };
static const char *const t_name[] = {"nil", "bool", "u8", "u16", "u32", "u64", "i8", "i16", "i32", "i64", "a number"};
static const u8 t_bits[] = {0, 8, 8, 16, 32, 64, 8, 16, 32, 64, 64};
static int is_signed(int t) { return t >= T_I8 && t <= T_I64; }
static int is_num(int t) { return t >= T_U8; }
static i64 fit(int t, i64 v) // the value as its type holds it, widened to 64 bits
{
    int s = 64 - t_bits[t];
    if (t == T_BOOL) return v != 0;
    return is_signed(t) ? (i64)((u64)v << s) >> s : (i64)((u64)v << s >> s);
}

// ---- the operations, each written once: the fold of ahead() and the proof of back() run these same lines
//   OP(name, commutes, the value over A and B, S: is the type signed)
#define OPS(OP) \
    OP(ADD, 1, (i64)((u64)A + (u64)B)) \
    OP(SUB, 0, (i64)((u64)A - (u64)B)) \
    OP(MUL, 1, (i64)((u64)A * (u64)B)) \
    OP(DIV, 0, !S ? (i64)((u64)A / (u64)B) : B == -1 ? (i64)(0 - (u64)A) : A / B) \
    OP(SHL, 0, (i64)((u64)A << B)) \
    OP(SHR, 0, (i64)((u64)A >> B)) \
    OP(EQ, 1, A == B) \
    OP(NE, 1, A != B) \
    OP(LT, 0, S ? A < B : (u64)A < (u64)B) \
    OP(GE, 0, S ? A >= B : (u64)A >= (u64)B) \
    OP(LE, 0, S ? A <= B : (u64)A <= (u64)B) \
    OP(GT, 0, S ? A > B : (u64)A > (u64)B)
enum {
#define OP(n, c, e) n,
    OPS(OP)
#undef OP
        N_PURE,
    KONST = N_PURE, // b: 64 bits
    PARAM,          // a: which
    LDV, STV,       // a module variable: b its place in the data (STV: a the value, or imm in b and place in a)
    LDX, STX,       // an element: a the index, b the base (STX: b low the value, b high the base)
    BOUND,          // a the index, b the length
    DECL, SET,      // a variable: a which, b the value; cc 1: its first value
    CMP, JF,        // CMP a b, then JF: cc the relation, a the label it goes to when the relation is false
    JMP, LABEL,     // a: the label
    HEAD, TOP,      // where a loop begins (its condition), and where its body does
    KEEP, NEXT, BACK, // a value the loop needs at its end; i != b ? i += 1 : leave; the way back
    SITE,             // b: the place in the text of the line above, which the processor may stop
    ZERO,             // an array of the frame begins: a its place there, b its bytes
    ARG, CALL, PRT, RET,
    CSET,  // after a CMP: the variable a takes the value b if the relation cc holds, and no one jumps (--select)
    AGAIN, // the a ARG lines above are the parameters now, and the body begins again (--again)
    LANE,  // one line of what a loop does to four elements at once: cc an operation, KONST, PARAM (a: a value from outside), LDX or STX (b: the place, and above it whose array); a and b count from the first of these lines
    LANES, // the a LANE lines above, for the b elements: ty the type of the sum of the last one, or T_NIL; cc: it may be below zero
    N_OPS
};
static const char *const op_name[] = {
#define OP(n, c, e) #n,
    OPS(OP)
#undef OP
    "KONST", "PARAM", "LDV", "STV", "LDX", "STX", "BOUND", "DECL", "SET", "CMP", "JF", "JMP", "LABEL", "HEAD", "TOP", "KEEP", "NEXT", "BACK", "SITE", "ZERO", "ARG", "CALL", "PRT", "RET", "CSET", "AGAIN", "LANE", "LANES"};
static i64 kernel(int op, int t, i64 A, i64 B)
{
    int S = is_signed(t);
    switch (op) {
#define OP(n, c, e) \
    case n: return op >= EQ ? (e) : fit(t, (e));
        OPS(OP)
#undef OP
    }
    return 0;
}
static const u8 commutes[] = {
#define OP(n, c, e) c,
    OPS(OP)
#undef OP
};
static int flip(int cc) { return cc == LT ? GT : cc == GT ? LT : cc == LE ? GE : cc == GE ? LE : cc; } // a cc b == b flip a
static int negate(int cc) { static const u8 n[] = {[EQ] = NE, [NE] = EQ, [LT] = GE, [GE] = LT, [LE] = GT, [GT] = LE}; return n[cc]; }

typedef struct { u8 op, ty, imm, cc; u32 a; i64 b; } Node; // 16 bytes; imm: b is a number, not a reference
#define VAR 0x80000000u                                    // a reference is a place on the tape, or a variable
typedef struct { u32 decl; int base; u32 w; u8 ty; u8 entry; i64 max; u8 known; } Var; // entry: the address of an array of the module (1) or of the frame (2), made once at the entry

typedef struct {
    Node *t; Var *v; u32 *calls, *w;
    u32 n, nv, ncalls, nlabels, wrap, ncross, arrays, again;
} Tape;

// ---- the program: what every body may read, sealed before the first body is read
typedef struct { u64 h; u32 pos, len; } Name;
typedef struct {
    Name name; u32 params, body, end, of; _Atomic(u8 *) entry; _Atomic(Tape *) tape;
    u8 np, ret, pty[6], pmut, ntypes : 3, small : 1, early : 1, bad, fits, types[4]; // pmut: a bit for each; ntypes: its first parameters are types; types, of: this one was made of `of` with these (the template itself: its line of type_names); fits: its code without the ret, when it can take the place of the call itself
} Fn;
_Static_assert(sizeof(Fn) == 64, "what every function costs, called or not");
typedef struct { Name name; u8 ty, konst, known; u32 at, count, init; i64 k; } Global;
static const char *text; static u32 text_len;
static Fn *fns; static u32 nfns; static _Atomic u32 nall; // the functions of the text, and after them the ones made of a signature
static Global globals[4096]; static u32 nglobals;
static u64 (*type_names)[4]; static u32 ntemplates; // of the functions with types for parameters, the names of the types
static u64 *names_of(const Fn *f) { u32 k; memcpy(&k, fns[f->of].types, 4); return type_names[k]; }
static struct { u32 tag, id; } *names; static u32 names_mask; // id: 1 + function, or 1 + global | VAR
static i64 opt_turns = 100000000;
static int opt_pad, opt_inline = 1, opt_lazy, opt_stats, opt_patch, opt_edit, opt_lift = 1, opt_pin = 1, opt_again, opt_select, opt_fuse = 1, opt_lanes = 1, opt_deliver; // fuse 0: every `map` writes its array; pin 0: what crosses a jump lives in the frame, to measure what the registers of loops are worth
#define DATA_MAX (256u << 20)
#define CODE_MAX (1024u << 20)
static u8 *code_x, *data_x; static i64 to_x; // code as it runs; data; what to add to a written place to get where it runs
static u8 *code_w; static _Atomic u32 data_n;
static _Atomic i64 code_left; // where workers write; from the middle of the code memory to its start. The other half is the program, in the order of its text
static u32 code_lo; // where the program begins
typedef struct { u32 lo, hi, h0, h1, s0, s1, r0, r1, frame; u8 who; } Piece; static Piece *pieces; // --out: where each function is, and its holes, stops and distances

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static void die(const char *f, ...) { va_list a; va_start(a, f); vfprintf(stderr, f, a); va_end(a); fputc('\n', stderr); exit(1); }
static const char *file_name;
static int col_of(u32 pos) { u32 at = pos; while (at && text[at - 1] != '\n') at--; return (int)(pos - at) + 1; }
static int line_of(u32 pos) { int n = 1; for (u32 i = 0; i < pos; i++) n += text[i] == '\n'; return n; }

// ---- a worker: the memory of the two sweeps, used again for every body
typedef struct { u8 k, ty, cc; i64 v; u32 a; u8 imm; } Val; // k: 0 nothing, 1 a number, 2 a reference, 3 a comparison not yet made, 4 an array of the frame, 5 an array promised, 6 an array of the module
typedef struct { u32 h; int prev; Val v; u8 ty, mut; u32 pos, len; } Local;
typedef struct { u32 at, fn : 31, tail : 1; } Hole; // the 4 bytes of a call whose function had no place yet
typedef struct { u32 at, pos, len; } Stop; // an instruction the processor may refuse, and where it came from; len: of the array, or 0
typedef struct { u32 k0, k1, hi, lo, h0, h1, s0, s1, r0, r1; } Seg; // the functions k0 to k1, written side by side by one worker
typedef struct { u32 head, n, id, cap, around; u32 *keep; } Loop; // around: how many the loop outside had to keep when this one began
typedef struct { u32 who, whom; } Asked; // `who` asked whether `whom` could be copied into it
typedef struct { u32 body, count; u64 x; i64 fn; Val from; u8 ty, open, alone, named; int loc; } Promise; // `ys := map(xs, f)`, and nobody has read ys yet. body: where the text of f begins; x: the name of what it is given, or fn; from: the array, maybe also a promise
typedef struct { const char *p; u32 tk, pos, len, nl; u64 h; i64 num; int paren; } Place; // where the reading is
typedef struct Worker {
    const char *p; u32 tk, pos, len, nl; u64 h; i64 num; int paren; // the token in hand
    Tape T; u32 cap, vcap, barrier, lastcall, fn, no_reuse_lo, no_reuse_hi; int dead;
    u32 *stamp, *vstamp; u32 loop_ids, tail; u8 aimed[16384]; int no_tail, keeping, nowrap, counted; Loop loops[16]; int depth;
    Local loc[1024]; int nloc; int bucket[256];
    const Fn *made_of; // the names of its types
    Tape *into; // the tape of a callee being offered
    Promise made_later[32]; int npromises, fx, ways, literal; u32 fused, stored, laned; // fx: what was just read may stop the program or change something; ways: it has a jump
    // back()
    u8 *e, *lim; int *nl_, *vl_; u8 *full; int above; /* the code being written goes before the frame is made */ u8 *labels[4096 * 4]; u32 owner[16]; u32 freeregs, used, frame, cp; // full: someone reads more than its low bits, so it is widened to 64
    Hole *holes; u32 nholes, hcap; Stop *stops; u32 nstops, scap; Asked *asks; u32 nasks, acap; u32 (*marks)[2]; u32 nmarks, mcap; /* the calls in holes, up to where, of which body: only for --edits */ u32 *rels; u32 nrels, rcap; // rels: the distances that change when the code moves
    Seg *segs; u32 nsegs, gcap, cur; int seg_on; char *strs; u32 nstrs, tcap; struct { u8 *at; u32 a, n; } says[512]; int nsays; // the texts it prints, written below its code
    struct { struct { u32 ref; u8 reg; int slot; } pull[16], push[16]; int npull, npush; u8 *patch[4]; int np; } lb[16]; int ld;
    struct { u8 *at; u32 pos, len; } cold[256]; int ncold; u8 *back_to[256]; int nback; // back_to: the jumps to the beginning of the body
    jmp_buf bail; char msg[160]; u32 msg_pos; struct Err *errs;
    u32 nodes, bodies, again, lifted; char *tapes; size_t tapes_left;
    pthread_t th; struct Stage *st; int fixed; // stages.c: the memory of its passes; the places are already chosen
} Worker;
#ifdef STAGED // stages.c includes this file: the same scanner, operations, encoder and end, with a tree, passes and an allocator in the middle
#define FIXED(w) ((w)->fixed)
static void staged(Worker *w, u32 f); static void places(Worker *w, Tape *T, u32 f); static void places_begin(Worker *w, const Tape *T); static void places_wrap(Worker *w, u32 i);
#ifdef PHASES
static void say_phases(void); static void code_done(Worker *w);
#endif
#define FORWARD(w, f) do { if ((w)->counted) ahead(w, f); else staged(w, f); } while (0)
#else
#define FIXED(w) 0
#define FORWARD(w, f) ahead(w, f)
#endif
struct Err { struct Err *next; u32 pos; char msg[160]; };
static void fail(Worker *w, u32 pos, const char *f, ...)
{
    va_list a; va_start(a, f); vsnprintf(w->msg, sizeof w->msg, f, a); va_end(a);
    w->msg_pos = pos; longjmp(w->bail, 1);
}

// ---- tokens: made as they are read, never kept
enum { K_END, K_NAME, K_NUM, K_STR, K_DEF, K_RANGE, K_EQ, K_NE, K_LE, K_GE, K_IF, K_ELSE, K_FOR, K_RETURN, K_AND, K_OR, K_TRUE, K_FALSE };
#ifdef ONE_BYTE // one byte at a time, to measure what the other way is worth
#define H1(h, c) (((h) ^ (u8)(c)) * 0x100000001b3ull)
static u32 name_at(const char *p, u64 *h) { const char *s = p; *h = 0xcbf29ce484222325ull; while ((*p | 32) - 'a' < 26u || *p - '0' < 10u || *p == '_') *h = H1(*h, *p), p++; return (u32)(p - s); }
#else
static u32 name_at(const char *p, u64 *h) // how long the name is, and its number of 64 bits
{
    u32 n = 0;
    for (;;) {
        __m128i x = _mm_loadu_si128((const __m128i *)(p + n)), l = _mm_sub_epi8(_mm_or_si128(x, _mm_set1_epi8(32)), _mm_set1_epi8('a')), d = _mm_sub_epi8(x, _mm_set1_epi8('0'));
        __m128i in = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(_mm_min_epu8(l, _mm_set1_epi8(25)), l), _mm_cmpeq_epi8(_mm_min_epu8(d, _mm_set1_epi8(9)), d)), _mm_cmpeq_epi8(x, _mm_set1_epi8('_')));
        u32 out = (u32)_mm_movemask_epi8(in) ^ 0xffff; if (out) { n += (u32)__builtin_ctz(out); break; } n += 16;
    }
    u64 a = n * 0x9e3779b97f4a7c15ull, v; u32 i = 0;
    for (; i + 8 <= n; i += 8) memcpy(&v, p + i, 8), a = (a ^ v) * 0xff51afd7ed558ccdull, a ^= a >> 32;
    if (n & 7) memcpy(&v, p + i, 8), v &= ~0ull >> (64 - (n & 7) * 8), a = (a ^ v) * 0xff51afd7ed558ccdull, a ^= a >> 32;
    *h = a; return n;
}
#endif
static u64 hash_of(const char *s) { char b[64] = {0}; u64 h; memcpy(b, s, strlen(s)); name_at(b, &h); return h; }
static u64 kw[8]; static u8 cls[256]; // 1 letter, 2 digit, 4 blank
static void next(Worker *w)
{
    const char *p = w->p; w->nl = 0;
    for (;;) {
        while (*p == ' ' || *p == '\t' || *p == '\r') p++;
        if (*p == '\n') { w->nl = 1; p++; continue; }
        if (*p == '-' && p[1] == '-') { while (*p && *p != '\n') p++; continue; }
        if (*p == '-' && p[1] == '{') { p += 2; while (*p && !(*p == '}' && p[1] == '-')) p++; p += *p ? 2 : 0; continue; }
        break;
    }
    const char *s = p; w->pos = (u32)(p - text);
    u8 c = (u8)*p;
    if (cls[c] & 1) {
        u64 h; w->len = name_at(p, &h); p += w->len; w->h = h; w->tk = K_NAME;
        if (w->len <= 6 && c <= 't') // a reserved word begins with a, e, f, i, o, r or t
            for (int i = 0; i < 8; i++) if (h == kw[i]) w->tk = K_IF + i;
    } else if (cls[c] & 2) {
        u64 v = 0; do { u64 d = (u64)(*p++ - '0'); if (v > (~0ull - d) / 10) fail(w, w->pos, "this number does not fit in 64 bits"); v = v * 10 + d; } while (cls[(u8)*p] & 2);
        w->num = (i64)v; w->tk = K_NUM;
    } else if (c == '"') {
        p++; while (*p && *p != '"') p += *p == '\\' ? 2 : 1;
        w->len = (u32)(p - s - 1); p++; w->tk = K_STR;
    } else if (!c) w->tk = K_END;
    else {
        p++; w->tk = c;
        if (*p == '=') { u32 t = c == ':' ? K_DEF : c == '=' ? K_EQ : c == '!' ? K_NE : c == '<' ? K_LE : c == '>' ? K_GE : 0; if (t) w->tk = t, p++; }
        else if (c == '.' && *p == '.') w->tk = K_RANGE, p++;
    }
    w->p = p;
}
static int accept(Worker *w, u32 tk) { if (w->tk != tk) return 0; next(w); return 1; }
static void expect(Worker *w, u32 tk, const char *what) { if (!accept(w, tk)) fail(w, w->pos, "expected %s", what); }
static void seek(Worker *w, u32 pos) { w->p = text + pos; next(w); }
static u64 type_hash[12];
static int type_word(Worker *w)
{
    if (w->made_of && w->tk == K_NAME) for (int i = 0; i < w->made_of->ntypes; i++) if (w->h == names_of(w->made_of)[i]) return w->made_of->types[i];
    if (w->tk != K_NAME || w->len > 4) return 0;
    for (int i = T_BOOL; i < 11; i++) if (w->h == type_hash[i]) return i == 10 ? T_I32 : i;
    return 0;
}
static u64 print_hash, map_hash, fold_hash;
static u32 spread(u64 h) { return (u32)(h * 0x9e3779b97f4a7c15ull >> 32) & names_mask; }
static u32 tag_of(u64 h) { return (u32)(h * 0x9e3779b97f4a7c15ull); } // the half that the place does not say: the whole name is compared once, where it is written
static int is_name(u32 id, u64 h) { return id == 0x7fffffff ? h == print_hash || h == map_hash || h == fold_hash : (id & VAR ? globals[(id & ~VAR) - 1].name.h : fns[id - 1].name.h) == h; } // the last letters move few of the bits of h
static u32 lookup(u64 h)
{
    const u32 t = tag_of(h);
    for (u32 i = spread(h);; i = (i + 1) & names_mask)
        if (!names[i].id || (names[i].tag == t && is_name(names[i].id, h))) return names[i].id;
}

// ================================================================ ahead: from the text to the tape
static u32 raw(Worker *w, Node d)
{
    Tape *T = &w->T;
    if (T->n == w->cap) {
        w->cap = w->cap ? w->cap * 2 : 4096;
        T->t = realloc(T->t, w->cap * sizeof *T->t); T->w = realloc(T->w, w->cap * 4);
        T->calls = realloc(T->calls, w->cap * 4); w->stamp = realloc(w->stamp, w->cap * 4); w->nl_ = realloc(w->nl_, w->cap * sizeof *w->nl_); w->full = realloc(w->full, w->cap);
    }
    T->w[T->n] = 0; w->stamp[T->n] = 0;
    T->t[T->n] = d;
    return T->n++;
}
static u32 new_var(Worker *w, int ty)
{
    Tape *T = &w->T;
    if (T->nv == w->vcap) { w->vcap = w->vcap ? w->vcap * 2 : 512; T->v = realloc(T->v, w->vcap * sizeof *T->v); w->vstamp = realloc(w->vstamp, w->vcap * 4); w->vl_ = realloc(w->vl_, w->vcap * sizeof *w->vl_); }
    T->v[T->nv] = (Var){.decl = T->n, .ty = (u8)ty}; w->vstamp[T->nv] = 0;
    return T->nv++;
}
// The whole of "loop-aware liveness": a loop that reads something made before it says so once, at its end.
static void use(Worker *w, u32 r)
{
    Tape *T = &w->T; u32 def = r & VAR ? T->v[r ^ VAR].decl : r, *st = r & VAR ? &w->vstamp[r ^ VAR] : &w->stamp[r];
    *(r & VAR ? &T->v[r ^ VAR].w : &T->w[r]) += 1u << (3 * (w->depth > 8 ? 8 : w->depth));
    if (def < w->lastcall && !(*st & 1)) *st |= 1, T->ncross++;
    if (!w->depth) return;
    Loop *l = &w->loops[w->depth - 1];
    if (def < l->head && *st >> 1 != l->id) { *st = l->id << 1 | (*st & 1); if (l->n == l->cap) l->keep = realloc(l->keep, (l->cap *= 2) * 4); l->keep[l->n++] = r; }
}
#define SMALL 128 // an array of up to these bytes is cleared where it is made, without a call
static u32 put(Worker *w, int op, int ty, int cc, u32 a, int imm, i64 b)
{
    if (w->dead) return 0;
    if (op < N_PURE || op == LDX || op == BOUND || op == CMP || op == ARG || op == STX || (op == STV && !imm)) use(w, a);
    if (!imm && (op < N_PURE || op == SET || op == CMP || op == RET || op == NEXT || op == STX || op == BOUND)) use(w, (u32)b);
    if (op == CALL || op == PRT || op == LANES || (op == ZERO && b > SMALL)) { u32 i = raw(w, (Node){(u8)op, (u8)ty, (u8)imm, (u8)cc, a, b}); w->T.calls[w->T.ncalls++] = i; w->lastcall = i; return i; }
    return raw(w, (Node){(u8)op, (u8)ty, (u8)imm, (u8)cc, a, b});
}
typedef __int128 Wide;
// A number that has no type yet has its sign: `a` says that v is below zero, and without it v is a number of 64 bits with no sign.
static Wide wide_of(Val v) { return v.a ? (Wide)v.v : (Wide)(u64)v.v; }
static Val num(int ty, i64 v) { return (Val){.k = 1, .ty = (u8)ty, .v = v}; }
static Val ref(int ty, u32 r) { return (Val){.k = 2, .ty = (u8)ty, .v = r}; }
static u32 as_ref(Worker *w, Val v) { return v.k == 2 ? (u32)v.v : put(w, KONST, v.ty, 0, 0, 1, v.v); }
static int is32(i64 v) { return v == (int32_t)v; }
static int log2_of(i64 v) { return v > 0 && !(v & (v - 1)) ? __builtin_ctzll((u64)v) : -1; }

// Everything that needs only what is already on the tape: constants, identities, and the same thing asked twice.
static Val op2(Worker *w, int op, int ty, Val a, Val b)
{
    if (ty == T_LIT && a.k == 1 && b.k == 1 && op != SHL && op != SHR && !(op == DIV && !b.v)) {
        Wide A = wide_of(a), B = wide_of(b), x = 0;
        switch (op) { case ADD: x = A + B; break; case SUB: x = A - B; break; case MUL: if (__builtin_mul_overflow(A, B, &x)) x = (Wide)1 << 100; break; case DIV: x = A / B; break; case EQ: x = A == B; break; case NE: x = A != B; break; case LT: x = A < B; break; case GE: x = A >= B; break; case LE: x = A <= B; break; case GT: x = A > B; break; }
        if (x > (Wide)~0ull || x < (Wide)INT64_MIN) fail(w, w->pos, "this number does not fit in 64 bits");
        Val v = num(op >= EQ ? T_BOOL : ty, (i64)x); v.a = x < 0; return v;
    }
    if (w->dead) return num(op >= EQ ? T_BOOL : ty, 0);
    if (a.k == 1 && b.k == 1 && !(op == DIV && b.v == 0)) return num(op >= EQ ? T_BOOL : ty, kernel(op, ty, a.v, b.v));
    if (a.k == 1 && commutes[op]) { Val t = a; a = b; b = t; }
    if (a.k == 1 && op >= EQ) { Val t = a; a = b; b = t; op = flip(op); }
    if (b.k == 1) {
        i64 k = b.v;
        if (op == SUB) op = ADD, k = (i64)(0 - (u64)k); // the result is fitted to its type anyway
        if (a.k == 2 && !(a.v & VAR) && op == ADD && t_bits[ty] == 64) { // (x + 1) + 2
            Node *d = &w->T.t[a.v];
            if (d->op == ADD && d->imm && d->ty == ty && !(d->a & VAR)) k = (i64)((u64)k + (u64)d->b), a = ref(ty, d->a); // not of a variable: it may have changed since
        }
        if (k == 0 && (op == ADD || op == SHL || op == SHR)) return a;
        if (op == MUL) { if (k == 0) return num(ty, 0); if (k == 1) return a; int s = log2_of(k); if (s > 0) op = SHL, k = s; }
        if (op == DIV) { if (k == 1) return a; int s = log2_of(k); if (s > 0 && !is_signed(ty)) op = SHR, k = s; }
        b.v = k;
    }
    if (op >= EQ) return (Val){.k = 3, .ty = (u8)ty, .cc = (u8)op, .a = as_ref(w, a), .imm = b.k == 1 && is32(b.v), .v = b.k == 1 && !is32(b.v) ? (i64)as_ref(w, b) : b.v};
    u32 ra = as_ref(w, a); int imm = b.k == 1 && is32(b.v) && (op != DIV || (is_signed(ty) && b.v > 1 && log2_of(b.v) > 0)); i64 bv = b.k == 1 && !imm ? (i64)as_ref(w, b) : b.v;
    if (!(ra & VAR) && (imm || !((u32)bv & VAR)) && op != DIV) // seen already, on a way that always passes there?
        for (u32 i = w->T.n, lo = w->barrier > i - (i < 12 ? i : 12) ? w->barrier : i - (i < 12 ? i : 12); i-- > lo;) {
            Node *d = &w->T.t[i];
            if (d->op == op && d->a == ra && d->b == bv && d->imm == imm && d->ty == ty && !(i >= w->no_reuse_lo && i < w->no_reuse_hi)) return ref(ty, i);
        }
    u32 r = put(w, op, ty, 0, ra, imm, bv);
    return ref(ty, r);
}
static u32 new_label(Worker *w) { if (w->T.nlabels >= 16000) fail(w, w->pos, "too many branches"); w->aimed[w->T.nlabels] = 0; return w->T.nlabels++; }
// A label that nothing alive jumps to is not a place: what is dead before it is dead after it, and what is known before it is known after it.
static void label(Worker *w, u32 l) { if (!w->aimed[l]) return; w->dead = 0; raw(w, (Node){.op = LABEL, .a = l}); w->barrier = w->T.n; }
static void jump(Worker *w, u32 l) { if (w->dead) return; put(w, JMP, 0, 0, l, 1, 0); w->aimed[l] = 1; w->dead = 1; }
static void set(Worker *w, u32 v, Val x, int first) { if (x.k == 1 && !is32(x.v)) x = ref(x.ty, as_ref(w, x)); put(w, SET, w->T.v[v].ty, first, v, x.k == 1, x.v); }
static void jump_false(Worker *w, Val c, u32 l)
{
    if (c.k == 1) { if (!c.v) jump(w, l); return; }
    if (c.k == 2) c = (Val){.k = 3, .ty = T_BOOL, .cc = NE, .a = (u32)c.v, .imm = 1, .v = 0};
    put(w, CMP, c.ty, c.cc, c.a, c.imm, c.v); put(w, JF, c.ty, c.cc, l, 1, 0); if (!w->dead) w->aimed[l] = 1;
}
static Val made(Worker *w, Val v) // a comparison becomes a value only when someone keeps it
{
    if (v.k == 3) { u32 r = put(w, v.cc, v.ty, 0, v.a, v.imm, v.v); return ref(T_BOOL, r); }
    return v;
}
static Val typed(Worker *w, Val v, int ty, u32 pos)
{
    v = made(w, v);
    if (v.ty == T_LIT && is_num(ty)) { if (fit(ty, v.v) != v.v || (v.a ? !is_signed(ty) : is_signed(ty) && v.v < 0)) fail(w, pos, v.a ? "%lld does not fit in %s" : "%llu does not fit in %s", (long long)v.v, t_name[ty]); v.ty = (u8)ty; v.a = 0; }
    if (v.ty != ty) fail(w, pos, "expected %s, got %s", t_name[ty], t_name[v.ty]);
    return v;
}

static Val expr(Worker *w, int prec);
static Val load_global(Worker *w, int ty, u32 at);
static void store_global(Worker *w, int ty, u32 at, Val x);
static Tape *offered(Worker *w, u32 f);
static Local *local_of(Worker *w, u64 h) { for (int i = w->bucket[h & 255]; i; i = w->loc[i].prev) if (w->loc[i].h == (u32)(h >> 8)) return &w->loc[i]; return 0; }
static void given_name(Worker *w, u64 h, u32 pos, Val v, int ty, int mut) // of `x: ..`: it may hide another
{
    if (w->nloc == 1023) fail(w, pos, "too many names");
    w->loc[++w->nloc] = (Local){.h = (u32)(h >> 8), .prev = w->bucket[h & 255], .v = v, .ty = (u8)ty, .mut = (u8)mut, .pos = (u32)(h & 255)};
    w->bucket[h & 255] = w->nloc;
}
static void bind(Worker *w, u64 h, u32 pos, Val v, int ty, int mut)
{
    if (local_of(w, h) || lookup(h)) fail(w, pos, "this name is taken");
    given_name(w, h, pos, v, ty, mut);
}
static void unbind(Worker *w, int to) { for (; w->nloc > to; w->nloc--) w->bucket[w->loc[w->nloc].pos] = w->loc[w->nloc].prev; }

static void chosen_by(Worker *w, Val c, const u32 *v, const u32 *x, u32 n) // variable v[k] becomes x[k] if c holds: a comparison, and moves that do not jump
{
    put(w, CMP, c.ty, c.cc, c.a, c.imm, c.v);
    for (u32 k = 0; k < n; k++) { use(w, v[k] | VAR); use(w, x[k]); raw(w, (Node){.op = CSET, .ty = c.ty, .cc = c.cc, .a = v[k] | VAR, .b = x[k]}); }
}
static int harmless(const Node *d) { return (d->op < N_PURE && d->op != DIV) || d->op == KONST || d->op == LDV; } // may be made even when nobody asked
// `if c { v = x }`, read again when it closes: a few harmless lines and one or two variables. The lines are made always, and only the variables wait for c.
static void select_(Worker *w, u32 from, u32 j, u32 no)
{
    Tape *T = &w->T; u32 n = T->n, p = j, x[2], v[2];
    if (!opt_select || w->dead || j < from + 2 || n == j || T->t[j - 1].op != JF || T->t[j - 1].a != no || T->t[j - 2].op != CMP) return;
    for (u32 i = from; i < j - 1; i++) if ((T->t[i].op == JF || T->t[i].op == JMP) && T->t[i].a == no) return;
    while (p < n && harmless(&T->t[p])) p++;
    u32 k = n - p; if (!k || k > 2 || p - j > 4) return;
    for (u32 i = p; i < n; i++) if (T->t[i].op != SET || T->t[i].cc) return;
    Node t[8]; u32 tw[8], st[8]; memcpy(t, T->t + j - 2, (n - j + 2) * sizeof *t); memcpy(tw, T->w + j - 2, (n - j + 2) * 4); memcpy(st, w->stamp + j - 2, (n - j + 2) * 4);
#define NEW(r) ((r) & VAR || (r) < j ? (r) : (r) - 2)
    T->n = j - 2;
    for (u32 i = 2; i < 2 + p - j; i++) { Node d = t[i]; if (d.op < N_PURE) { d.a = NEW(d.a); if (!d.imm) d.b = NEW((u32)d.b); } u32 at = raw(w, d); T->w[at] = tw[i]; w->stamp[at] = st[i]; }
    for (u32 i = 0; i < k; i++) { const Node *d = &t[p - j + 2 + i]; v[i] = d->a; x[i] = d->imm ? put(w, KONST, d->ty, 0, 0, 1, d->b) : NEW((u32)d->b); }
#undef NEW
    chosen_by(w, (Val){.k = 3, .ty = t[0].ty, .cc = t[1].cc, .a = t[0].a, .imm = t[0].imm, .v = t[0].b}, v, x, k); w->aimed[no] = 0;
}

// Copying a small callee is reading its tape instead of its text: every line goes through the same fold.
// A parameter and a variable are whole: who reads 32 bits of a u8 of theirs finds a u8. A line that made one leaves what it likes above it, so before it takes their place it is asked to be whole.
static Val whole(Worker *w, Val v) { if (v.k == 2 && !w->dead && !((u32)v.v & VAR) && t_bits[v.ty] < 32 && w->T.t[v.v].op < N_PURE && w->T.t[v.v].ty != T_U64) v.v = put(w, ADD, T_U64, 0, (u32)v.v, 1, 0); return v; }
static Val copy(Worker *w, const Tape *g, Val *arg, int ret)
{
    Val map[64], is[64]; u8 sets[64] = {0}; u32 v0 = w->T.nv, l0 = w->T.nlabels, out = 0, end = 0, given = 0, was = 0, now_ = 0; int rets = 0; // is: of a variable written once, where it is born, what was written; given: the ways out that are reached
    for (u32 i = 0; i < g->nv && i < 64; i++) is[i].k = 0;
    for (u32 i = 0; i < g->n; i++) { const Node *d = &g->t[i]; rets += d->op == RET; u32 v = d->op == CSET ? d->a & ~VAR : d->a; if ((d->op == SET || d->op == CSET) && v < 64) sets[v] += sets[v] < 2; }
    int many = rets > 1 || g->t[g->n - 1].op != RET;
    if (l0 + g->nlabels + 1 >= 16000) fail(w, w->pos, "too many branches");
    memset(w->aimed + w->T.nlabels, 0, g->nlabels); w->T.nlabels += g->nlabels; Val res = num(ret, 0);
    for (u32 i = 0; i < g->nv; i++) new_var(w, g->v[i].ty);
    if (many) { end = new_label(w); if (ret) { out = new_var(w, ret); raw(w, (Node){.op = DECL, .a = out}); } }
#define REF(r) ((r) & VAR ? ((r) ^ VAR) < 64 && is[(r) ^ VAR].k ? is[(r) ^ VAR] : ref(g->v[(r) ^ VAR].ty, (r) + v0) : map[r])
#define B(d) ((d)->imm ? num((d)->ty, (d)->b) : REF((u32)(d)->b))
    for (u32 i = 0; i < g->n; i++) {
        const Node *d = &g->t[i];
        if (d->op == LABEL) { label(w, d->a + l0); continue; }
        if (w->dead) continue;
        switch (d->op) {
        case DECL: raw(w, (Node){.op = DECL, .a = d->a + v0}); break;
        case PARAM: map[i] = whole(w, arg[d->a]); break;
        case KONST: map[i] = num(d->ty, d->b); break;
        case SET:
            if (d->a < 64 && sets[d->a] == 1 && d->cc) { Val x = B(d); if (x.k == 1 || (x.k == 2 && (!((u32)x.v & VAR) || (!d->imm && !((u32)d->b & VAR) && g->t[(u32)d->b].op == PARAM)))) { is[d->a] = whole(w, x); is[d->a].ty = g->v[d->a].ty; break; } } // it never changes: no variable
            w->T.v[d->a + v0].decl = d->cc ? w->T.n : w->T.v[d->a + v0].decl; set(w, d->a + v0, B(d), d->cc); break;
        case LDV: map[i] = load_global(w, d->ty, (u32)d->b); break;
        case STV: { store_global(w, d->ty, d->imm ? d->a : (u32)d->b, d->imm ? num(d->ty, d->b) : REF(d->a)); break; }
        case CMP: {
            Val c = op2(w, d->cc, d->ty, REF(d->a), B(d)); if (g->t[i + 1].op != CSET) { jump_false(w, c, g->t[++i].a + l0); break; }
            u32 x[2], v[2], k = 0; for (; i + 1 < g->n && g->t[i + 1].op == CSET; i++) { const Node *q = &g->t[i + 1]; v[k] = (q->a ^ VAR) + v0; if (c.k == 1) { if (c.v) set(w, v[k], REF((u32)q->b), 0); } else x[k++] = as_ref(w, REF((u32)q->b)); }
            if (c.k == 3) chosen_by(w, c, v, x, k);
            break;
        }
        case JMP: jump(w, d->a + l0); break;
        case RET:
            if (!ret) { if (many) jump(w, end); break; }
            if (many) { res = B(d); res.ty = (u8)ret; if (!given++) was = w->T.n; set(w, out, res, 0); if (i + 1 < g->n) jump(w, end); if (given == 1) now_ = w->T.n; }
            else res = B(d), res.ty = (u8)ret; // `return u64(a)` is a itself, with another name for its type
            break;
        case SITE: break; // the division above says if it stays
        default: {
            Val b = B(d), x; if (d->op == ADD && d->imm && !d->b && (x = REF(d->a)).k == 2) { map[i] = ref(d->ty, put(w, ADD, d->ty, 0, (u32)x.v, 1, 0)); break; } // a sum of nothing is a number cut to its type, or made whole
            u32 n = w->T.n; map[i] = op2(w, d->op, d->ty, REF(d->a), b); if (map[i].k == 3) map[i] = made(w, map[i]);
            Node *q = &w->T.t[w->T.n - 1]; if (d->op != DIV || w->T.n == n || map[i].k != 2 || (u32)map[i].v != w->T.n - 1 || q->op != DIV) break;
            if (d->cc) q->cc = d->cc; else if (b.k == 1 && b.v) q->cc = b.v == -1 ? 1 : 2; else raw(w, *(d + 1)); // by a number known here it cannot stop; else it stops where it was written
        }
        }
    }
    if (ret && given == 1 && w->T.n == now_) { w->T.n = was; w->dead = 0; return res; } // with what is known here there is one way out, and it is the last thing written: neither a variable nor a jump
    if (many) { label(w, end); if (ret) res = ref(ret, out | VAR); }
    return res;
}

static u32 data_put(const void *p, u32 n, u32 align) // the program's data: texts and module variables
{
    u32 at = atomic_fetch_add(&data_n, n + align - 1); at = (at + align - 1) & ~(align - 1);
    if (at + n > DATA_MAX) die("too much data");
    if (p) memcpy(data_x + at, p, n);
    return at;
}

static void keep_promises(Worker *w); static Val fold_call(Worker *w); static Val map_call(Worker *w); static void keep_promise(Worker *w, Promise *q);
static u32 text_put(Worker *w, const char *s, u32 n)
{
    if (w->nstrs + n > w->tcap) w->strs = realloc(w->strs, w->tcap = (w->tcap + n) * 2 + 4096);
    memcpy(w->strs + w->nstrs, s, n); w->nstrs += n; return w->nstrs - n;
}
static void print_call(Worker *w)
{
    char s[512]; u32 n = 0; int first = 1;
#define FLUSH() do { if (n) { put(w, PRT, 0, 0, text_put(w, s, n), 1, n); n = 0; } } while (0)
    while (w->tk != ')') {
        if (!first) s[n++] = ' ';
        first = 0;
        if (w->tk == K_STR) { if (w->len > 400) fail(w, w->pos, "text too long"); if (n + w->len > 500) FLUSH(); for (const char *c = text + w->pos + 1, *e = c + w->len; c < e; c++) { char x = *c; if (x == '\\') { x = *++c; if (!x || !strchr("ntr0\\\"", x)) fail(w, w->pos, "unknown escape"); x = x == 'n' ? '\n' : x == 't' ? '\t' : x == 'r' ? '\r' : x == '0' ? 0 : x; } s[n++] = x; } next(w); }
        else {
            const char *q = w->p; while (*q == ' ') q++;
            if (!((w->tk == K_NUM || w->tk == K_NAME) && (*q == ',' || *q == ')'))) FLUSH(); // what it calls may print too
            Val v = made(w, expr(w, 0)); if (v.ty == T_LIT) v.ty = !v.a && v.v < 0 ? T_U64 : T_I64; if (v.ty == T_NIL) fail(w, w->pos, "nothing to print"); FLUSH(); u32 r = as_ref(w, v); put(w, ARG, v.ty, 0, r, 1, 0); put(w, PRT, v.ty, 1, 0, 1, 0);
        }
        if (!accept(w, ',')) break;
    }
    s[n++] = '\n'; FLUSH();
}
// A function with types for parameters is one more function for every signature it is called with, and the signature is one number of 64 bits: its place in this
// table. The text is the template: the body is read again with the names of the types bound. Two workers that ask at once find the same line.
#define MADE_MAX (1u << 20)
static struct { _Atomic u64 sig; _Atomic u32 fn; } *made_table;
static void face(Worker *w, Fn *f);
static u32 made_with(Worker *w, u32 of, const u8 *types)
{
    u64 sig = 1; for (int i = 0; i < fns[of].ntypes; i++) sig = sig * 16 + types[i];
    sig = (sig << 32 | of) * 0x9e3779b97f4a7c15ull; sig ^= sig >> 29; sig *= 0xbf58476d1ce4e5b9ull; // one to one: two signatures never have the same number
    for (u32 k = (u32)(sig >> 32) & (MADE_MAX * 2 - 1);; k = (k + 1) & (MADE_MAX * 2 - 1)) {
        u64 was = 0; if (atomic_compare_exchange_strong(&made_table[k].sig, &was, sig)) {
            u32 id = atomic_fetch_add(&nall, 1); if (id - nfns >= MADE_MAX) fail(w, w->pos, "too many signatures");
            Fn *f = &fns[id], *g = &fns[of]; f->name = g->name; f->params = g->params; f->body = g->body; f->end = g->end; f->small = g->small; f->ntypes = g->ntypes; f->of = of; memcpy(f->types, types, 4);
            const Fn *mine = w->made_of; const char *p = w->p; u32 tk = w->tk, at = w->pos, len = w->len, nl = w->nl; u64 h = w->h; i64 v = w->num; w->made_of = f; seek(w, f->params); face(w, f);
            w->made_of = mine; w->p = p; w->tk = tk; w->pos = at; w->len = len; w->nl = nl; w->h = h; w->num = v; atomic_store_explicit(&made_table[k].fn, id, memory_order_release); return id;
        }
        if (was != sig) continue;
        u32 id; while (!(id = atomic_load_explicit(&made_table[k].fn, memory_order_acquire))) __builtin_ia32_pause();
        return id;
    }
}
static Val call_with(Worker *w, u32 f, Val *a);
static Val call(Worker *w, u32 f, u32 pos)
{
    Fn *g = &fns[f]; Val a[6]; int n = 0;
    if (w->into) longjmp(w->bail, 1); // only who calls nobody is offered
    w->paren++;
    if (g->ntypes) { u8 types[4] = {0}; for (int i = 0; i < g->ntypes; i++) { if (!(types[i] = (u8)type_word(w))) fail(w, w->pos, "expected a type"); next(w); if (w->tk != ')') expect(w, ',', "`,`"); } g = &fns[f = made_with(w, f, types)]; }
    for (; w->tk != ')'; n++) { if (n == g->np) fail(w, w->pos, "too many arguments"); u32 at = w->pos; a[n] = typed(w, expr(w, 0), g->pty[n], at); if (!accept(w, ',')) { n++; break; } }
    w->paren--; expect(w, ')', "`)`");
    if (n != g->np) fail(w, pos, "expected %d arguments, got %d", g->np, n);
    return call_with(w, f, a);
}
static Val call_with(Worker *w, u32 f, Val *a)
{
    Fn *g = &fns[f]; int n = g->np;
    Tape *o = opt_inline && g->small && f != w->fn && !w->into ? offered(w, f) : 0;
    if (opt_edit && opt_inline) { if (w->nasks == w->acap) w->asks = realloc(w->asks, (w->acap = w->acap ? w->acap * 2 : 1024) * sizeof *w->asks); w->asks[w->nasks++] = (Asked){w->fn, f}; }
    if (o) { for (u32 i = 0; i < o->n; i++) if (o->t[i].op == SITE) w->fx = 1; else if (o->t[i].op == STV) { w->fx = 1; keep_promises(w); break; } return copy(w, o, a, g->ret); }
    w->fx = 1; keep_promises(w); // it may write what a promise reads
    if (w->dead) return (Val){.k = g->ret ? 1 : 2, .ty = g->ret};
    for (int i = 0; i < n; i++) if (a[i].k == 1 && !is32(a[i].v)) a[i] = ref(a[i].ty, as_ref(w, a[i]));
    for (int i = 0; i < n; i++) if (a[i].k == 1) put(w, KEEP, 0, (int)i, 0, 1, a[i].v), w->T.t[w->T.n - 1].op = ARG; else put(w, ARG, a[i].ty, i, (u32)a[i].v, 0, 0);
    u32 r = put(w, CALL, g->ret, n, f, 1, 0);
    return g->ret ? ref(g->ret, r) : (Val){.k = 2, .ty = T_NIL, .v = r};
}
static Val element(Worker *w, u32 count, u32 *index) // xs[i]: the index, proved or checked
{
    u32 at = w->pos; expect(w, '[', "`[`"); w->paren++; Val i = made(w, expr(w, 0)); w->paren--; expect(w, ']', "`]`");
    if (i.ty == T_LIT) i.ty = T_U64;
    if (!is_num(i.ty) || (is_signed(i.ty))) fail(w, at, "an index is an unsigned number");
    if (i.k != 1 || w->dead) w->fx = 1;
    if (i.k == 1 && (u64)i.v >= count) fail(w, at, "index %lld of %u", (long long)i.v, count);
    if (i.k == 1) { *index = 0; return i; }
    Var *v = (u32)i.v & VAR ? &w->T.v[(u32)i.v ^ VAR] : 0;
    if (!(v && v->known && (u64)v->max < count) && !w->dead) put(w, BOUND, i.ty, 0, (u32)i.v, 1, count), raw(w, (Node){.op = SITE, .imm = 1, .b = at});
    *index = (u32)i.v;
    return i;
}
static u32 base_of(Worker *w, u32 at, int entry) // the address of an array is made once, at the entry
{
    for (u32 i = 0; i < w->T.nv; i++) if (w->T.v[i].entry == entry && w->T.v[i].base == (int)at) return i | VAR;
    u32 v = new_var(w, T_U64); w->T.v[v].entry = (u8)entry; w->T.v[v].base = (int)at; w->T.v[v].decl = 0;
    return v | VAR;
}
static Val load_global(Worker *w, int ty, u32 at) // read or written just before, and nobody called since: it is still that
{
    Tape *T = &w->T; u32 lo = w->barrier + 16 > T->n ? w->barrier : T->n - 16;
    if (!w->dead) for (u32 i = T->n; i-- > lo;) {
        Node *d = &T->t[i]; if (d->op == CALL || d->op == STX || d->op == LANES || (i >= w->no_reuse_lo && i < w->no_reuse_hi)) break;
        if (d->op == LDV && (u32)d->b == at) return ref(ty, i);
        if (d->op == STV && (d->imm ? d->a : (u32)d->b) == at) { if (d->imm) return num(ty, d->b); if (d->a & VAR) break; return ref(ty, d->a); }
    }
    return ref(ty, put(w, LDV, ty, 0, 0, 1, at));
}
static void store_global(Worker *w, int ty, u32 at, Val x) { keep_promises(w); if (x.k == 1 && is32(x.v)) put(w, STV, ty, 0, at, 1, x.v); else put(w, STV, ty, 0, as_ref(w, x), 0, at); }
static Val load_element(Worker *w, int ty, u32 count, u32 at, int entry)
{
    u32 r; Val i = element(w, count, &r);
    if (i.k == 1 && entry == 1) return ref(ty, put(w, LDV, ty, 0, 0, 1, at + i.v * (t_bits[ty] / 8)));
    if (w->dead) return num(ty, 0);
    r = as_ref(w, i); u32 base = base_of(w, at, entry); use(w, base);
    return ref(ty, put(w, LDX, ty, 0, r, 1, base));
}
static void store_element(Worker *w, int ty, u32 count, u32 at, int entry)
{
    u32 r; Val i = element(w, count, &r); expect(w, '=', "`=`"); u32 pos = w->pos; Val x = typed(w, expr(w, 0), ty, pos);
    if (w->dead) return;
    keep_promises(w);
    if (i.k == 1 && entry == 1) { u32 p = at + (u32)i.v * (t_bits[ty] / 8); store_global(w, ty, p, x); return; }
    r = as_ref(w, i); u32 v = as_ref(w, x), base = base_of(w, at, entry); use(w, base);
    u32 n = put(w, STX, ty, 0, r, 0, v); w->T.t[n].b = (i64)((u64)v | (u64)base << 32);
}
static Val name_value(Worker *w)
{
    if (w->made_of) for (int i = 0; i < w->made_of->ntypes; i++) if (w->h == names_of(w->made_of)[i]) { int t = w->made_of->types[i]; next(w); expect(w, '.', "`.`"); if (w->len != 4 || memcmp(text + w->pos, "size", 4)) fail(w, w->pos, "expected `size`"); next(w); return num(T_U64, t_bits[t] / 8); }
    int to = type_word(w); u64 h = w->h; u32 pos = w->pos; next(w);
    if (to && to != T_BOOL && w->tk == '(') { // u64(x): the same number, cut when the type is too small for it
        next(w); w->paren++; Val v = made(w, expr(w, 0)); w->paren--; expect(w, ')', "`)`"); if (!is_num(v.ty)) fail(w, pos, "expected a number");
        if (v.ty == T_LIT) return typed(w, v, to, pos);
        if (v.k == 1) return num(to, fit(to, v.v));
        if (t_bits[to] == 64 && t_bits[v.ty] < 64 && v.ty != T_U32 && !w->dead && !((u32)v.v & VAR) && w->T.t[v.v].op < N_PURE) return ref(to, put(w, ADD, T_U64, 0, (u32)v.v, 1, 0)); // the line keeps its own type, and is asked to be whole (one of u32 always is)
        if (t_bits[to] == 64 || v.ty == to) { v.ty = (u8)to; return v; }
        if (t_bits[v.ty] < t_bits[to]) { // who reads 32 bits of it does not ask it to be whole; so it is asked here
            if (!w->dead && !((u32)v.v & VAR) && w->T.t[v.v].op < N_PURE) v.v = put(w, ADD, T_U64, 0, (u32)v.v, 1, 0);
            if (!is_signed(v.ty) || is_signed(to)) { v.ty = (u8)to; return v; }
        }
        return w->dead ? num(to, 0) : ref(to, put(w, ADD, to, 0, (u32)v.v, 1, 0));
    }
    Local *l = local_of(w, h);
    if (l && l->v.k >= 4 && w->literal) fail(w, pos, "a literal reads an array of the function around it: pass it as a parameter");
    if (l && l->v.k == 5) { w->fx = 1; if (w->dead) return load_element(w, l->ty, l->v.a, 0, 2); keep_promise(w, &w->made_later[l->v.v]); }
    if (l && l->v.k == 4) return load_element(w, l->ty, l->v.a, (u32)l->v.v, 2);
    if (l) return l->v;
    u32 id = lookup(h);
    if (!id) fail(w, pos, "unknown name `%.*s`", (int)(w->p - text) > 0 ? (int)strspn(text + pos, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789") : 0, text + pos);
    if (id & VAR) {
        Global *g = &globals[(id ^ VAR) - 1];
        if (g->konst) { if (!g->known) fail(w, pos, "this constant is not known yet"); return num(g->ty, g->k); }
        if (g->count) return load_element(w, g->ty, g->count, g->at, 1);
        return load_global(w, g->ty, g->at);
    }
    if (h == fold_hash) return fold_call(w);
    if (h == map_hash) fail(w, pos, "what `map` gives needs a name, or a `fold` around it");
    if (h == print_hash) { w->fx = 1; expect(w, '(', "`(`"); w->paren++; print_call(w); w->paren--; expect(w, ')', "`)`"); return (Val){.k = 2, .ty = T_NIL}; }
    if (w->tk != '(') fail(w, pos, "a function needs its arguments");
    next(w);
    return call(w, id - 1, pos);
}
static Val primary(Worker *w)
{
    u32 pos = w->pos;
    switch (w->tk) {
    case K_NUM: { i64 v = w->num; next(w); return num(T_LIT, v); }
    case K_TRUE: next(w); return num(T_BOOL, 1);
    case K_FALSE: next(w); return num(T_BOOL, 0);
    case '(': { next(w); w->paren++; Val v = expr(w, 0); w->paren--; expect(w, ')', "`)`"); return v; }
    case '-': { next(w); Val v = made(w, primary(w)); if (!is_num(v.ty)) fail(w, pos, "`-` wants a number"); if (v.k == 1) { if (v.ty == T_LIT) return op2(w, SUB, T_LIT, num(T_LIT, 0), v); v.v = fit(v.ty, -v.v); return v; } return op2(w, SUB, v.ty, num(v.ty, 0), v); }
    case '!': { next(w); Val v = primary(w); if (v.k == 3) { v.cc = (u8)negate(v.cc); return v; } if (v.ty != T_BOOL) fail(w, pos, "`!` wants a bool"); return op2(w, EQ, T_BOOL, v, num(T_BOOL, 0)); }
    case K_NAME: return name_value(w);
    }
    fail(w, pos, "expected a value");
    return (Val){0};
}
static int bin(u32 tk, int *prec)
{
    switch (tk) {
    case '+': *prec = 4; return ADD; case '-': *prec = 4; return SUB; case '*': *prec = 5; return MUL; case '/': *prec = 5; return DIV;
    case K_EQ: *prec = 3; return EQ; case K_NE: *prec = 3; return NE; case '<': *prec = 3; return LT; case '>': *prec = 3; return GT; case K_LE: *prec = 3; return LE; case K_GE: *prec = 3; return GE;
    }
    return -1;
}
static void need_bool(Worker *w, Val v, u32 pos) { if (v.k != 3 && v.ty != T_BOOL) fail(w, pos, "expected bool, got %s", t_name[v.ty]); }
static Val both(Worker *w, Val a, int is_and, int prec) // a and b, a or b: a branch, and a variable that has the answer
{
    u32 v = new_var(w, T_BOOL), done = new_label(w); need_bool(w, a, w->pos); a = made(w, a);
    if (a.k == 1) { if (a.v == is_and) { Val b = expr(w, prec); need_bool(w, b, w->pos); return b; } }
    w->ways = 1; keep_promises(w); raw(w, (Node){.op = DECL, .a = v}); set(w, v, a, 0);
    Val c = (Val){.k = 3, .ty = T_BOOL, .cc = is_and ? NE : EQ, .a = v | VAR, .imm = 1, .v = 0};
    if (a.k == 1) c = num(T_BOOL, 0);
    jump_false(w, c, done);
    Val b = expr(w, prec); need_bool(w, b, w->pos); set(w, v, made(w, b), 0);
    label(w, done);
    return ref(T_BOOL, v | VAR);
}
static Val expr(Worker *w, int prec)
{
    Val a = primary(w);
    for (;;) {
        if (w->nl && !w->paren) return a;
        if (w->tk == K_AND && prec < 2) { next(w); a = both(w, a, 1, 2); continue; }
        if (w->tk == K_OR && prec < 1) { next(w); a = both(w, a, 0, 1); continue; }
        int p, op = bin(w->tk, &p); u32 pos = w->pos;
        if (op < 0 || p <= prec) return a;
        next(w); a = made(w, a);
        Val b = made(w, expr(w, p)); if (op == DIV && !(b.ty == T_LIT && b.v)) w->fx = 1;
        if (a.ty == T_LIT && b.ty != T_LIT) a = typed(w, a, b.ty, pos); else if (b.ty == T_LIT && a.ty != T_LIT) b = typed(w, b, a.ty, pos);
        if (a.ty != b.ty || (!is_num(a.ty) && op != EQ && op != NE)) fail(w, pos, "%s and %s do not go together here", t_name[a.ty], t_name[b.ty]);
        if (op == DIV && !w->dead) {
            if (b.k == 1 && !b.v) fail(w, pos, "division by zero");
            int safe = b.k == 1; u32 was = w->T.n; a = op2(w, op, a.ty, a, b); Node *d = &w->T.t[w->T.n - 1];
            if (a.k == 2 && w->T.n > was && d->op == DIV) { if (safe) d->cc = b.v == -1 ? 1 : 2; else raw(w, (Node){.op = SITE, .imm = 1, .b = pos}); } // cc: never by zero (1), nor by -1 (2)
        } else a = op2(w, op, a.ty, a, b);
        if (a.k == 1 && op < EQ && a.ty == T_LIT) a.ty = T_LIT;
    }
}
// A condition jumps; it does not make a value. Gives the label of "false", which the caller places.
static u32 condition(Worker *w)
{
    u32 lt = 0, lf = new_label(w); int has_or = 0;
    for (;;) {
        u32 pos = w->pos; Val c = expr(w, 2); need_bool(w, c, pos);
        if (w->tk == K_AND && !(w->nl && !w->paren)) { jump_false(w, c, lf); next(w); continue; }
        if (w->tk == K_OR && !(w->nl && !w->paren)) {
            if (!has_or) lt = new_label(w), has_or = 1;
            if (c.k == 2) c = (Val){.k = 3, .ty = T_BOOL, .cc = NE, .a = (u32)c.v, .imm = 1, .v = 0};
            if (c.k == 3) c.cc = (u8)negate(c.cc); else c.v = !c.v;
            jump_false(w, c, lt); label(w, lf); lf = new_label(w); next(w); continue;
        }
        jump_false(w, c, lf);
        if (has_or) label(w, lt);
        return lf;
    }
}

static void statement(Worker *w);
static void block(Worker *w)
{
    int n = w->nloc, paren = w->paren; w->paren = 0;
    expect(w, '{', "`{`");
    while (w->tk != '}') { if (w->tk == K_END) fail(w, w->pos, "expected `}`"); if (!accept(w, ';')) statement(w); }
    next(w); unbind(w, n); w->paren = paren; while (w->npromises && w->made_later[w->npromises - 1].loc > n) w->npromises--;
}
static void branch(Worker *w) { if (w->tk == '{') block(w); else statement(w); }
static void loop_open(Worker *w)
{
    if (w->depth == 15) fail(w, w->pos, "too many loops, one in another");
    Loop *l = &w->loops[w->depth++]; l->head = raw(w, (Node){.op = HEAD}); l->n = 0; l->around = w->depth > 1 ? l[-1].n : 0; l->id = ++w->loop_ids; if (!l->cap) l->keep = malloc((l->cap = 64) * 4);
}
// What a loop does is known only at its end, and its lines are the last ones of the tape. So here, once, they are looked at again: a line that gives the
// same in every turn goes to before the loop. Only lines that cannot stop the program and change nothing, so it does not matter that a turn might not have made them.
#define LIFT 512
static int refs(Tape *T, u32 i, u32 **at) // where line i says which lines and variables it reads
{
    Node *d = &T->t[i]; int op = d->op, n = 0;
    if (op < N_PURE || op == LDX || op == BOUND || op == CMP || op == ARG || op == STX || op == KEEP || (op == STV && !d->imm)) at[n++] = &d->a;
    if (op == LDX || op == STX || (!d->imm && (op < N_PURE || op == SET || op == CMP || op == RET || op == NEXT))) at[n++] = (u32 *)&d->b;
    if (op == STX) at[n++] = (u32 *)&d->b + 1;
    if (op == CSET) at[n++] = &d->a, at[n++] = (u32 *)&d->b;
    if (op == LANE && d->cc == PARAM) at[n++] = &d->a;
    return n;
}
static void lift(Worker *w, Loop *l)
{
    Tape *T = &w->T; u32 h = l->head, n = T->n, *at[3], map[LIFT], wrote[64], stored[32], nw = 0, ns = 0, up = 0; u8 out[LIFT] = {0}; int calls = 0;
    if (!opt_lift || n - h > LIFT) return;
    for (u32 i = h; i < n; i++) {
        Node *d = &T->t[i]; calls |= d->op == CALL;
        if (d->op == SET || d->op == NEXT || d->op == DECL) { if (nw == 64) return; wrote[nw++] = d->a; }
        if (d->op == CSET) { if (nw == 64) return; wrote[nw++] = d->a ^ VAR; }
        if (d->op == STX && T->v[(u32)((u64)d->b >> 32) ^ VAR].entry == 1) calls |= 2; if (d->op == LANE && d->cc == STX && d->b >> 32 == 1) calls |= 2; // an element of a module array, and no one knows which: what is read of them stays
        if (d->op == STV) { if (ns == 32) return; stored[ns++] = d->imm ? d->a : (u32)d->b; }
    }
    for (u32 i = h; i < n; i++) {
        Node *d = &T->t[i]; int same = d->op == LDV ? !calls : (d->op < N_PURE && (d->op != DIV || d->cc)) || d->op == KONST;
        if (d->op == LDV) for (u32 k = 0; k < ns; k++) same &= stored[k] != (u32)d->b;
        if (d->op < N_PURE) for (int k = refs(T, i, at); k-- && same;) { u32 r = *at[k]; if (r & VAR) for (u32 q = 0; q < nw; q++) same &= wrote[q] != (r ^ VAR); else same = r < h || out[r - h]; }
        out[i - h] = (u8)same; up += (u32)same;
    }
    // what the loop would have to keep in registers afterwards; when that is too much, nothing moves
    u32 keep[64], nk = 0; int uses = 0;
    for (u32 i = h; i < n; i++) if (!out[i - h]) for (int k = refs(T, i, at); k--;) {
        u32 r = *at[k]; if (r & VAR ? T->v[r ^ VAR].decl >= h : r >= h && !out[r - h]) continue;
        uses |= !(r & VAR) && r >= h; u32 q = 0; while (q < nk && keep[q] != r) q++; if (q == nk) { if (nk == 64) return; keep[nk++] = r; }
    }
    if (!uses || nk > (calls & 1 ? 6 : 10)) return;
    Node t[LIFT]; u32 tw[LIFT], st[LIFT]; memcpy(t, T->t + h, (n - h) * sizeof *t); memcpy(tw, T->w + h, (n - h) * 4); memcpy(st, w->stamp + h, (n - h) * 4);
    u32 a = h, b = h + up; for (u32 i = 0; i < n - h; i++) map[i] = out[i] ? a++ : b++;
    for (u32 i = 0; i < n - h; i++) { u32 to = map[i]; T->t[to] = t[i]; T->w[to] = out[i] ? tw[i] >> 3 : tw[i]; w->stamp[to] = st[i] & 1; }
    for (u32 i = h; i < n; i++) { for (int k = refs(T, i, at); k--;) if (!(*at[k] & VAR) && *at[k] >= h) *at[k] = map[*at[k] - h]; if (T->t[i].op == BACK) T->t[i].a = map[T->t[i].a - h]; if (T->t[i].op == HEAD && T->t[i].b) T->t[i].b = map[T->t[i].b - h]; }
    for (u32 i = T->ncalls; i-- && T->calls[i] >= h;) T->calls[i] = map[T->calls[i] - h];
    if (w->lastcall >= h) w->lastcall = map[w->lastcall - h];
    for (u32 i = 0; i < T->nv; i++) if (!T->v[i].entry && T->v[i].decl >= h && T->v[i].decl < n) T->v[i].decl = map[T->v[i].decl - h];
    l->head = h + up; l->n = 0; for (u32 i = 0; i < nk; i++) l->keep[l->n++] = !(keep[i] & VAR) && keep[i] >= h ? map[keep[i] - h] : keep[i];
    for (u32 i = h; i < h + up; i++) for (int k = refs(T, i, at); k--;) if (*at[k] & VAR ? T->v[*at[k] ^ VAR].decl < h : *at[k] < h) use(w, *at[k]); // read out here now: a loop around this one has to keep it
    w->lifted += up;
}
static void loop_close(Worker *w, int kind)
{
    Loop *l = &w->loops[--w->depth]; Tape *T = &w->T; if (kind == 1) lift(w, l);
#define WEIGHT(r) ((r) & VAR ? T->v[(r) ^ VAR].w : T->w[r])
    for (u32 i = 1; i < l->n; i++) { u32 r = l->keep[i], j = i; for (; j && WEIGHT(l->keep[j - 1]) < WEIGHT(r); j--) l->keep[j] = l->keep[j - 1]; l->keep[j] = r; }
    for (u32 i = l->n; i--;) { use(w, l->keep[i]); raw(w, (Node){.op = KEEP, .a = l->keep[i]}); } // read backwards, the most used comes first
    raw(w, (Node){.op = BACK, .cc = (u8)kind, .a = l->head, .b = l->n}); w->dead = 1;
}
// A loop that has just closed, and that only adds up or only writes element i, does the same with four elements at once: its lines are read back from the tape, and
// what does not fit leaves it as it was. The four are of 32 bits and use only what every x86-64 has, so there is one version of the code and nothing to choose when it runs.
typedef struct { Node t[12]; u32 of[12]; int n, module; u32 head, i, s; } Lanes;
static int type_at(const Tape *T, u32 r) { return r & VAR ? T->v[r ^ VAR].ty : T->t[r].ty; }
static int lane_put(Lanes *L, Node d, u32 r)
{
    if (d.cc == KONST || d.cc == LDX) for (int k = 0; k < L->n; k++) if (L->t[k].cc == d.cc && L->t[k].b == d.b) return k;
    if (L->n == 12) return -1;
    L->of[L->n] = r; L->t[L->n] = d; return L->n++;
}
static int lane_of(const Tape *T, Lanes *L, u32 r) // which line gives r four at a time, or -1
{
    int ty = type_at(T, r); if (t_bits[ty] != 32 || r == L->s || r == L->i) return -1; // what counts is another number in each of the four
    for (int k = 0; k < L->n; k++) if (L->of[k] == r) return k;
    const Node *d = r & VAR ? 0 : &T->t[r]; Node x = {.op = LANE, .ty = (u8)ty, .imm = 1};
    if (d && d->op == KONST) { x.cc = KONST; x.b = (int32_t)d->b; return lane_put(L, x, r); }
    if (!d || r < L->head) { if (d && d->op == CMP) return -1; x.cc = PARAM; x.a = r; return lane_put(L, x, r); }
    if (d->op == LDX) {
        const Var *v = &T->v[(u32)d->b ^ VAR]; if (d->a != L->i || !v->entry || (v->entry == 1 && ++L->module > 6)) return -1;
        x.cc = LDX; x.b = (i64)v->entry << 32 | (u32)(v->base * (v->entry == 2 ? 8 : 1)); return lane_put(L, x, r);
    }
    if (d->op > SHR || d->op == DIV || (d->op == SHR && is_signed(ty))) return -1;
    int a = lane_of(T, L, d->a), b; if (a < 0) return -1;
    if (d->op == ADD && d->imm && !d->b) return a;
    x.cc = d->op; x.a = (u32)a; x.b = d->b;
    if (!d->imm || !(d->op == SHL || d->op == SHR || (d->op == MUL && d->b > 2 && (log2_of(d->b - 1) > 0 || log2_of(d->b + 1) > 0)))) {
        b = d->imm ? lane_put(L, (Node){.op = LANE, .ty = (u8)ty, .imm = 1, .cc = KONST, .b = (int32_t)d->b}, ~0u) : lane_of(T, L, (u32)d->b); if (b < 0) return -1;
        x.imm = 0; x.b = b;
    }
    return lane_put(L, x, r);
}
static int sum_of(const Tape *T, Lanes *L, u32 r, int ty, int minus, u32 *term, int *less, i64 *k) // r is s, and one thing more, and numbers: how many times s, or a lot when it is not that
{
    if (r == L->s) return minus ? 9 : 1;
    const Node *d = r & VAR || r < L->head ? 0 : &T->t[r];
    if (d && d->ty == ty && (d->op == ADD || d->op == SUB) && !(d->op == ADD && d->imm && !d->b && t_bits[type_at(T, d->a)] == 32 && t_bits[ty] == 64)) {
        int n = sum_of(T, L, d->a, ty, minus, term, less, k);
        if (d->imm) { *k = (i64)((u64)*k + (minus ? 0 - (u64)d->b : (u64)d->b)); return n; }
        return n + sum_of(T, L, (u32)d->b, ty, minus ^ (d->op == SUB), term, less, k);
    }
    if (d && d->op == ADD && d->imm && !d->b && t_bits[d->ty] == 64) r = d->a;
    if (*term != ~0u) return 9;
    *term = r; *less = minus; return 0;
}
static void lanes(Worker *w, u32 v, u32 lo, u32 count) // v: what counted from lo, count times
{
    Tape *T = &w->T; u32 end = T->n, m = count & ~3u; if (!opt_lanes || w->dead || m < 8 || lo > 1u << 28 || count > 1u << 28 || end < 4 || T->t[end - 1].op != LABEL || T->t[end - 2].op != BACK) return;
    u32 head = T->t[end - 2].a, first = head, set_ = ~0u, stx = ~0u; Lanes L = {.head = head, .i = v | VAR, .s = ~0u};
    for (u32 k = head + 2; T->t[k].op != NEXT; k++) {
        const Node *d = &T->t[k];
        if (d->op == SET && set_ == ~0u && !d->imm && !d->cc) set_ = k; else if (d->op == STX && stx == ~0u) stx = k; else if (!(d->op < N_PURE && d->op != DIV) && d->op != KONST && d->op != LDX) return;
    }
    while (first && !(T->t[first].op == SET && T->t[first].a == v)) first--; // where it begins to count; what left the loop is after it
    if ((set_ == ~0u) == (stx == ~0u)) return;
    int ty = 0, less = 0, last, below = 0; i64 k = 0; u32 s = 0;
    if (stx != ~0u) {
        const Node *d = &T->t[stx]; const Var *to = &T->v[(u32)((u64)d->b >> 32) ^ VAR]; if (d->a != L.i || !to->entry || t_bits[d->ty] != 32) return;
        last = lane_of(T, &L, (u32)d->b); if (last < 0) return;
        if (lane_put(&L, (Node){.op = LANE, .ty = d->ty, .imm = 1, .cc = STX, .a = (u32)last, .b = (i64)to->entry << 32 | (u32)(to->base * (to->entry == 2 ? 8 : 1))}, ~0u) < 0) return;
    } else {
        s = T->t[set_].a; ty = T->v[s].ty; L.s = s | VAR; u32 term = ~0u; if (s == v || t_bits[ty] < 32) return;
        if (sum_of(T, &L, (u32)T->t[set_].b, ty, 0, &term, &less, &k) != 1 || term == ~0u) return;
        last = lane_of(T, &L, term); if (last < 0) return;
        below = is_signed(type_at(T, term)); // it may be a u32 that is said to be an i32: the same bits, and another number of 64
        if (last != L.n - 1 || L.t[last].cc == KONST) return; // the sum of the same number again and again
    }
    if (count == m) { // nothing is left for the loop itself
        if (w->depth) { Loop *o = &w->loops[w->depth - 1]; for (u32 q = w->loops[w->depth].around; q < o->n; q++) { u32 r = o->keep[q], *st = r & VAR ? &w->vstamp[r ^ VAR] : &w->stamp[r]; *st &= 1; } o->n = w->loops[w->depth].around; }
        T->n = head; w->barrier = T->n;
    } else T->t[first].b = lo + m;
    for (int q = 0; q < L.n; q++) { if (L.t[q].cc == PARAM) use(w, L.t[q].a); if (L.t[q].cc == LDX || L.t[q].cc == STX) L.t[q].b += lo * 4; raw(w, L.t[q]); }
    u32 x = put(w, LANES, ty, below, (u32)L.n, 1, m); w->laned++;
    if (ty) set(w, s, op2(w, ADD, ty, op2(w, less ? SUB : ADD, ty, ref(ty, s | VAR), ref(ty, x)), num(ty, fit(ty, (i64)((u64)k * m)))), 0);
}
static void for_loop(Worker *w)
{
    u32 pos = w->pos; int n = w->nloc;
    u32 first = w->tk; u64 h = w->h; next(w);
    if (first == K_NAME && w->tk == ':') { // for i: lo..hi
        next(w); Val lo = made(w, expr(w, 0)); expect(w, K_RANGE, "`..`"); u32 p2 = w->pos; Val hi = made(w, expr(w, 0));
        if (lo.ty == T_LIT && hi.ty == T_LIT) { int s = lo.a || hi.a ? T_I64 : T_U64; lo = typed(w, lo, s, pos); hi = typed(w, hi, s, p2); }
        if (lo.ty == T_LIT) lo = typed(w, lo, hi.ty, pos); else hi = typed(w, hi, lo.ty, p2);
        if (!is_num(lo.ty)) fail(w, pos, "a range is of numbers");
        int ty = lo.ty;
        if (hi.k == 2 && (u32)hi.v & VAR) { u32 c = new_var(w, ty); w->T.v[c].decl = w->T.n; set(w, c, hi, 1); hi = ref(ty, c | VAR); }
        if (hi.k == 1 && !is32(hi.v)) hi = ref(ty, as_ref(w, hi));
        u32 v = new_var(w, ty); w->T.v[v].decl = w->T.n; set(w, v, lo, 1);
        if (hi.k == 1 && !is_signed(ty)) w->T.v[v].known = 1, w->T.v[v].max = hi.v;
        u32 out = new_label(w); jump_false(w, lo.k == 1 && hi.k == 1 ? num(T_BOOL, kernel(LE, ty, lo.v, hi.v)) : op2(w, LE, ty, ref(ty, v | VAR), hi), out);
        if (!w->dead) loop_open(w), raw(w, (Node){.op = TOP}), w->barrier = w->T.n;
        int opened = !w->dead;
        bind(w, h, pos, ref(ty, v | VAR), ty, 0); block(w); unbind(w, n);
        if (opened) { put(w, NEXT, ty, 0, v, hi.k == 1, hi.v); if (!w->dead) use(w, v | VAR), w->aimed[out] = 1; loop_close(w, 1); }
        label(w, out); if (opened && lo.k == 1 && hi.k == 1 && !is_signed(ty) && (u64)hi.v < 1u << 28) lanes(w, v, (u32)lo.v, (u32)(hi.v - lo.v + 1));
        return;
    }
    seek(w, pos); // it was a condition: read it again
    if (w->dead) { condition(w); block(w); return; }
    loop_open(w); u32 head = w->T.n - 1; w->barrier = w->T.n;
    u32 out = condition(w); if (w->dead) { label(w, out); w->depth--; return; }
    raw(w, (Node){.op = TOP}); w->T.t[head].b = w->T.n - 1; w->no_reuse_lo = head; w->no_reuse_hi = w->T.n; w->barrier = w->T.n;
    block(w); loop_close(w, 0); label(w, out);
}
// ---- the door and the arrays: `map` writes nothing until someone needs the whole array, so a `fold` over it is one loop and there is no array between them.
// The promise is the text of f and the array it reads: to have element i is to read that text again, with x being element i of the array.
static Place place_of(const Worker *w) { return (Place){w->p, w->tk, w->pos, w->len, w->nl, w->h, w->num, w->paren}; }
static void go_back(Worker *w, const Place *p) { w->p = p->p; w->tk = p->tk; w->pos = p->pos; w->len = p->len; w->nl = p->nl; w->h = p->h; w->num = p->num; w->paren = p->paren; }
static Val given(Worker *w, i64 fn, const Val *a, int n, u32 pos) // the function that was named, with these
{
    Fn *g = &fns[fn]; if (g->np != n || g->ntypes) fail(w, pos, "this function is not given %d values", n);
    Val b[2]; for (int i = 0; i < n; i++) b[i] = typed(w, a[i], g->pty[i], pos);
    return call_with(w, (u32)fn, b);
}
static Val item(Worker *w, const Val *from, u32 i)
{
    if (from->k != 5) { if (w->dead) return num(from->ty, 0); u32 base = base_of(w, (u32)from->v, from->k == 6 ? 1 : 2); use(w, base); return ref(from->ty, put(w, LDX, from->ty, 0, i, 1, base)); }
    Promise q = w->made_later[from->v]; Val x = item(w, &q.from, i); if (q.fn >= 0) return given(w, q.fn, &x, 1, q.body);
    Place here = place_of(w); int n = w->nloc, many = w->npromises; given_name(w, q.x, q.body, x, x.ty, 0); seek(w, q.body); w->paren = 1; w->literal++; Val v = made(w, expr(w, 0)); w->literal--; if (v.ty == T_LIT) v = typed(w, v, T_I32, q.body);
    unbind(w, n); go_back(w, &here); w->npromises = many; return v;
}
#define GUARD (32u << 20) // wider than any frame, so no call can step over it; it is address space, not memory
static void room_left(Worker *w) { if (w->T.arrays * 8ull > GUARD / 2) fail(w, w->pos, "the arrays of a function take at most %u bytes", GUARD / 2); }
static u32 turns_open(Worker *w, u32 count) // for i: 0..count - 1. Gives i
{
    u32 v = new_var(w, T_U64); w->T.v[v].decl = w->T.n; set(w, v, num(T_U64, 0), 1); w->T.v[v].known = 1; w->T.v[v].max = count - 1;
    loop_open(w); raw(w, (Node){.op = TOP}); w->barrier = w->T.n; return v;
}
static void turns_close(Worker *w, u32 v, u32 count) { u32 out = new_label(w); put(w, NEXT, T_U64, 0, v, 1, count - 1); use(w, v | VAR); w->aimed[out] = 1; loop_close(w, 1); label(w, out); lanes(w, v, 0, count); }
static void keep_promise(Worker *w, Promise *q) // now the array is written
{
    if (w->dead) return;
    q->open = 0; if (q->alone) keep_promises(w); // the others first: not inside this loop
    u32 bytes = q->count * (t_bits[q->ty] / 8), slot = w->T.arrays; Val me = {.k = 5, .ty = q->ty, .v = q - w->made_later}; w->T.arrays += (bytes + 7) / 8; room_left(w); w->stored++;
    u32 i = turns_open(w, q->count); Val x = item(w, &me, i | VAR); u32 v = as_ref(w, x), base = base_of(w, slot, 2); use(w, base);
    u32 n = put(w, STX, q->ty, 0, i | VAR, 0, v); w->T.t[n].b = (i64)((u64)v | (u64)base << 32); turns_close(w, i, q->count);
    q->from = (Val){.k = 4, .ty = q->ty, .v = slot, .a = q->count}; if (q->named) w->loc[q->loc].v = q->from;
}
static void keep_promises(Worker *w) { if (!w->dead) for (int i = 0; i < w->npromises; i++) if (w->made_later[i].open) keep_promise(w, &w->made_later[i]); }
static void same_name(Worker *w, u64 h) { for (int i = 0; i < w->npromises; i++) if (w->made_later[i].fn < 0 && w->made_later[i].x == h) { keep_promises(w); return; } } // its text would say another thing from here on
static Val array_of(Worker *w) // the array that `map` or `fold` is given
{
    if (w->tk != K_NAME) fail(w, w->pos, "expected an array"); u64 h = w->h; u32 pos = w->pos; next(w); Local *l = local_of(w, h);
    if (l && l->v.k >= 4 && w->literal) fail(w, pos, "a literal reads an array of the function around it: pass it as a parameter");
    if (!l && h == map_hash) { Val v = map_call(w); if (v.k == 5) w->made_later[v.v].open = 0; return v; }
    if (l && l->v.k == 5) w->made_later[l->v.v].open = 0; // nobody else reads it: who asks now takes the promise
    if (l && l->v.k >= 4) return l->v;
    u32 id = l ? 0 : lookup(h); if (id & VAR && globals[(id ^ VAR) - 1].count) { Global *g = &globals[(id ^ VAR) - 1]; return (Val){.k = 6, .ty = g->ty, .v = g->at, .a = g->count}; }
    fail(w, pos, "expected an array"); return (Val){0};
}
static i64 function_of(Worker *w, int n, u64 *names_) // the function given: a name (its number), or `x: ..`, `(s, x): ..` (-1, and the reading is where its text begins)
{
    Place at = place_of(w);
    if (w->tk == '(') { next(w); for (int i = 0; i < n; i++) { if (w->tk != K_NAME) fail(w, w->pos, "expected a name"); names_[i] = w->h; next(w); if (i + 1 < n) expect(w, ',', "`,`"); } expect(w, ')', "`)`"); expect(w, ':', "`:`"); return -1; }
    if (w->tk != K_NAME) fail(w, w->pos, "expected a function"); names_[0] = w->h; next(w);
    if (n == 1 && accept(w, ':')) return -1;
    u32 id = lookup(names_[0]); if (!id || id & VAR || id > nall) fail(w, at.pos, "expected a function"); return id - 1;
}
static Val map_call(Worker *w)
{
    u32 pos = w->pos; expect(w, '(', "`(`"); w->paren++; Val from = array_of(w); expect(w, ',', "`,`");
    if (w->npromises == 32) fail(w, pos, "too many arrays made by `map`");
    Promise q = {.from = from, .count = from.a, .loc = w->nloc + 1}; q.fn = function_of(w, 1, &q.x); q.body = w->pos;
    int dead = w->dead, fx = w->fx, ways = w->ways, n = w->nloc, many = w->npromises; w->dead = 1; w->fx = w->ways = 0; Val x = ref(from.ty, 0), v; // read once for nobody: its type, and whether it may wait
    if (q.fn >= 0) v = given(w, q.fn, &x, 1, q.body); else { given_name(w, q.x, q.body, x, x.ty, 0); w->literal++; v = made(w, expr(w, 0)); w->literal--; unbind(w, n); }
    if (v.ty == T_LIT) v = typed(w, v, T_I32, q.body); if (v.ty == T_NIL) fail(w, q.body, "this gives nothing");
    w->npromises = many; w->dead = dead; w->paren--; expect(w, ')', "`)`"); q.ty = v.ty; q.open = 1; q.alone = w->fx || w->ways || (from.k == 5 && w->made_later[from.v].alone);
    int waits = dead || (opt_fuse && !w->fx);
    if (!dead && w->fx && q.from.k == 5) { Promise *p = &w->made_later[q.from.v]; keep_promise(w, p); q.from = p->from; } // it changes something, or may stop: all that it reads was made before
    w->fx |= fx; w->ways |= ways; int k = w->npromises++; w->made_later[k] = q; if (!waits) keep_promise(w, &w->made_later[k]); else w->fused++;
    return waits ? (Val){.k = 5, .ty = q.ty, .v = k, .a = q.count} : w->made_later[k].from;
}
static void promised(Worker *w, u64 h) // it has a name now. If the rest of the body says that name more than once, it is written; if never, nobody reads it
{
    if (w->loc[w->nloc].v.k != 5) return;
    Promise *q = &w->made_later[w->loc[w->nloc].v.v]; Place here = place_of(w); int times = 0; q->loc = w->nloc; q->named = 1;
    for (; w->pos < fns[w->fn].end && w->tk != K_END; next(w)) times += w->tk == K_NAME && w->h == h;
    go_back(w, &here); if (times > 1) keep_promise(w, q);
}
static Val fold_call(Worker *w)
{
    u32 pos = w->pos; expect(w, '(', "`(`"); w->paren++; Val from = array_of(w); expect(w, ',', "`,`");
    if (from.k == 5) w->made_later[from.v].open = 1; Val acc = made(w, expr(w, 0)); if (from.k == 5) { Promise *q = &w->made_later[from.v]; if (q->open) q->open = 0; else from = q->from; } // the first value may write what the promise reads, and then the array was written before
    if (acc.ty == T_LIT || acc.ty == T_NIL) fail(w, pos, "the first value of a `fold` says its type"); expect(w, ',', "`,`");
    u64 names_[2]; i64 fn = function_of(w, 2, names_); Place body = place_of(w); int n = w->nloc, dead = w->dead, fx = w->fx, ways = w->ways, many = w->npromises; Val a[2], v;
    for (int turn = 0;; turn++) { // read once for nobody: what it does decides what is written before the loop
        u32 s = 0, i = 0; if (!turn) w->dead = 1, w->fx = w->ways = 0, a[0] = ref(acc.ty, 0), a[1] = ref(from.ty, 0);
        else {
            go_back(w, &body); w->npromises = many; w->dead = 0; Promise *q = from.k == 5 ? &w->made_later[from.v] : 0;
            if (w->fx) { if (q) { keep_promise(w, q); from = q->from; q = 0; } keep_promises(w); } else if (w->ways || (q && q->alone)) keep_promises(w);
            w->fx |= fx; w->ways |= ways; s = new_var(w, acc.ty); w->T.v[s].decl = w->T.n; set(w, s, acc, 1); i = turns_open(w, from.a); a[0] = ref(acc.ty, s | VAR); a[1] = item(w, &from, i | VAR);
        }
        if (fn >= 0) v = given(w, fn, a, 2, body.pos); else { given_name(w, names_[0], body.pos, a[0], acc.ty, 0); given_name(w, names_[1], body.pos, a[1], a[1].ty, 0); w->literal++; v = made(w, expr(w, 0)); w->literal--; unbind(w, n); }
        v = typed(w, v, acc.ty, body.pos);
        if (turn) { set(w, s, v, 0); turns_close(w, i, from.a); w->paren--; expect(w, ')', "`)`"); w->npromises = many; return ref(acc.ty, s | VAR); }
        if (dead) { w->fx |= fx; w->ways |= ways; w->paren--; expect(w, ')', "`)`"); w->npromises = many; return num(acc.ty, 0); }
    }
}
static void store(Worker *w, Global *g, u32 pos)
{
    if (g->konst) fail(w, pos, "a constant is not written");
    if (g->count) { store_element(w, g->ty, g->count, g->at, 1); return; }
    expect(w, '=', "`=`"); u32 at = w->pos; Val x = typed(w, expr(w, 0), g->ty, at);
    store_global(w, g->ty, g->at, x);
}
static void ret(Worker *w, Val v, int has) { put(w, RET, has ? v.ty : 0, (u8)has, 0, !has || v.k == 1, has ? v.v : 0); w->dead = 1; }
// `return f(..)` inside f, outside a loop: no call and no way out, the parameters change and the body begins again.
static int again(Worker *w, Val v)
{
    Tape *T = &w->T; u32 x = T->n - 1, np = fns[w->fn].np, l, j;
    if (!opt_again || w->dead || w->depth || w->counted || w->no_tail || v.k != 2 || (u32)v.v != x || T->t[x].op != CALL || T->t[x].a != w->fn) return 0;
    T->n--; T->ncalls--; w->lastcall = T->ncalls ? T->calls[T->ncalls - 1] : 0; raw(w, (Node){.op = AGAIN, .a = np}); T->again = 1; w->dead = 1;
    // `if c { return f(a, b) } return f(d, e)`: one way back, and each parameter chosen
    if (!opt_select || x < np + 1) return 1;
    for (l = x - np; l-- && harmless(&T->t[l]) && T->t[l].op != LDV;) {}
    if (l == ~0u || T->t[l].op != LABEL || l < np + 3 || T->t[l - 1].op != AGAIN) return 1;
    for (j = l - 1 - np; j-- && harmless(&T->t[j]) && T->t[j].op != LDV;) {}
    if (j == ~0u || !j || T->t[j].op != JF || T->t[j].a != T->t[l].a || T->t[j - 1].op != CMP || l - 1 - np - j + x - np - l > 8) return 1;
    for (u32 i = 0; i < j; i++) if ((T->t[i].op == JF || T->t[i].op == JMP) && T->t[i].a == T->t[l].a) return 1;
    u32 from = j - 1, n = T->n - from, b = from, v_[6], x_[6], to[6], k = 0; Node t[32]; Val map[32], one[6], two[6]; memcpy(t, T->t + from, n * sizeof *t);
    while (b && T->t[b - 1].op != LABEL && T->t[b - 1].op != TOP && T->t[b - 1].op != HEAD && T->t[b - 1].op != BACK) b--;
    T->n = from; w->barrier = b; w->dead = 0;
#define WAS(r, ty_) ((r) & VAR || (r) < from ? ref(ty_, r) : map[(r) - from])
    for (u32 i = 2; i < n; i++) {
        const Node *d = &t[i]; if (d->op == LABEL || d->op == AGAIN) continue;
        if (d->op == ARG) (i < l - from ? one : two)[d->cc] = d->imm ? num(fns[w->fn].pty[d->cc], d->b) : WAS(d->a, d->ty);
        else map[i] = d->op == KONST ? num(d->ty, d->b) : made(w, op2(w, d->op, d->ty, WAS(d->a, d->ty), d->imm ? num(d->ty, d->b) : WAS((u32)d->b, d->ty)));
    }
#undef WAS
    for (u32 i = 0; i < np; i++) if (one[i].k != two[i].k || one[i].v != two[i].v) { u32 q = new_var(w, fns[w->fn].pty[i]); T->v[q].decl = T->n; set(w, q, two[i], 1); v_[k] = q; to[k++] = i; }
    for (u32 i = 0; i < k; i++) x_[i] = as_ref(w, one[to[i]]), two[to[i]] = ref(fns[w->fn].pty[to[i]], v_[i] | VAR);
    if (k) chosen_by(w, (Val){.k = 3, .ty = t[0].ty, .cc = t[1].cc, .a = t[0].a, .imm = t[0].imm, .v = t[0].b}, v_, x_, k);
    for (u32 i = 0; i < np; i++) if (two[i].k == 1 && !is32(two[i].v)) two[i] = ref(two[i].ty, as_ref(w, two[i]));
    for (u32 i = 0; i < np; i++) if (two[i].k == 1) raw(w, (Node){.op = ARG, .cc = (u8)i, .imm = 1, .b = two[i].v}); else put(w, ARG, two[i].ty, (int)i, (u32)two[i].v, 0, 0);
    raw(w, (Node){.op = AGAIN, .a = np}); w->dead = 1;
    return 1;
}
static void statement(Worker *w)
{
    u32 pos = w->pos; int ty;
    if (w->tk == '{' || w->tk == K_IF || w->tk == K_FOR) keep_promises(w); // what is inside may not run, or run again
    switch (w->tk) {
    case '{': block(w); return;
    case K_RETURN: {
        int want = fns[w->fn].ret; next(w);
        if (w->tk == '}' || (w->nl && want == T_NIL)) { if (want) fail(w, pos, "this function gives %s", t_name[want]); ret(w, (Val){0}, 0); return; }
        u32 at = w->pos; Val v = typed(w, expr(w, 0), want, at); if (again(w, v)) return; if (v.k == 1 && !is32(v.v)) v = ref(want, as_ref(w, v)); ret(w, v, 1); return;
    }
    case K_IF: {
        next(w); u32 from = w->T.n, no = condition(w), body = w->T.n; branch(w); if (w->tk != K_ELSE) select_(w, from, body, no);
        if (w->tk == K_ELSE) { next(w); u32 out = new_label(w); jump(w, out); label(w, no); branch(w); label(w, out); } else label(w, no);
        return;
    }
    case K_FOR: next(w); for_loop(w); return;
    }
    if (w->tk == '[') { // [100]u32 xs: it lives in the frame, and begins at zero
        next(w); u32 count = (u32)w->num; expect(w, K_NUM, "a number"); expect(w, ']', "`]`"); if (!(ty = type_word(w))) fail(w, w->pos, "expected a type");
        next(w); if (w->tk != K_NAME || !count || count > 1 << 21) fail(w, w->pos, "expected a name, and a length that fits the stack"); u64 h = w->h; u32 at = w->pos; next(w);
        u32 bytes = count * (t_bits[ty] / 8), slot = w->T.arrays; w->T.arrays += (bytes + 7) / 8; room_left(w); put(w, ZERO, 0, 0, slot, 1, bytes);
        same_name(w, h); bind(w, h, at, (Val){.k = 4, .ty = (u8)ty, .v = slot, .a = count}, ty, 1); return;
    }
    if ((ty = type_word(w))) { // u64 t = 0
        do {
            next(w); if (w->tk != K_NAME) fail(w, w->pos, "expected a name"); u64 h = w->h; u32 at = w->pos; next(w);
            Val x = num(ty, 0); if (accept(w, '=')) { u32 p2 = w->pos; x = typed(w, expr(w, 0), ty, p2); }
            u32 v = new_var(w, ty); w->T.v[v].decl = w->T.n; set(w, v, x, 1); same_name(w, h); bind(w, h, at, ref(ty, v | VAR), ty, 1);
        } while (w->tk == ',');
        return;
    }
    if (w->tk != K_NAME) fail(w, pos, "expected a statement");
    const char *p = w->p; u64 h = w->h; u32 len = w->len; next(w);
    if (w->tk == K_DEF || w->tk == ':') { // a name that never changes is its value: nothing goes to the tape
        int t = 0; if (w->tk == ':') { next(w); if (!(t = type_word(w))) fail(w, w->pos, "expected a type"); next(w); expect(w, '=', "`=`"); } else next(w);
        if (w->tk == K_NAME && w->h == map_hash && !t && !local_of(w, map_hash)) { next(w); Val x = map_call(w); same_name(w, h); bind(w, h, pos, x, x.ty, 0); promised(w, h); return; }
        u32 at = w->pos; Val x = made(w, expr(w, 0)); if (t) x = typed(w, x, t, at); else if (x.ty == T_LIT) x = typed(w, x, T_I32, at);
        if (x.ty == T_NIL) fail(w, at, "this gives nothing");
        if (x.k == 2 && (u32)x.v & VAR && !w->dead) { u32 v = new_var(w, x.ty); w->T.v[v].decl = w->T.n; set(w, v, x, 1); x = ref(x.ty, v | VAR); }
        same_name(w, h); bind(w, h, pos, x, x.ty, 0); return;
    }
    Local *l = local_of(w, h); if (l && l->v.k == 5) fail(w, pos, "an array made by `map` is read, not written");
    if (l && l->v.k == 4) { store_element(w, l->ty, l->v.a, (u32)l->v.v, 2); return; }
    if (l && w->tk == '=') {
        if (!l->mut) fail(w, pos, "`%.*s` never changes: its type comes last", (int)len, text + pos);
        next(w); u32 at = w->pos; Val x = typed(w, expr(w, 0), l->ty, at); keep_promises(w); set(w, (u32)l->v.v ^ VAR, x, 0); return;
    }
    u32 id = l ? 0 : lookup(h);
    if (id & VAR) { store(w, &globals[(id ^ VAR) - 1], pos); return; }
    w->p = p; w->tk = K_NAME; w->h = h; w->pos = pos; w->len = len;
    Val v = expr(w, 0); if (v.ty != T_NIL) fail(w, pos, "this value is not used");
}
static void begin(Worker *w, u32 f)
{
    Tape *T = &w->T; T->n = T->nv = T->ncalls = T->nlabels = T->wrap = T->ncross = T->arrays = T->again = 0; w->lastcall = 0; w->barrier = 0; w->no_reuse_lo = w->no_reuse_hi = 0;
    w->dead = 0; w->depth = 0; w->loop_ids = 0; w->paren = 0; w->fn = f; w->npromises = 0; w->literal = 0; unbind(w, 0);
}
static void early_out(Tape *T, u32 np) // an early way out that needs neither calls nor variables runs before the frame exists
{
    int entry = 0; for (u32 i = 0; i < T->nv; i++) entry |= T->v[i].entry;
    u64 open = 0; int out = 0; if (T->again) return;
    if (T->ncalls && T->calls[0] > np && !entry)
        for (u32 i = np; i < T->calls[0]; i++) {
            Node *d = &T->t[i]; if (d->op == SET || d->op == CSET || d->op == DECL || d->op == HEAD || d->op == LDX || d->op == STX || d->op == ZERO || (d->op == DIV && np > 2)) break; // a division uses rdx, where the third parameter still is
            if ((d->op == JF || d->op == JMP || d->op == LABEL) && d->a > 63) break;
            if (d->op == JF || d->op == JMP) open |= 1ull << d->a;
            if (d->op == LABEL) { open &= ~(1ull << d->a); if (!open && out) { T->wrap = i; break; } } // no way in goes past this line
            else out = d->op == RET;
        }
}
static void ahead(Worker *w, u32 f)
{
    Fn *g = &fns[f]; begin(w, f); seek(w, g->params); w->made_of = g->ntypes ? g : 0; for (int i = 0; i < g->ntypes; i++) next(w), next(w), next(w), accept(w, ',');
    for (int i = 0; i < g->np; i++) raw(w, (Node){.op = PARAM, .ty = g->pty[i], .a = (u32)i});
    for (int i = 0; i < g->np; i++) {
        if (i) expect(w, ',', "`,`");
        int ty = type_word(w); if (ty) next(w);
        u64 h = w->h; u32 pos = w->pos; next(w); if (!ty) { expect(w, ':', "`:`"); next(w); }
        Val v = ref(g->pty[i], (u32)i);
        if ((g->pmut >> i & 1)) { u32 x = new_var(w, g->pty[i]); w->T.v[x].decl = w->T.n; set(w, x, v, 1); v = ref(g->pty[i], x | VAR); }
        bind(w, h, pos, v, g->pty[i], (g->pmut >> i & 1));
    }
    seek(w, g->body); block(w);
    if (!w->dead) { if (g->ret) fail(w, w->pos, "`%.*s` ends without giving %s", (int)g->name.len, text + g->name.pos, t_name[g->ret]); ret(w, (Val){0}, 0); }
    early_out(&w->T, g->np); w->bodies++; w->nodes += w->T.n;
}
static Tape *keep_tape(Worker *w, const Tape *t) // a copy of its own size, for whoever reads it later
{
    size_t n = sizeof *t + t->n * (sizeof(Node) + 4) + t->nv * sizeof(Var) + t->ncalls * 4 + 32;
    if (n > w->tapes_left) { w->tapes_left = n > 1 << 22 ? n : 1 << 22; w->tapes = malloc(w->tapes_left); }
    char *p = w->tapes; n = (n + 15) & ~15ull; w->tapes += n; w->tapes_left -= n > w->tapes_left ? w->tapes_left : n;
    Tape *k = (Tape *)p; *k = *t; p += sizeof *t; p = (char *)(((uintptr_t)p + 7) & ~7ull);
    k->t = memcpy(p, t->t, t->n * sizeof(Node)); p += t->n * sizeof(Node); k->v = memcpy(p, t->v, t->nv * sizeof(Var)); p += t->nv * sizeof(Var);
    k->w = memcpy(p, t->w, t->n * 4); p += t->n * 4; k->calls = memcpy(p, t->calls, t->ncalls * 4);
    return k;
}
// The tape of a small function that calls nobody, for others to copy. It depends on its own text only, so whoever
// asks first may make it, and two workers that make it make the same.
static Tape none_offered;
static __thread Worker *helper;
static Tape *offered(Worker *w, u32 f)
{
    Tape *t = atomic_load_explicit(&fns[f].tape, memory_order_acquire);
    if (t) return t == &none_offered ? 0 : t;
    if (!helper) helper = calloc(1, sizeof *helper);
    Worker *h = helper; h->into = &h->T; t = &none_offered;
    if (!setjmp(h->bail)) {
        FORWARD(h, f); u32 i = 0;
        for (; i < h->T.n; i++) if (h->T.t[i].op >= LDX && h->T.t[i].op != DECL && h->T.t[i].op != SET && h->T.t[i].op != CMP && h->T.t[i].op != JF && h->T.t[i].op != JMP && h->T.t[i].op != CSET && h->T.t[i].op != LABEL && h->T.t[i].op != RET && h->T.t[i].op != SITE) break;
        if (i == h->T.n && h->T.n <= 40) t = keep_tape(w, &h->T);
    }
    atomic_store_explicit(&fns[f].tape, t, memory_order_release);
    return t == &none_offered ? 0 : t;
}

// ================================================================ back: from the tape to machine code
enum { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15 };
static const u8 arg_reg[] = {RDI, RSI, RDX, RCX, R8, R9};
#define SAVED (1u << RBX | 1u << RBP | 1u << R12 | 1u << R13 | 1u << R14 | 1u << R15) // what a call leaves as it was
#define ANY (0xffffu & ~(1u << RAX | 1u << RDX | 1u << RSP))                          // rax and rdx are for the moment
static const u8 order[] = {RCX, RSI, RDI, R8, R9, R10, R11, RBX, RBP, R12, R13, R14, R15};
static const u8 saves[] = {RBX, RBP, R12, R13, R14, R15};
#define NONE (-1)
#define SLOT 16 // a place from here on is 8 bytes of the frame

static inline void b1(Worker *w, int b) { *--w->e = (u8)b; }
static inline void b4(Worker *w, i64 v) { w->e -= 4; int32_t x = (int32_t)v; memcpy(w->e, &x, 4); }
static void at_frame(Worker *w, int reg, int slot) { int d = (slot - SLOT) * 8; if (!d) b1(w, 0x24), b1(w, 0x04 | (reg & 7) << 3); else if (d < 128) b1(w, d), b1(w, 0x24), b1(w, 0x44 | (reg & 7) << 3); else b4(w, d), b1(w, 0x24), b1(w, 0x84 | (reg & 7) << 3); }
static void rex(Worker *w, int wide, int reg, int x, int rm, int byte) { int r = wide << 3 | (reg > 7) << 2 | (x > 7) << 1 | (rm > 7); if (r || (byte && (reg > 3 || rm > 3))) b1(w, 0x40 | r); }
// op reg, place (a register or the frame), written from its last byte to its first
static void rm(Worker *w, int wide, int op, int reg, int place) { if (place >= SLOT) at_frame(w, reg, place); else b1(w, 0xc0 | (reg & 7) << 3 | (place & 7)); if (op > 255) b1(w, op & 255), b1(w, op >> 8); else b1(w, op); rex(w, wide, reg, 0, place >= SLOT ? 0 : place, 0); }
static void ri(Worker *w, int wide, int ext, int place, i64 k) { if (k == (int8_t)k) b1(w, (int)k), rm(w, wide, 0x83, ext, place); else b4(w, k), rm(w, wide, 0x81, ext, place); }
static void moved(Worker *w) { if (w->nrels == w->rcap) w->rels = realloc(w->rels, (w->rcap = w->rcap ? w->rcap * 2 : 1024) * 4); w->rels[w->nrels++] = (u32)(w->e - code_w); }
static void rip(Worker *w, int wide, int op, int reg, u32 at, int after) { b4(w, (i64)(data_x + at) - (i64)(w->e + to_x) - after); moved(w); b1(w, 5 | (reg & 7) << 3); if (op > 255) b1(w, op & 255), b1(w, op >> 8); else b1(w, op); rex(w, wide, reg, 0, 0, 0); }
static void mov(Worker *w, int d, int s)
{
    if (d == s) return;
    if (d >= SLOT && s >= SLOT) { rm(w, 1, 0x89, RAX, d); rm(w, 1, 0x8b, RAX, s); }
    else if (d >= SLOT) rm(w, 1, 0x89, s, d); else rm(w, 1, 0x8b, d, s);
}
static void movi(Worker *w, int d, i64 k)
{
    if (d >= SLOT) { b4(w, k); rm(w, 1, 0xc7, 0, d); } // callers keep k in 32 bits here
    else if (!k) rm(w, 0, 0x31, d, d);
    else if ((u64)k == (u32)k) b4(w, k), b1(w, 0xb8 | (d & 7)), rex(w, 0, 0, 0, d, 0);
    else if (is32(k)) b4(w, k), rm(w, 1, 0xc7, 0, d);
    else { w->e -= 8; memcpy(w->e, &k, 8); b1(w, 0xb8 | (d & 7)); rex(w, 1, 0, 0, d, 0); }
}
static void lea(Worker *w, int wide, int d, int a, int x, int scale, i64 k) // d = a + x * 2^scale + k; a or x may be missing (-1)
{
    int mod = a < 0 ? 0 : k == 0 && (a & 7) != 5 ? 0 : k == (int8_t)k ? 1 : 2;
    if (a < 0 || mod == 2) b4(w, k); else if (mod == 1) b1(w, (int)k);
    if (x >= 0 || (a & 7) == 4) { b1(w, scale << 6 | (x < 0 ? 4 : x & 7) << 3 | (a < 0 ? 5 : a & 7)); b1(w, mod << 6 | (d & 7) << 3 | 4); }
    else b1(w, mod << 6 | (d & 7) << 3 | (a & 7));
    b1(w, 0x8d); rex(w, wide, d, x < 0 ? 0 : x, a < 0 ? 0 : a, 0);
}
static void widen(Worker *w, int ty, int d) // the result back in its type, widened
{
    switch (ty) { case T_U8: rm(w, 0, 0x0fb6, d, d); if (d > 3 && w->e[0] == 0x0f) b1(w, 0x40); break; case T_U16: rm(w, 0, 0x0fb7, d, d); break; case T_I8: rm(w, 1, 0x0fbe, d, d); break; case T_I16: rm(w, 1, 0x0fbf, d, d); break; case T_I32: rm(w, 1, 0x63, d, d); break; }
}
static void jcc(Worker *w, int cc, const u8 *to) // everything ahead is already written, so the int form is known to fit or not
{
    i64 d = to - w->e;
    if (cc < 0 && !d) return;
    if (d <= 127) b1(w, (int)d), b1(w, cc < 0 ? 0xeb : 0x70 | cc); else { b4(w, d); if (cc < 0) b1(w, 0xe9); else b1(w, 0x80 | cc), b1(w, 0x0f); }
}
static int cond_code(int cc, int ty) { int s = is_signed(ty); switch (cc) { case EQ: return 4; case NE: return 5; case LT: return s ? 12 : 2; case GE: return s ? 13 : 3; case LE: return s ? 14 : 6; } return s ? 15 : 7; }

static int *place(Worker *w, u32 r) { return r & VAR ? &w->vl_[r ^ VAR] : &w->nl_[r]; }
static u32 born(const Tape *T, u32 r) { return r & VAR ? T->v[r ^ VAR].decl : r; }
static int new_slot(Worker *w) { if (w->above) w->nowrap = 1; return SLOT + (int)w->frame++; }
static void own(Worker *w, int r, u32 ref) { w->freeregs &= ~(1u << r); w->owner[r] = ref; w->used |= 1u << r; *place(w, ref) = (int)r; }
static void let_go(Worker *w, u32 ref) { if (FIXED(w)) return; int *p = place(w, ref); if (*p >= 0 && *p < SLOT && w->owner[*p] == ref && *p != RAX) w->freeregs |= 1u << *p, w->owner[*p] = ~0u; *p = NONE; }
static int crosses(Worker *w, const Tape *T, u32 r) { return w->cp && (T->calls[w->cp - 1] > born(T, r) || (r & VAR && T->v[r ^ VAR].entry)); }
// Going backwards, the first time something is seen is its last use: here it gets its one place, for its whole life.
static int touch(Worker *w, const Tape *T, u32 r, int want, u32 avoid)
{
    if (!(r & VAR)) w->full[r] = 1;
    int *p = place(w, r); if (*p != NONE) return *p;
    if (!opt_pin && (r & VAR || w->keeping)) return *p = (int)new_slot(w);
    u32 pool = w->freeregs & ~avoid & (crosses(w, T, r) ? SAVED : ANY);
    if (!(r & VAR) && T->t[r].op == PARAM && pool >> arg_reg[T->t[r].a] & 1) want = arg_reg[T->t[r].a]; // it is already there
    if (want >= 0 && want < SLOT && pool >> want & 1) { own(w, want, r); return want; }
    for (int i = 0; i < 13 && pool; i++) if (pool >> order[i] & 1) { own(w, order[i], r); return order[i]; }
    return *p = (int)new_slot(w);
}
typedef struct { int d, s; i64 k; } Move; // s NONE: the number k
static void moves(Worker *w, Move *m, int n) // all at once: order them, break the circles, then write them last to first
{
    Move out[16]; int no = 0, held = 0; u32 done = 0;
    for (int left = n; left;) {
        int hit = 0;
        for (int i = 0; i < n; i++) {
            if (done >> i & 1) continue;
            int blocked = 0; for (int j = 0; j < n; j++) if (j != i && !(done >> j & 1) && m[j].s == m[i].d && m[j].s != NONE) blocked = 1;
            if (!blocked) { if (m[i].d != m[i].s) out[no++] = m[i]; done |= 1u << i; left--; hit = 1; }
        }
        if (!hit) for (int i = 0; i < n; i++) if (!(done >> i & 1)) { held = 1; out[no++] = (Move){RAX, m[i].s, 0}; for (int j = 0; j < n; j++) if (j != i && m[j].s == m[i].s) m[j].s = RAX; m[i].s = RAX; break; }
    }
    while (no--) if (out[no].s == NONE) movi(w, out[no].d, out[no].k); else if (held && out[no].d >= SLOT && out[no].s >= SLOT) rm(w, 0, 0x8f, 0, out[no].d), rm(w, 0, 0xff, 6, out[no].s); /* push, pop: rax holds what broke a circle */ else mov(w, out[no].d, out[no].s);
}
static u8 *rt_slow, *rt_print, *rt_text, *rt_zero;
static void door(Worker *w, const u8 *to) { b4(w, to - w->e); moved(w); b1(w, 0xe8); }
static void hole(Worker *w, u32 f, int tail)
{
    if (w->nholes == w->hcap) w->holes = realloc(w->holes, (w->hcap = w->hcap ? w->hcap * 2 : 1024) * sizeof *w->holes);
    w->holes[w->nholes++] = (Hole){(u32)(w->e - code_w), f, (u32)tail};
}
static void nops(u8 *p, int n);
static void call_to(Worker *w, u32 f, int op) // e8 or e9
{
    if (opt_pad && op == 0xe8) w->e -= opt_pad, nops(w->e, opt_pad);
    u8 *to = atomic_load_explicit(&fns[f].entry, memory_order_relaxed);
    if (to && !opt_edit && !opt_deliver && !(opt_patch && op == 0xe8) && (!w->seg_on || (to >= w->e && to < code_w + w->segs[w->nsegs - 1].hi))) b4(w, to - w->e); else { u8 *e = w->e; b4(w, rt_slow - e); hole(w, f, op == 0xe9); }
    b1(w, op);
}
static void stop_at(Worker *w, const u8 *at, u32 pos, u32 len)
{
    if (w->nstops == w->scap) w->stops = realloc(w->stops, (w->scap = w->scap ? w->scap * 2 : 1024) * sizeof *w->stops);
    w->stops[w->nstops++] = (Stop){(u32)(at - code_w), pos, len};
}
static void leave(Worker *w, u32 mask, u32 frame) // the registers as they were; the ret, or a jump, is already below
{
    for (int i = 0; i < 6; i++) if (mask >> saves[i] & 1) b1(w, 0x58 | (saves[i] & 7)), rex(w, 0, 0, 0, saves[i], 0); if (frame) ri(w, 1, 0, RSP, frame * 8);
}
static void enter(Worker *w, u32 mask, u32 frame) { if (frame) ri(w, 1, 5, RSP, frame * 8); for (int i = 6; i--;) if (mask >> saves[i] & 1) b1(w, 0x50 | (saves[i] & 7)), rex(w, 0, 0, 0, saves[i], 0); }

static void cold_jump(Worker *w, int cc, u32 pos, u32 len) // to an instruction that stops, written above the entry when the body is done
{
    if (w->ncold == 256) fail(w, 0, "too many checks");
    b4(w, 0); w->cold[w->ncold].at = w->e; w->cold[w->ncold].len = len; w->cold[w->ncold++].pos = pos; b1(w, 0x80 | cc); b1(w, 0x0f);
}
// d = a op b, where d is about to be free: whoever dies here gives its register to the result
static void arith_(Worker *w, const Tape *T, u32 i, u32 stop_pos)
{
    const Node *d = &T->t[i]; int *pd = &w->nl_[i]; int D = *pd, op = d->op, ty = d->ty, wide = t_bits[ty] == 64, borrowed = D >= 0 && D < SLOT && w->owner[D] != i;
    u32 a = d->a, b = (u32)d->b; int imm = d->imm;
    if (D == NONE && op == DIV && !d->cc) { cold_jump(w, 4, stop_pos, 0); int B = touch(w, T, b, -1, 0); if (B < SLOT) rm(w, 1, 0x85, B, B); else ri(w, 1, 7, B, 0); } // nobody reads it, but it may still stop the program
    if (D == NONE) return; // nobody reads it: it is never written
    let_go(w, i);
    if (D >= SLOT) { mov(w, D, RAX); D = RAX; borrowed = 1; }
    if (op >= EQ) { // a comparison someone keeps
        rm(w, 0, 0x0fb6, D, RAX); rm(w, 0, 0x0f90 | cond_code(op, ty), 0, RAX);
        int A = touch(w, T, a, borrowed ? -1 : D, 0);
        if (imm) { if (!d->b && A < SLOT) rm(w, 1, 0x85, A, A); else ri(w, 1, 7, A, d->b); return; }
        int B = touch(w, T, b, -1, 0); if (A >= SLOT) { rm(w, 1, 0x3b, RAX, B); mov(w, RAX, A); } else rm(w, 1, 0x3b, A, B);
        return;
    }
    int near = i && a == i - 1 && !(a & VAR) && w->nl_[a] == NONE && T->t[a].op != PARAM; // made just before, for this alone: it may use a borrowed register
    if (op == DIV) {
        if (t_bits[ty] < 64 && ty != T_U32 && w->full[i]) widen(w, ty, D);
        mov(w, D, RAX);
        if (imm) { // by a power of two: only a negative number needs the correction, and its sign makes it
            b1(w, log2_of(d->b)); rm(w, wide, 0xc1, 7, RAX); rm(w, wide, 0x03, RAX, RDX); ri(w, wide, 4, RDX, d->b - 1); b1(w, 0x99); if (wide) b1(w, 0x48);
            mov(w, RAX, touch(w, T, a, borrowed ? -1 : D, 0)); return;
        }
        int B = touch(w, T, b, -1, 0), s = is_signed(ty); const u8 *after = w->e;
        rm(w, wide, 0xf7, s ? 7 : 6, B); if (!d->cc) stop_at(w, w->e, stop_pos, 0);
        if (s && d->cc == 2) { b1(w, 0x99); if (wide) b1(w, 0x48); }
        else if (s) { // by -1 the processor would refuse the least number and the language does not: cmp b, -1; jne go; neg; jmp after
            b1(w, 0x99); if (wide) b1(w, 0x48);
            const u8 *go = w->e; jcc(w, -1, after); rm(w, wide, 0xf7, 3, RAX); jcc(w, 5, go); ri(w, wide, 7, B, -1);
        } else rm(w, 0, 0x31, RDX, RDX);
        int A = touch(w, T, a, borrowed ? -1 : D, 0); mov(w, RAX, A);
        return;
    }
    if (t_bits[ty] < 64 && ty != T_U32 && w->full[i]) widen(w, ty, D);
    if (imm) {
        int A = near && borrowed ? D : touch(w, T, a, borrowed ? -1 : D, 0); if (near && borrowed) w->nl_[a] = (int)D, w->full[a] = 1;
        int in = A < SLOT; i64 k = d->b;
        if (op == ADD && !k) { if (ty == T_U32) rm(w, 0, 0x8b, D, A); else mov(w, D, A); } // a change of type; the short form also cuts it to 32 bits
        else if (op == ADD) { if (in && A != D) lea(w, wide, D, A, -1, 0, k); else ri(w, wide, 0, D, k), mov(w, D, A); }
        else if (op == MUL) { if (in && (k == 3 || k == 5 || k == 9)) lea(w, wide, D, A, A, k == 3 ? 1 : k == 5 ? 2 : 3, 0); else if (k == (int8_t)k) b1(w, (int)k), rm(w, wide, 0x6b, D, A); else b4(w, k), rm(w, wide, 0x69, D, A); }
        else if (op == SHL && in && A != D && k <= 3) { if (k == 1) lea(w, wide, D, A, A, 0, 0); else lea(w, wide, D, -1, A, (int)k, 0); }
        else { b1(w, (int)k); rm(w, op == SHR ? 1 : wide, 0xc1, op == SHL ? 4 : 5, D); mov(w, D, A); }
        return;
    }
    if (commutes[op] && !(b & VAR) && b == i - 1 && w->nl_[b] == NONE && a != b && *place(w, a) != D && T->t[b].op != PARAM) { u32 t = a; a = b; b = t; near = 1; }
    if (FIXED(w) && wide) { if (!(a & VAR)) w->full[a] = 1; if (!(b & VAR)) w->full[b] = 1; } // with the places chosen before, touch() is not called for these
    int A = *place(w, a), B = *place(w, b);
    if (commutes[op] && A != NONE && A != D && (B == D || (B == NONE && a != b))) { u32 t = a; a = b; b = t; A = *place(w, a); B = *place(w, b); near = 0; }
    if (B == NONE && a != b) B = touch(w, T, b, -1, D == RAX ? 0 : 1u << D);
    if (A == NONE) { if (borrowed && near && B != D) A = w->nl_[a] = (int)D, w->full[a] = 1; else A = touch(w, T, a, borrowed ? -1 : D, 0); }
    if (a == b) B = A;
    static const u16 code[] = {[ADD] = 0x03, [SUB] = 0x2b, [MUL] = 0x0faf};
    if (op == ADD && A < SLOT && B < SLOT && A != D && B != D) { lea(w, wide, D, A, B, 0, 0); return; }
    if (B == D && A != D) { mov(w, D, RAX); rm(w, wide, code[op], RAX, B); mov(w, RAX, A); return; }
    rm(w, wide, code[op], D, B); mov(w, D, A);
}
static void arith(Worker *w, const Tape *T, u32 i, u32 stop_pos)
{
    const Node *d = &T->t[i]; int low = t_bits[d->ty] < 64 && (d->op == ADD || d->op == SUB || d->op == MUL || d->op == SHL); // the low bits of these need only the low bits of what they read
    u32 a = d->a, b = d->imm ? VAR : (u32)d->b; u8 fa = a & VAR ? 0 : w->full[a], fb = b & VAR ? 0 : w->full[b];
    arith_(w, T, i, stop_pos);
    if (low) { if (!(a & VAR)) w->full[a] = fa; if (!(b & VAR)) w->full[b] = fb; }
}
static void load(Worker *w, int ty, int D, u32 at)
{
    switch (ty) { case T_BOOL: case T_U8: rip(w, 0, 0x0fb6, D, at, 0); break; case T_U16: rip(w, 0, 0x0fb7, D, at, 0); break; case T_U32: rip(w, 0, 0x8b, D, at, 0); break; case T_I8: rip(w, 1, 0x0fbe, D, at, 0); break; case T_I16: rip(w, 1, 0x0fbf, D, at, 0); break; case T_I32: rip(w, 1, 0x63, D, at, 0); break; default: rip(w, 1, 0x8b, D, at, 0); }
}
static void indexed(Worker *w, int wide, int op, int reg, int base, int x, int scale, int byte) // op reg, [base + x << scale]
{
    if ((base & 7) == 5) b1(w, 0); b1(w, scale << 6 | (x & 7) << 3 | (base & 7)); b1(w, ((base & 7) == 5) << 6 | (reg & 7) << 3 | 4);
    if (op > 255) b1(w, op & 255), b1(w, op >> 8); else b1(w, op);
    rex(w, wide, reg, x, base, byte);
}
#define TURNS 32 // its place in the data
#define OF_TURNS (~0u)
static void turn_less(Worker *w) // only in what runs while compiling: every entry and every turn of a loop costs one
{
    if (!w->counted) return;
    cold_jump(w, 8, fns[w->fn].name.pos, OF_TURNS); b1(w, 1); rip(w, 1, 0x83, 5, TURNS, 1);
}
static int in_reg(int p, int temp) { return p < SLOT ? p : temp; }

static void back_range(Worker *w, const Tape *T, u32 hi, u32 lo, int bottom, u32 mask, u32 frame); static void lanes_back(Worker *w, const Tape *T, u32 i);
static void call_args(Worker *w, const Tape *T, u32 i, int n) // the n ARG lines above line i
{
    Move m[6];
    for (int k = 0; k < n; k++) { const Node *g = &T->t[i - (u32)n + (u32)k]; if (g->imm) m[k] = (Move){arg_reg[g->cc], NONE, g->b}; else m[k] = (Move){arg_reg[g->cc], (int)touch(w, T, g->a, arg_reg[g->cc], 0), 0}; }
    moves(w, m, n);
}
static void loop_end(Worker *w, const Tape *T, u32 i)
{
    const Node *d = &T->t[i]; u32 nk = (u32)d->b, head = d->a; int calls = w->cp && T->calls[w->cp - 1] > head;
    typeof(w->lb[0]) *L = &w->lb[w->ld++]; L->npull = L->npush = L->np = 0;
    u32 pool = calls ? SAVED : ANY;
    for (u32 k = 0; k < nk; k++) { // the most used first
        u32 r = T->t[i - 1 - k].a; int *p = place(w, r);
        if (*p == NONE) w->keeping = 1, touch(w, T, r, -1, 0), w->keeping = 0;
        if (*p < SLOT || !opt_pin) continue;
        // it lives in the frame: for this loop it may have a register, if two are left for what the body makes
        u32 f = w->freeregs & pool; int reg = -1;
        if (__builtin_popcount(w->freeregs & ANY) > 2 && f) reg = __builtin_ctz(f);
        else for (int q = 0; q < 13 && reg < 0; q++) { // or the register of something this loop never reads
            int c = order[q]; if (!(pool >> c & 1) || w->freeregs >> c & 1) continue;
            int kept = 0; for (u32 j = 0; j < nk; j++) kept |= T->t[i - 1 - j].a == w->owner[c];
            for (int j = 0; j < L->npull; j++) kept |= L->pull[j].reg == c;
            if (kept || L->npush == 13) continue;
            int s = new_slot(w); L->push[L->npush].ref = w->owner[c]; L->push[L->npush].reg = (u8)c; L->push[L->npush++].slot = (int)s; *place(w, w->owner[c]) = (int)s; w->freeregs |= 1u << c; reg = c;
        }
        if (reg < 0 || L->npull == 13) continue;
        L->pull[L->npull].ref = r; L->pull[L->npull].reg = (u8)reg; L->pull[L->npull++].slot = *p; own(w, reg, r);
    }
    for (int k = 0; k < L->npush; k++) mov(w, L->push[k].reg, L->push[k].slot);
    for (int k = 0; k < L->npull; k++) if (L->pull[k].ref & VAR && !T->v[L->pull[k].ref ^ VAR].entry) mov(w, L->pull[k].slot, L->pull[k].reg);
    if (!d->cc && i + 1 < T->n && T->t[i + 1].op == LABEL) w->labels[T->t[i + 1].a] = w->e; // who leaves by the condition passes here; who never entered does not
}
static void loop_begin(Worker *w)
{
    typeof(w->lb[0]) *L = &w->lb[--w->ld];
    for (int k = L->npull; k--;) { mov(w, L->pull[k].reg, L->pull[k].slot); w->freeregs |= 1u << L->pull[k].reg; w->owner[L->pull[k].reg] = ~0u; *place(w, L->pull[k].ref) = L->pull[k].slot; }
    for (int k = L->npush; k--;) { mov(w, L->push[k].slot, L->push[k].reg); own(w, L->push[k].reg, L->push[k].ref); }
}
static void back_range(Worker *w, const Tape *T, u32 hi, u32 lo, int bottom, u32 mask, u32 frame) // lines hi-1 down to lo
{
    u32 pos = 0;
    for (u32 i = hi; i-- > lo;) {
        const Node *d = &T->t[i];
        switch (d->op) {
        case SITE: pos = (u32)d->b; break;
        case DECL: let_go(w, d->a | VAR); break;
        case SET: {
            u32 v = d->a | VAR; int V = w->vl_[d->a]; if (V == NONE) break; // no one reads it again
            if (d->cc) let_go(w, v);
            if (d->imm) { movi(w, V, d->b); break; }
            u32 b = (u32)d->b; int *pb = place(w, b);
            if (*pb == NONE && !d->cc && b == i - 1) { *pb = (int)V; w->full[b] = 1; break; } // made just above, for this: in place
            mov(w, V, touch(w, T, b, d->cc ? V : -1, 0)); break;
        }
        case KONST: { int D = w->nl_[i]; if (D == NONE) break; let_go(w, i); if (D >= SLOT) mov(w, D, RAX), movi(w, RAX, d->b); else movi(w, D, d->b); break; }
        case PARAM: break; // all together, at the top
        case LDV: { int D = w->nl_[i]; if (D == NONE) break; let_go(w, i); if (D >= SLOT) mov(w, D, RAX), load(w, d->ty, RAX, (u32)d->b); else load(w, d->ty, D, (u32)d->b); break; }
        case STV: {
            int bits = t_bits[d->ty];
            if (d->imm) { if (bits == 8) b1(w, (int)d->b), rip(w, 0, 0xc6, 0, d->a, 1); else if (bits == 16) b1(w, (int)(d->b >> 8)), b1(w, (int)d->b), rip(w, 0, 0xc7, 0, d->a, 2), b1(w, 0x66); else b4(w, d->b), rip(w, bits == 64, 0xc7, 0, d->a, 4); break; }
            u8 fa = d->a & VAR ? 0 : w->full[d->a]; int A = touch(w, T, d->a, -1, 0), R = in_reg(A, RAX); if (!(d->a & VAR)) w->full[d->a] = fa;
            if (bits == 8) { rip(w, 0, 0x88, R, (u32)d->b, 0); if (R > 3 && R < 8) b1(w, 0x40); } else { rip(w, bits == 64, 0x89, R, (u32)d->b, 0); if (bits == 16) b1(w, 0x66); }
            if (R != A) mov(w, R, A);
            break;
        }
        case LDX: {
            int D = w->nl_[i]; if (D == NONE) break; let_go(w, i); int Q = D; if (D >= SLOT) mov(w, D, RAX), Q = RAX;
            int X = touch(w, T, d->a, Q, 0), S = touch(w, T, (u32)d->b, -1, 0), x = in_reg(X, RAX), s = in_reg(S, RDX), sc = __builtin_ctz(t_bits[d->ty] / 8);
            static const u16 code[] = {[T_BOOL] = 0x0fb6, [T_U8] = 0x0fb6, [T_U16] = 0x0fb7, [T_U32] = 0x8b, [T_U64] = 0x8b, [T_I64] = 0x8b, [T_I8] = 0x0fbe, [T_I16] = 0x0fbf, [T_I32] = 0x63};
            indexed(w, d->ty >= T_I8 || d->ty == T_U64, code[d->ty], Q, s, x, sc, 0); if (x != X) mov(w, x, X); if (s != S) mov(w, s, S); break;
        }
        case STX: { // three places, and at most two of them may be in the frame: the third takes a turn on the stack of the moment
            u32 v = (u32)d->b, base = (u32)((u64)d->b >> 32); int bits = t_bits[d->ty];
            u8 fv = v & VAR ? 0 : w->full[v]; int V = touch(w, T, v, -1, 0), r = in_reg(V, RAX); if (!(v & VAR)) w->full[v] = fv;
            int X = touch(w, T, d->a, -1, 0), S = touch(w, T, base, -1, 0);
            if (V >= SLOT && X >= SLOT && S >= SLOT) { // two registers of the moment for three: the address first, then the value
                b1(w, 2); b1(w, bits == 8 ? 0x88 : 0x89); if (bits == 64) b1(w, 0x48); if (bits == 16) b1(w, 0x66);
                mov(w, RAX, V); lea(w, 1, RDX, RDX, RAX, __builtin_ctz(bits / 8), 0); mov(w, RAX, X); mov(w, RDX, S); break;
            }
            int x = X < SLOT ? X : RDX, s = S < SLOT ? S : x == RDX && X >= SLOT ? RAX : RDX;
            indexed(w, bits == 64, bits == 8 ? 0x88 : 0x89, r, s, x, __builtin_ctz(bits / 8), bits == 8); if (bits == 16) b1(w, 0x66);
            if (r != V) mov(w, r, V); if (x != X) mov(w, x, X); if (s != S) mov(w, s, S); break;
        }
        case BOUND: {
            int A = touch(w, T, d->a, -1, 0); cold_jump(w, 3, pos, (u32)d->b); ri(w, 1, 7, A, d->b); break;
        }
        case CMP: {
            int A = touch(w, T, d->a, -1, 0);
            if (d->imm) { if (!d->b && A < SLOT) rm(w, 1, 0x85, A, A); else ri(w, 1, 7, A, d->b); break; }
            int B = touch(w, T, (u32)d->b, -1, 0); if (A >= SLOT && B >= SLOT) rm(w, 1, 0x3b, RAX, B), mov(w, RAX, A); else if (A >= SLOT) rm(w, 1, 0x39, B, A); else rm(w, 1, 0x3b, A, B);
            break;
        }
        case CSET: { // nothing between the comparison and here but moves, and a move leaves the flags alone
            int V = w->vl_[d->a ^ VAR]; if (V == NONE) break;
            int X = touch(w, T, (u32)d->b, -1, 0), R = in_reg(V, RAX); if (R != V) mov(w, V, R);
            rm(w, 1, 0x0f40 | cond_code(d->cc, d->ty), R, X); if (R != V) mov(w, R, V);
            break;
        }
        case AGAIN: { // the parameters are read by whoever comes in up there, so they have their places from here on up
            Move m[6]; int n = 0, np = (int)d->a, P[6];
            for (int k = 0; k < np; k++) P[k] = T->w[k] ? touch(w, T, (u32)k, arg_reg[k], 0) : NONE;
            if (w->nback == 256) fail(w, 0, "too many ways back");
            b4(w, 0); w->back_to[w->nback++] = w->e; b1(w, 0xe9);
            for (int k = 0; k < np; k++) { const Node *g = &T->t[i - (u32)np + (u32)k]; if (P[g->cc] == NONE) continue; if (g->imm) m[n++] = (Move){P[g->cc], NONE, g->b}; else m[n++] = (Move){P[g->cc], (int)touch(w, T, g->a, -1, 0), 0}; }
            moves(w, m, n); break;
        }
        case JF:
            if (bottom && i == hi - 1) { typeof(w->lb[0]) *L = &w->lb[w->ld - 1]; b4(w, 0); L->patch[L->np++] = w->e; b1(w, 0x80 | cond_code(d->cc, d->ty)); b1(w, 0x0f); }
            else jcc(w, cond_code(negate(d->cc), d->ty), w->labels[d->a]);
            break;
        case JMP: jcc(w, -1, w->labels[d->a]); break;
        case LABEL:
            if (i == T->wrap && i) { // above this line the frame does not exist, and what came in is where it came
#ifdef STAGED
                if (w->fixed) places_wrap(w, i);
#endif
                Move m[10]; int n = 0, np = fns[w->fn].np; u32 of[10], spare = ANY & ~SAVED; int at[10];
                for (int k = 0; k < np; k++) spare &= ~(1u << arg_reg[k]);
                for (u32 k = 0; k < i; k++) if (w->nl_[k] != NONE) { // born above, still wanted below: it waits in a register that nobody has to save
                    int from = (int)k < np ? arg_reg[k] : spare ? __builtin_ctz(spare) : NONE; if (from == NONE || n == 10) { w->nowrap = 1; break; }
                    spare &= ~(1u << from); of[n] = k; at[n] = (int)from; m[n++] = (Move){w->nl_[k], (int)from, 0};
                }
                for (int k = 0; k < n; k++) let_go(w, of[k]);
                moves(w, m, n); enter(w, mask, frame); w->above = 1;
                for (int k = 0; k < np; k++) w->nl_[k] = arg_reg[k], w->freeregs &= ~(1u << arg_reg[k]);
                for (int k = 0; k < n; k++) own(w, at[k], of[k]);
                w->freeregs &= ~SAVED;
                mask = frame = 0;
            }
            w->labels[d->a] = w->e; break;
        case HEAD: loop_begin(w); break;
        case TOP: { turn_less(w); typeof(w->lb[0]) *L = &w->lb[w->ld - 1]; for (int k = 0; k < L->np; k++) { int32_t x = (int32_t)(w->e - (L->patch[k] + 4)); memcpy(L->patch[k], &x, 4); } break; }
        case KEEP: break;
        case NEXT: {
            typeof(w->lb[0]) *L = &w->lb[w->ld - 1]; b4(w, 0); L->patch[L->np++] = w->e; b1(w, 0x85); b1(w, 0x0f);
            int I = touch(w, T, d->a | VAR, -1, 0), R = in_reg(I, RAX); if (R != I) mov(w, I, R);
            lea(w, 1, R, R, -1, 0, 1);
            if (d->imm) ri(w, 1, 7, R, d->b); else rm(w, 1, 0x3b, R, touch(w, T, (u32)d->b, -1, 0));
            if (R != I) mov(w, R, I);
            break;
        }
        case BACK:
            loop_end(w, T, i);
            if (!d->cc) { // the condition, read a second time: the test at the bottom of the loop
                u32 head = d->a, top = (u32)T->t[head].b, cp = w->cp; while (w->cp && T->calls[w->cp - 1] >= top) w->cp--;
                if (T->t[top - 1].op != JF) { typeof(w->lb[0]) *L = &w->lb[w->ld - 1]; b4(w, 0); L->patch[L->np++] = w->e; b1(w, 0xe9); }
                back_range(w, T, top, head + 1, 1, mask, frame); w->cp = cp;
            }
            break;
        case ARG: case LANE: break; // the call read it
        case LANES: { int D = w->nl_[i]; w->cp--; if (d->ty) { if (D == NONE) break; let_go(w, i); mov(w, D, RAX); } lanes_back(w, T, i); break; }
        case PRT:
            w->cp--;
            if (d->cc) { door(w, rt_print); movi(w, RSI, is_signed(d->ty) ? 1 : d->ty == T_BOOL ? 2 : 0); mov(w, RDI, touch(w, T, T->t[i - 1].a, RDI, 0)); }
            else { door(w, rt_text); movi(w, RSI, d->b); if (w->nsays == 512) fail(w, 0, "too many texts"); b4(w, 0); w->says[w->nsays].at = w->e; w->says[w->nsays].a = d->a; w->says[w->nsays++].n = (u32)d->b; b1(w, 5 | RDI << 3); b1(w, 0x8d); b1(w, 0x48); }
            break;
        case ZERO:
            if (d->b <= SMALL) { // sixteen bytes at a time, and the last eight
                u32 n = (u32)(d->b + 7) / 8; if (n & 1) rm(w, 0, 0x0fd6, 0, SLOT + (int)(d->a + n - 1)), b1(w, 0x66);
                for (u32 k = n & ~1u; k; k -= 2) rm(w, 0, 0x0f11, 0, SLOT + (int)(d->a + k - 2));
                rm(w, 0, 0x0f57, 0, 0); break;
            }
            w->cp--; door(w, rt_zero); movi(w, RSI, d->b); lea(w, 1, RDI, RSP, -1, 0, (i64)d->a * 8); break;
        case CALL: { int D = w->nl_[i]; if (D != NONE) { let_go(w, i); mov(w, D, RAX); } w->cp--; if (i != w->tail) call_to(w, d->a, 0xe8); call_args(w, T, i, d->cc); break; }
        case RET: {
            if (d->cc && !d->imm && i && (u32)d->b == i - 1 && T->t[i - 1].op == CALL && !w->no_tail) { // the last thing it does is another's work
                call_to(w, T->t[i - 1].a, 0xe9); leave(w, mask, frame); w->tail = i - 1; break;
            }
            b1(w, 0xc3); leave(w, mask, frame);
            if (!d->cc) break;
            if (d->imm) { movi(w, RAX, d->b); break; }
            u32 b = (u32)d->b; int *pb = place(w, b);
            if (*pb == NONE && b == i - 1) { *pb = RAX; w->full[b] = 1; break; }
            mov(w, RAX, touch(w, T, b, -1, 0)); break;
        }
        default: arith(w, T, i, pos); break;
        }
    }
}
static void sse(Worker *w, int pre, int op, int reg, int with) { b1(w, 0xc0 | (reg & 7) << 3 | (with & 7)); b1(w, op); b1(w, 0x0f); rex(w, 0, reg, 0, with, 0); b1(w, pre); } // with: also a register of 16 bytes
static void sse_k(Worker *w, int op, int ext, int reg, int k) { b1(w, k); sse(w, 0x66, op, ext, reg); }
static void copied(Worker *w, int d, int s) { if (d != s) sse(w, 0x66, 0x6f, d, s); }
// Four elements in each turn. rcx counts the bytes up to zero, so nothing is compared; 0 is the sum, 1 to 3 are of the moment, and every line has one of the others.
static void lanes_back(Worker *w, const Tape *T, u32 i)
{
    const Node *g = &T->t[i], *t = g - g->a; int n = (int)g->a, at[12], base[12], last[12] = {0}, nb = 0; u32 freed = 0xfff0; i32 m4 = (i32)g->b * 4; static const u8 bases[] = {RDX, RSI, RDI, R8, R9, R10, R11};
    for (int k = 0; k < n; k++) if (t[k].cc <= SHR || t[k].cc == STX) { last[t[k].a] = k; if (t[k].cc <= SHR && !t[k].imm) last[t[k].b] = k; }
    for (int k = 0; k < n; k++) if (t[k].cc == KONST || t[k].cc == PARAM) at[k] = 31 - __builtin_clz(freed), freed &= ~(1u << at[k]);
    for (int k = 0; k < n; k++) {
        int c = t[k].cc; base[k] = NONE; if ((c == LDX || c == STX) && t[k].b >> 32 == 1) base[k] = bases[nb++];
        if (c == KONST || c == PARAM || c == STX) continue;
#define DIES(q) (last[q] == k && t[q].cc != KONST && t[q].cc != PARAM)
        if (c <= SHR && DIES(t[k].a)) { at[k] = at[t[k].a]; if (!t[k].imm && t[k].b != t[k].a && DIES(t[k].b)) freed |= 1u << at[t[k].b]; }
        else if (c <= SHR && !t[k].imm && commutes[c] && DIES(t[k].b)) at[k] = at[t[k].b];
        else { at[k] = __builtin_ctz(freed); freed &= ~(1u << at[k]); if (c <= SHR && !t[k].imm && DIES(t[k].b)) freed |= 1u << at[t[k].b]; }
#undef DIES
    }
    int wide = t_bits[g->ty] == 64, X = at[n - 1];
    if (g->ty) { // the four sums, or the two, are one
        if (g->ty == T_I32) rm(w, 1, 0x63, RAX, RAX);
        b1(w, 0xc0); b1(w, 0x7e); b1(w, 0x0f); if (wide) b1(w, 0x48); b1(w, 0x66);
        if (!wide) sse(w, 0x66, 0xfe, 0, 1), b1(w, 0xb1), sse(w, 0x66, 0x70, 1, 0);
        sse(w, 0x66, wide ? 0xd4 : 0xfe, 0, 1); b1(w, 0x4e); sse(w, 0x66, 0x70, 1, 0);
    }
    u8 *end = w->e;
    for (int far = 0;; far = 1) {
        if (far) { b4(w, 0); b1(w, 0x85); b1(w, 0x0f); } else { b1(w, 0); b1(w, 0x75); }
        ri(w, 1, 0, RCX, 16);
        if (g->ty && !wide) sse(w, 0x66, 0xfe, 0, X);
        else if (g->ty) {
            int own_ = t[n - 1].cc != PARAM, H = own_ ? X : 2; sse(w, 0x66, 0xd4, 0, H); sse(w, 0x66, 0x6a, H, 3); copied(w, H, X); sse(w, 0x66, 0xd4, 0, 1); sse(w, 0x66, 0x62, 1, 3); copied(w, 1, X);
            if (g->cc) sse(w, 0x66, 0x66, 3, X);
            sse(w, 0x66, 0xef, 3, 3);
        }
        for (int k = n; k--;) {
            const Node *d = &t[k]; int D = at[k], c = d->cc;
            if (c == LDX || c == STX) {
                int R = c == LDX ? D : at[d->a], B = base[k]; i32 disp = B == NONE ? (i32)d->b + m4 : 0;
                int mod = !disp ? 0 : disp == (int8_t)disp ? 1 : 2; if (mod == 1) b1(w, disp); else if (mod) b4(w, disp);
                b1(w, RCX << 3 | (B == NONE ? RSP : B & 7)); b1(w, mod << 6 | (R & 7) << 3 | 4); b1(w, c == LDX ? 0x6f : 0x7f); b1(w, 0x0f); rex(w, 0, R, 0, B == NONE ? 0 : B, 0); b1(w, 0xf3); continue;
            }
            if (c > SHR) continue;
            int A = at[d->a], B = d->imm ? 0 : at[d->b];
            if (c == SHL || c == SHR) { sse_k(w, 0x72, c == SHL ? 6 : 2, D, (int)d->b); copied(w, D, A); }
            else if (c == MUL && d->imm) {
                int up = log2_of(d->b - 1); if (up > 0) { sse(w, 0x66, 0xfe, D, 1); copied(w, D, A); } else { copied(w, D, 1); sse(w, 0x66, 0xfa, 1, A); up = log2_of(d->b + 1); }
                sse_k(w, 0x72, 6, 1, up); copied(w, 1, A);
            } else if (c == MUL) { // the processor multiplies the even ones only
                int fixed = t[d->b].cc == KONST || t[d->b].cc == PARAM;
                copied(w, D, 1); sse(w, 0x66, 0x62, 1, 2); b1(w, 8); sse(w, 0x66, 0x70, 2, 2); b1(w, 8); sse(w, 0x66, 0x70, 1, 1);
                sse(w, 0x66, 0xf4, 2, fixed ? B : 3); if (!fixed) sse_k(w, 0x73, 2, 3, 32), copied(w, 3, B);
                sse_k(w, 0x73, 2, 2, 32); copied(w, 2, A); sse(w, 0x66, 0xf4, 1, B); copied(w, 1, A);
            } else {
                int o = c == ADD ? 0xfe : 0xfa; if (D == B && D != A) sse(w, 0x66, o, D, A); else { sse(w, 0x66, o, D, B); copied(w, D, A); }
            }
        }
        i64 d = end - w->e;
        if (!far && d > 128) { w->e = end; continue; }
        if (far) { int32_t x = (int32_t)-d; memcpy(end - 4, &x, 4); } else end[-1] = (u8)-d;
        break;
    }
    if (g->ty) sse(w, 0x66, 0xef, 0, 0);
    movi(w, RCX, -(i64)m4);
    for (int k = n; k--;) if (base[k] != NONE) rip(w, 1, 0x8d, base[k], (u32)t[k].b + (u32)m4, 0);
    for (int k = n; k--;) if (t[k].cc == PARAM || t[k].cc == KONST) {
        b1(w, 0); sse(w, 0x66, 0x70, at[k], at[k]);
        if (t[k].cc == KONST) { sse(w, 0x66, 0x6e, at[k], RAX); movi(w, RAX, (i64)(u32)t[k].b); }
    }
    for (int k = n; k--;) if (t[k].cc == PARAM) { rm(w, 0, 0x0f6e, at[k], touch(w, T, t[k].a, -1, 0)); b1(w, 0x66); }
}
static void seg_open(Worker *w, u32 k)
{
    if (w->nsegs == w->gcap) w->segs = realloc(w->segs, (w->gcap = w->gcap ? w->gcap * 2 : 256) * sizeof *w->segs);
    w->segs[w->nsegs++] = (Seg){.k0 = k, .hi = (u32)(w->e - code_w), .h0 = w->nholes, .s0 = w->nstops, .r0 = w->nrels}; w->seg_on = 1;
}
static void seg_close(Worker *w, u32 k) { Seg *g = &w->segs[w->nsegs - 1]; g->k1 = k; g->lo = (u32)(w->e - code_w); g->h1 = w->nholes; g->s1 = w->nstops; g->r1 = w->nrels; w->seg_on = 0; }
static void room(Worker *w, size_t n) // a piece of the code memory, filled from its end
{
    size_t sz = n > 1 << 20 ? n + 4096 : 1 << 20; i64 left = atomic_fetch_sub(&code_left, (i64)sz) - (i64)sz;
    if (left < 4096) die("too much code");
    int on = w->seg_on; if (on) seg_close(w, w->cur);
    w->lim = code_w + left; w->e = w->lim + sz; if (on) seg_open(w, w->cur);
}
static u8 *back(Worker *w, Tape *T, u32 f)
{
    if ((size_t)(w->e - w->lim) < T->n * 48 + 4096) room(w, T->n * 48 + 4096);
    u8 *end = w->e; u32 nh = w->nholes, ns = w->nstops, nr = w->nrels, np = fns[f].np, mask = 0, frame = T->arrays;
    for (u32 i = 0; i < T->ncross && i < 6; i++) mask |= 1u << saves[i];
#ifdef STAGED
    int chosen = !w->counted; if (chosen) places(w, T, f), mask = w->used & SAVED, frame = w->frame;
#endif
    for (int turn = 0;; turn++) {
        memset(w->nl_, 0xff, T->n * sizeof *w->nl_); memset(w->full, 0, T->n); memset(w->vl_, 0xff, T->nv * sizeof *w->vl_);
        w->freeregs = ANY; w->used = 0; w->frame = T->arrays; w->cp = T->ncalls; w->ld = 0; w->ncold = w->nsays = w->nback = 0; w->above = 0; w->fn = f; w->tail = ~0u;
#ifdef STAGED
        w->fixed = 0; if (chosen) places_begin(w, T);
#endif
        back_range(w, T, T->n, 0, 0, mask, frame);
        for (u32 i = 0; i < T->nv; i++) if (T->v[i].entry && w->vl_[i] != NONE) {
            int V = w->vl_[i], D = in_reg(V, RAX); if (D != V) mov(w, V, D);
            if (T->v[i].entry == 1) rip(w, 1, 0x8d, D, (u32)T->v[i].base, 0); else lea(w, 1, D, RSP, -1, 0, (i64)T->v[i].base * 8);
        }
        if (w->nback) { turn_less(w); for (int k = 0; k < w->nback; k++) { int32_t x = (int32_t)(w->e - (w->back_to[k] + 4)); memcpy(w->back_to[k], &x, 4); } }
        if (!T->wrap) {
            Move m[6]; int n = 0; for (u32 k = 0; k < np; k++) if (w->nl_[k] != NONE) m[n++] = (Move){w->nl_[k], arg_reg[k], 0};
            moves(w, m, n); enter(w, mask, frame);
        }
        turn_less(w);
        if (w->nowrap) T->wrap = 0, turn = 0; else if ((w->used & SAVED) == mask && w->frame == frame) break;
        w->nowrap = 0;
        if (turn == 2) die("the frame does not settle");
        mask = w->used & SAVED; frame = w->frame; w->e = end; w->nholes = nh; w->nstops = ns; w->nrels = nr; w->again++; // the way out was written before the frame was known: once more, knowing
    }
    u8 *entry = w->e; int plain = w->nholes == nh && !w->ncold && end - entry <= 6 + opt_pad;
    for (u32 i = 0; i < T->n && plain; i++) plain = T->t[i].op < N_PURE || T->t[i].op == PARAM || (T->t[i].op == RET && i == T->n - 1);
    fns[f].fits = plain ? (u8)(end - entry - 1) : 0;
    for (int i = 0; i < w->ncold; i++) { b1(w, 0x0b); b1(w, 0x0f); stop_at(w, w->e, w->cold[i].pos, w->cold[i].len); int32_t x = (int32_t)(w->e - (w->cold[i].at + 4)); memcpy(w->cold[i].at, &x, 4); }
    for (int i = 0; i < w->nsays; i++) { w->e -= w->says[i].n; memcpy(w->e, w->strs + w->says[i].a, w->says[i].n); int32_t x = (int32_t)(w->e - (w->says[i].at + 4)); memcpy(w->says[i].at, &x, 4); }
#ifdef PHASES
    code_done(w);
#endif
    return entry;
}

// ================================================================ the program: faces, workers, holes
static u32 body_end(Worker *w, u32 from) // steps over a body, 16 bytes at a time
{
    const char *p = text + from + 1; int depth = 1;
    const __m128i o = _mm_set1_epi8('{'), c = _mm_set1_epi8('}'), q = _mm_set1_epi8('"'), m = _mm_set1_epi8('-');
    while (depth) {
        __m128i x = _mm_loadu_si128((const __m128i *)p);
        u32 k = (u32)_mm_movemask_epi8(_mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(x, o), _mm_cmpeq_epi8(x, c)), _mm_or_si128(_mm_cmpeq_epi8(x, q), _mm_cmpeq_epi8(x, m))));
        if (p >= text + text_len) fail(w, from, "this `{` is never closed");
        if (!k) { p += 16; continue; }
        p += __builtin_ctz(k);
        if (*p == '{') depth++, p++; else if (*p == '}') depth--, p++;
        else if (*p == '"') { p++; while (*p && *p != '"') p += *p == '\\' ? 2 : 1; p++; }
        else if (p[1] == '-') { while (*p && *p != '\n') p++; } else if (p[1] == '{') { p += 2; while (*p && !(*p == '}' && p[1] == '-')) p++; p += 2; } else p++;
    }
    return (u32)(p - text);
}
static void face(Worker *w, Fn *f) // from the first parameter to the `{`
{
    for (int i = 0; i < f->ntypes; i++) next(w), next(w), next(w), accept(w, ',');
    while (w->tk != ')') {
        if (f->np == 6) fail(w, w->pos, "more than six parameters");
        int t = type_word(w); if (f->np < 6) f->pmut = (u8)((f->pmut & ~(1 << f->np)) | (t != 0) << f->np); if (t) next(w); if (w->tk != K_NAME) fail(w, w->pos, "expected a name"); u64 h = w->h; next(w);
        if (!t && f->ntypes && !w->made_of && w->tk == K_NAME) next(w); // `T x`, and nobody has said yet what T is
        else if (!t) {
            expect(w, ':', "`:`"); t = type_word(w);
            if (!t && !w->made_of && w->tk == K_NAME && w->len == 4 && !memcmp(text + w->pos, "type", 4) && f->np == 0 && f->ntypes < 4) { if (!f->ntypes) { if (!(ntemplates & 255)) type_names = realloc(type_names, (ntemplates + 256) * sizeof *type_names); memcpy(f->types, &ntemplates, 4); ntemplates++; f->of = (u32)(f - fns); } names_of(f)[f->ntypes] = h; f->ntypes++; next(w); if (!accept(w, ',')) break; continue; }
            if (!t && !(f->ntypes && !w->made_of)) fail(w, w->pos, "expected a type");
            next(w);
        }
        f->pty[f->np++] = (u8)t; if (!accept(w, ',')) break;
    }
    expect(w, ')', "`)`"); if (accept(w, ':')) { int ty = type_word(w); if (!ty && !(f->ntypes && !w->made_of)) fail(w, w->pos, "expected a type"); next(w); f->ret = (u8)ty; }
    if (w->tk != '{') fail(w, w->pos, "expected `{`");
}
static void skim(void) // the names of the program and their types; a body is only stepped over
{
    static Worker w; w.p = text; u32 cap = text_len / 4 + 2; fns = mmap(0, (cap + 1ull + MADE_MAX) * sizeof *fns, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); madvise(fns, (cap + 1ull + MADE_MAX) * sizeof *fns, MADV_NOHUGEPAGE); // room for as many as the text could name: only what is written takes memory, and nothing is copied to grow
    if (setjmp(w.bail)) die("line %d: %s", line_of(w.msg_pos), w.msg);
    next(&w);
    while (w.tk != K_END) {
        u32 pos = w.pos, count = 0, arr = 0; int ty = 0;
        if (w.tk == '[') { next(&w); count = (u32)w.num; arr = 1; expect(&w, K_NUM, "a number"); expect(&w, ']', "`]`"); if (!type_word(&w)) fail(&w, w.pos, "expected a type"); }
        if ((ty = type_word(&w))) next(&w);
        if (w.tk != K_NAME) fail(&w, w.pos, "expected a name");
        Name nm = {w.h, w.pos, w.len}; next(&w); pos = nm.pos;
        if (w.tk == '(') {
            if (nfns == cap) fail(&w, pos, "too many functions");
            Fn *f = &fns[nfns++]; memset(f, 0, sizeof *f); f->name = nm; f->ret = (u8)ty; next(&w); f->params = w.pos;
            face(&w, f);
            f->body = w.pos; const char *p = text + body_end(&w, f->body);
            f->end = (u32)(p - text); f->small = f->end - f->body < 240; w.p = p; next(&w);
            continue;
        }
        if (nglobals == 4096) fail(&w, pos, "too many module variables");
        Global *g = &globals[nglobals++]; *g = (Global){.name = nm, .ty = (u8)ty, .count = arr ? count : 0, .konst = !ty};
        if (w.tk == K_DEF) { next(&w); if (w.tk == K_NAME && w.len == 6 && !memcmp(text + w.pos, "import", 6)) { nglobals--; while (w.tk != K_END) { next(&w); if (w.nl) break; if (w.tk == K_NAME && w.len == 5 && !memcmp(text + w.pos, "print", 5)) print_hash = nm.h; if (w.tk == K_NAME && w.len == 3 && !memcmp(text + w.pos, "map", 3)) map_hash = nm.h; if (w.tk == K_NAME && w.len == 4 && !memcmp(text + w.pos, "fold", 4)) fold_hash = nm.h; } continue; } }
        else if (!ty) { expect(&w, ':', "`:`"); if (!(g->ty = (u8)type_word(&w))) fail(&w, w.pos, "expected a type"); next(&w); expect(&w, '=', "`=`"); }
        else if (!accept(&w, '=')) { g->at = data_put(0, (arr ? count : 1) * (t_bits[ty] / 8), 16); continue; }
        g->init = w.pos; g->at = g->konst ? 0 : data_put(0, t_bits[ty] / 8, 8);
        int first = 1, par = 0; while (w.tk != K_END) { if (!first && w.nl && !par) break; par += w.tk == '('; par -= w.tk == ')'; next(&w); first = 0; }
    }
    names_mask = 1; while (names_mask < (nfns + nglobals) * 2 + 16) names_mask *= 2;
    names = calloc(names_mask, sizeof *names); names_mask--;
    const u64 std[] = {print_hash, map_hash, fold_hash};
    for (u32 i = 0; i < nfns + nglobals + 3; i++) {
        Name *nm = i < nfns ? &fns[i].name : i < nfns + nglobals ? &globals[i - nfns].name : 0; u64 h = nm ? nm->h : std[i - nfns - nglobals]; u32 k = spread(h); if (!h) continue;
        while (names[k].id) { if (names[k].tag == tag_of(h) && is_name(names[k].id, h)) die("line %d: this name is taken", line_of(nm ? nm->pos : 0)); k = (k + 1) & names_mask; }
        names[k].tag = tag_of(h); names[k].id = i < nfns ? i + 1 : i < nfns + nglobals ? (i - nfns + 1) | VAR : 0x7fffffff;
    }
}

// The output of the program, and the code written by hand: how C and the program call each other.
static char out_buf[1 << 16]; static size_t out_n;
static void out_flush(void) { size_t at = 0; while (at < out_n) { ssize_t k = write(1, out_buf + at, out_n - at); if (k <= 0) break; at += (size_t)k; } out_n = 0; }
static void c_text(const char *s, u64 n) { while (n) { if (out_n == sizeof out_buf) out_flush(); size_t k = sizeof out_buf - out_n < n ? sizeof out_buf - out_n : n; memcpy(out_buf + out_n, s, k); out_n += k; s += k; n -= k; } }
static void c_print(i64 v, int kind)
{
    char b[24]; int i = 24; u64 u = (u64)v; if (kind == 2) { c_text(v ? "true" : "false", v ? 4 : 5); return; }
    if (kind == 1 && v < 0) u = 0 - u; do b[--i] = (char)('0' + u % 10); while (u /= 10); if (kind == 1 && v < 0) b[--i] = '-'; c_text(b + i, (u64)(24 - i));
}
static Worker *lazy_worker; static u32 lazy_made;
static struct { u32 at, fn; } *sites; static u32 sites_mask, nsites; // the calls that still go to the slow way, by place
static void sites_add(u32 at, u32 fn)
{
    if (nsites * 2 >= sites_mask) { u32 om = sites_mask; typeof(sites) o = sites; sites_mask = om ? om * 2 + 1 : 4095; sites = calloc(sites_mask + 1ull, sizeof *sites); nsites = 0; for (u32 i = 0; o && i <= om; i++) if (o[i].at) sites_add(o[i].at, o[i].fn); free(o); }
    u32 i = at * 2654435761u & sites_mask; while (sites[i].at) i = (i + 1) & sites_mask; sites[i].at = at; sites[i].fn = fn; nsites++;
}
static void nops(u8 *p, int n)
{
    static const u8 nop[9][8] = {{0}, {0x90}, {0x66, 0x90}, {0x0f, 0x1f, 0}, {0x0f, 0x1f, 0x40, 0}, {0x0f, 0x1f, 0x44, 0, 0}, {0x66, 0x0f, 0x1f, 0x44, 0, 0}, {0x0f, 0x1f, 0x80, 0, 0, 0, 0}, {0x0f, 0x1f, 0x84, 0, 0, 0, 0, 0}};
    for (int k; n > 0; p += k, n -= k) k = n > 8 ? 8 : n, memcpy(p, nop[k], (size_t)k);
}
// A hole is a call of 5 bytes, and the room left after it (--pad=N). Its answer is where the function is or, when the function is that small, the function.
static void answer(u32 at, const Fn *f, int tail)
{
    u8 *site = code_w + at - 1, *to = f->entry; int n = f->fits;
    if (opt_patch && n && !tail) { memcpy(site, to, (size_t)n); nops(site + n, 5 + opt_pad - n); return; }
    int32_t d = (int32_t)(to - site - 5); *site = tail ? 0xe9 : 0xe8; memcpy(site + 1, &d, 4); if (!tail) nops(site + 5, opt_pad);
}
static void make(Worker *w, u32 f);
// The call that brought us here is found by its return address, made, and written over: the next time it is direct.
static u8 *c_slow(u8 **slot)
{
    u8 *ret = *slot; u32 at = (u32)(ret - 4 - code_x), i = at * 2654435761u & sites_mask;
    while (sites[i].at != at) { if (!sites[i].at) die("a call from nowhere"); i = (i + 1) & sites_mask; }
    Fn *f = &fns[sites[i].fn]; u8 *to = atomic_load(&f->entry);
    if (!to) { u32 h = lazy_worker->nholes; make(lazy_worker, sites[i].fn); lazy_made++; for (; h < lazy_worker->nholes; h++) sites_add(lazy_worker->holes[h].at, lazy_worker->holes[h].fn); to = atomic_load(&f->entry); if (!to) { fprintf(stderr, "line %d: %s\n", line_of(lazy_worker->msg_pos), lazy_worker->msg); exit(1); } }
    answer(at, f, 0); if (opt_patch && f->fits) *slot = ret + opt_pad; // this once it runs over there, and comes back after the whole of what was just written
    return to + to_x;
}
static void c_zero(void *p, u64 n) { memset(p, 0, n); }
extern u8 slow_in[], text_in[], print_in[], zero_in[]; i64 run_on(void *stack, void *fn);
__asm__(".text\n"
        "slow_in: push %rbp; mov %rsp,%rbp; push %rdi; push %rsi; push %rdx; push %rcx; push %r8; push %r9; lea 8(%rbp),%rdi; and $-16,%rsp; call *slow_c(%rip); lea -48(%rbp),%rsp; pop %r9; pop %r8; pop %rcx; pop %rdx; pop %rsi; pop %rdi; pop %rbp; jmp *%rax\n"
        "text_in: push %rbp; mov %rsp,%rbp; and $-16,%rsp; call *text_c(%rip); leave; ret\n"
        "print_in: push %rbp; mov %rsp,%rbp; and $-16,%rsp; call *print_c(%rip); leave; ret\n"
        "zero_in: push %rbp; mov %rsp,%rbp; and $-16,%rsp; call *zero_c(%rip); leave; ret\n"
        ".globl run_on\nrun_on: push %rbp; mov %rsp,%rbp; push %rbx; push %r12; push %r13; push %r14; push %r15; push %r15; mov %rdi,%rsp; call *%rsi; lea -48(%rbp),%rsp; pop %r15; pop %r15; pop %r14; pop %r13; pop %r12; pop %rbx; pop %rbp; ret\n");
void *slow_c = c_slow, *text_c = c_text, *print_c = c_print, *zero_c = c_zero;

static int keep_marks; static Worker *workers[64]; static int nworkers = 1;
static void make(Worker *w, u32 f) // one body, from its text to its place
{
    if (setjmp(w->bail)) { fns[f].bad = 1; struct Err *e = malloc(sizeof *e); e->next = w->errs; e->pos = w->msg_pos; memcpy(e->msg, w->msg, sizeof e->msg); w->errs = e; return; }
    if (fns[f].ntypes && fns[f].of == f) return; // a template: only its signatures are made
    FORWARD(w, f); if (pieces) { u32 n = w->T.n * 48 + 4096; if ((size_t)(w->e - w->lim) < n) room(w, n); pieces[f] = (Piece){0, (u32)(w->e - code_w), w->nholes, 0, w->nstops, 0, w->nrels, 0, 0, 0}; }
    u8 *p = back(w, &w->T, f); atomic_store_explicit(&fns[f].entry, p, memory_order_release);
    if (pieces) { Piece *q = &pieces[f]; q->lo = (u32)(w->e - code_w); q->h1 = w->nholes; q->s1 = w->nstops; q->r1 = w->nrels; q->frame = (u32)w->frame * 8 + 64; while (workers[q->who] != w) q->who++; }
    if (keep_marks) { if (w->nmarks == w->mcap) w->marks = realloc(w->marks, (w->mcap = w->mcap ? w->mcap * 2 : 1024) * sizeof *w->marks); w->marks[w->nmarks][0] = f; w->marks[w->nmarks++][1] = w->nholes; }
}
static _Atomic u32 turn_; static int only_read;
static u32 *asked; static u32 round_n, round_at; // what this round makes: asked[0..round_n), or the text's own order; round_at: how many came before
static void *work(void *x)
{
    Worker *w = x;
    for (u32 i; (i = atomic_fetch_add(&turn_, 64)) < round_n;) {
        u32 to = i + 64 < round_n ? i + 64 : round_n; if (!only_read) { if (w->e - w->lim < 65536) room(w, 65536); seg_open(w, round_at + i); }
        for (u32 k = i; k < to; k++) {
            u32 f = asked ? asked[k] : k; w->cur = round_at + k;
            if (!only_read) make(w, f);
            else if (fns[f].ntypes && fns[f].of == f) continue;
            else if (setjmp(w->bail)) { struct Err *e = malloc(sizeof *e); e->next = w->errs; e->pos = w->msg_pos; memcpy(e->msg, w->msg, sizeof e->msg); w->errs = e; } else FORWARD(w, f);
        }
        if (!only_read) seg_close(w, round_at + to);
    }
    return 0;
}
static int report(void)
{
    struct Err *all[4096]; int n = 0; for (int i = 0; i < nworkers; i++) for (struct Err *e = workers[i]->errs; e && n < 4096; e = e->next) all[n++] = e;
    for (int i = 1; i < n; i++) { struct Err *e = all[i]; int j = i; for (; j && all[j - 1]->pos > e->pos; j--) all[j] = all[j - 1]; all[j] = e; }
    for (int i = 0; i < n; i++) fprintf(stderr, "line %d: %s\n", line_of(all[i]->pos), all[i]->msg);
    return n;
}
static void round_one(void)
{
    turn_ = 0;
    for (int i = 1; i < nworkers; i++) pthread_create(&workers[i]->th, 0, work, workers[i]);
    work(workers[0]); for (int i = 1; i < nworkers; i++) pthread_join(workers[i]->th, 0);
}
static int by_signature(const void *a, const void *b) { const Fn *x = &fns[*(const u32 *)a], *y = &fns[*(const u32 *)b]; return x->of != y->of ? (x->of < y->of ? -1 : 1) : memcmp(x->types, y->types, 4); }
static u32 *made_ids; static u32 nmade;
static void round_(void) // the text, then what it asked for, in the order of the signatures and not of who asked first, until nobody asks
{
    round_n = nfns; round_at = 0; asked = 0; round_one(); u32 from = nfns + 1;
    while (from < nall) { u32 n = nall - from; made_ids = realloc(made_ids, (nmade + n) * 4); asked = made_ids + nmade; for (u32 i = 0; i < n; i++) asked[i] = from + i; qsort(asked, n, 4, by_signature); round_at = nfns + nmade; nmade += n; from += n; round_n = n; round_one(); }
}
static int by_place(const void *a, const void *b) { const Seg *x = *(Seg *const *)a, *y = *(Seg *const *)b; return x->k0 != y->k0 ? (x->k0 < y->k0 ? -1 : 1) : x->k1 < y->k1 ? -1 : x->k1 > y->k1; }
// The only moment that sees the whole program: every piece goes to its place, which depends on the text and not on who wrote it or when, and every hole is filled.
static void finish(void)
{
    u32 n = 0; for (int i = 0; i < nworkers; i++) n += workers[i]->nsegs;
    Seg **all = malloc(n * sizeof *all); u32 at = CODE_MAX - 64; n = 0; for (int i = 0; i < nworkers; i++) for (u32 k = 0; k < workers[i]->nsegs; k++) all[n++] = &workers[i]->segs[k];
    qsort(all, n, sizeof *all, by_place);
    for (u32 i = 0; i < n; i++) {
        Seg *g = all[i]; u32 size = g->hi - g->lo; if (at - size < CODE_MAX / 2) die("too much code"); at -= size;
        int32_t by = (int32_t)(at - g->lo); memcpy(code_w + at, code_w + g->lo, size); g->hi = (u32)by;
        for (u32 k = g->k0; k < g->k1; k++) { Fn *f = &fns[k < nfns ? k : made_ids[k - nfns]]; if (f->entry) f->entry += by; }
    }
    code_lo = at & ~4095u;
    for (int i = 0; i < nworkers; i++) {
        Worker *w = workers[i];
        for (u32 q = 0; q < w->nsegs; q++) {
            Seg *g = &w->segs[q]; int32_t by = (int32_t)g->hi, x;
            for (u32 k = g->r0; k < g->r1; k++) { u8 *p = code_w + (w->rels[k] += (u32)by); memcpy(&x, p, 4); x -= by; memcpy(p, &x, 4); }
            for (u32 k = g->s0; k < g->s1; k++) w->stops[k].at += (u32)by;
            for (u32 k = g->h0; k < g->h1; k++) { Hole *h = &w->holes[k]; h->at += (u32)by; if (fns[h->fn].entry) answer(h->at, &fns[h->fn], h->tail); }
        }
    }
    free(all);
}
static char *read_text(const char *path, u32 *n)
{
    int fd = path ? open(path, O_RDONLY) : -1; struct stat st; if (fd < 0 || fstat(fd, &st)) die("cannot read %s", path ? path : "nothing");
    *n = (u32)st.st_size; char *tx = mmap(0, *n + 4096ul, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); for (u32 at = 0; at < *n;) { ssize_t k = read(fd, tx + at, *n - at); if (k <= 0) die("cannot read %s", path); at += (u32)k; }
    close(fd); return tx;
}
// The same program with one body changed: that body is made again, and who calls it is answered again. Nobody else is read.
static void edit(const char *path)
{
    double t0 = now(); u32 n, a = 0, z = 0; char *tx = read_text(path, &n); double t1 = now(); u32 m = n < text_len ? n : text_len;
    while (a + 16 <= m && _mm_movemask_epi8(_mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(text + a)), _mm_loadu_si128((const __m128i *)(tx + a)))) == 0xffff) a += 16;
    while (a < m && text[a] == tx[a]) a++;
    while (z + 16 <= m - a && _mm_movemask_epi8(_mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)(text + text_len - z - 16)), _mm_loadu_si128((const __m128i *)(tx + n - z - 16)))) == 0xffff) z += 16;
    while (z < m - a && text[text_len - 1 - z] == tx[n - 1 - z]) z++;
    u32 lo = 0, hi = nfns; while (hi - lo > 1) { u32 k = (lo + hi) / 2; if (fns[k].body < a) lo = k; else hi = k; }
    Fn *f = &fns[lo]; if (a <= f->body || text_len - z >= f->end) die("the change is not inside one body");
    if (f->early) die("a constant ran this function: the prototype does not run it again");
    u32 by = n - text_len; Worker *w = workers[0]; text = tx; text_len = n; f->end += by;
    for (u32 k = lo + 1; k < nfns; k++) fns[k].name.pos += by, fns[k].params += by, fns[k].body += by, fns[k].end += by;
    for (u32 k = nfns + 1; k < nall; k++) fns[k].name = fns[fns[k].of].name, fns[k].params = fns[fns[k].of].params, fns[k].body = fns[fns[k].of].body, fns[k].end = fns[fns[k].of].end;
    if (setjmp(w->bail)) die("line %d: %s", line_of(w->msg_pos), w->msg);
    if (body_end(w, f->body) != f->end) die("the change is not inside one body");
    double t2 = now(); u32 h = w->nholes, was = nall, who = 0, nk = 0, *again = 0; u8 *in = calloc(was, 1); // in: is it in `again`
    // the body itself and what was made of it; then who copied it, if what it offers is not the same as before
    for (u32 k = lo; k < was; k = k < nfns ? nfns + 1 : k + 1) if (k == lo || fns[k].of == lo) {
        Tape *old = fns[k].tape; int took = fns[k].small && old && old != &none_offered; fns[k].tape = 0; fns[k].small = f->end - f->body < 240; if (!in[k]) again = realloc(again, (nk + 1) * 4), again[nk++] = k, in[k] = 1;
        Tape *is = opt_inline && fns[k].small ? offered(w, k) : 0; if (!opt_inline || (!took && !is) || (took && is && is->n == old->n && is->nv == old->nv && !memcmp(is->t, old->t, is->n * sizeof *is->t))) continue;
        for (int i = 0; i < nworkers; i++) for (u32 j = 0; j < workers[i]->nasks; j++) if (workers[i]->asks[j].whom == k) { u32 c = workers[i]->asks[j].who; if (!in[c]) again = realloc(again, (nk + 1) * 4), again[nk++] = c, in[c] = 1; }
    }
    for (u32 k = 0; k < nk; k++) { if (fns[again[k]].early) die("a constant ran this function: the prototype does not run it again"); make(w, again[k]); }
    for (u32 k = was; k < nall; k++) make(w, k);
    if (report()) exit(1);
    double t3 = now();
    for (; h < w->nholes; h++) answer(w->holes[h].at, &fns[w->holes[h].fn], w->holes[h].tail);
    for (int i = 0; i < nworkers; i++) for (u32 k = 0; k < workers[i]->nholes; k++) { u32 to = workers[i]->holes[k].fn; if (to < was && in[to]) answer(workers[i]->holes[k].at, &fns[to], workers[i]->holes[k].tail), who++; }
    double t4 = now(); if (opt_stats) fprintf(stderr, "edit: read %.3f  found %.3f  made %.3f (%u functions)  answered %.3f (%u calls)  all %.3f ms\n", t1 - t0, t2 - t1, t3 - t2, nk, t4 - t3, who, t4 - t0);
}
// Many edits in a program that stays open, when whoever edits says which function it was. Each new body is a text of its own, so nobody else moves;
// and who copied a function, and who calls it, are lists by function, so nobody is searched for. One number changes in each edit.
typedef struct { u32 what, next; } Link;
static int by_time(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }
static void edits(u32 many, u32 m, const char *to)
{
    double t0 = now(); Worker *w = workers[0]; u32 na = 0, nh = 0, was = nall, len = text_len;
    for (int i = 0; i < nworkers; i++) na += workers[i]->nasks, nh += workers[i]->nholes;
    u32 ca = na * 2 + 4096, ch = nh * 2 + 4096, free_h = 0; Link *asks = malloc(ca * sizeof *asks); Hole *holes = malloc(ch * sizeof *holes); u32 *hnext = malloc(ch * 4), *asked_ = calloc(was, 4), *called = calloc(was, 4), *in = calloc(was, 4), *again = malloc(was * 4); na = nh = 1;
// by, turn: the body a call is in, and which writing of it. A call of a body that was written again since then is of nobody: its place in the list is used again.
    u32 *by = malloc(ch * 4), *turn = malloc(ch * 4), *times = calloc(was, 4);
#define ASK(a) do { if (na == ca) asks = realloc(asks, (ca *= 2) * sizeof *asks); asks[na] = (Link){(a).who, asked_[(a).whom]}; asked_[(a).whom] = na++; } while (0)
#define CALLS(h, who) do { u32 x_ = free_h; if (x_) free_h = hnext[x_]; else { if (nh == ch) ch *= 2, holes = realloc(holes, ch * sizeof *holes), hnext = realloc(hnext, ch * 4), by = realloc(by, ch * 4), turn = realloc(turn, ch * 4); x_ = nh++; } holes[x_] = (h); by[x_] = (who); turn[x_] = times[by[x_]]; hnext[x_] = called[(h).fn]; called[(h).fn] = x_; } while (0)
    for (int i = 0; i < nworkers; i++) { for (u32 k = 0; k < workers[i]->nasks; k++) ASK(workers[i]->asks[k]); for (u32 k = 0, m_ = 0; m_ < workers[i]->nmarks; m_++) for (; k < workers[i]->marks[m_][1]; k++) CALLS(workers[i]->holes[k], workers[i]->marks[m_][0]); }
    u32 *op = malloc(nfns * 4), *oe = malloc(nfns * 4); for (u32 k = 0; k < nfns; k++) op[k] = fns[k].params, oe[k] = fns[k].end;
    size_t room_ = len + 64ull + (size_t)many * 1500; if (room_ > 3u << 30) die("too many edits"); char *tx = mmap(0, room_ + 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); memcpy(tx, text, len); const char *old_text = text; text = tx; text_len = (u32)room_;
    double t1 = now(), *each = malloc(many * sizeof *each), sum = 0; u32 at = len + 32, made_n = 0, answered = 0, most = 0; u64 rnd = 88172645463325252ull;
    for (u32 e = 0; e < many; e++) {
        u32 f, d = 0;
        for (;;) { rnd ^= rnd << 13; rnd ^= rnd >> 7; rnd ^= rnd << 17; f = (u32)(rnd >> 16) % nfns; Fn *g = &fns[f]; if (f == m || g->early || g->ntypes || g->end - g->params > 1400) continue;
            for (d = g->body; d < g->end; d++) if (cls[(u8)tx[d]] == 2 && !cls[(u8)tx[d - 1]] && !cls[(u8)tx[d + 1]] && tx[d + 1] != '.') break; if (d < g->end) break; }
        Fn *g = &fns[f]; u32 n = g->end - g->params; memcpy(tx + at, tx + g->params, n); tx[at + n] = '\n'; tx[d - g->params + at] = (char)('1' + (tx[d] - '0') % 9); // what an editor would hand over: the new text, and whose it is
        double a = now();
        u32 body = g->body - g->params + at, nk = 0; g->params = at; g->body = body; at += n + 32; if (setjmp(w->bail)) die("%s", w->msg);
        g->end = body_end(w, body); if (g->end != at - 32) die("the change is not inside one body");
        Tape *old = g->tape; int took = g->small && old && old != &none_offered; g->tape = 0; g->small = g->end - g->body < 240; again[nk++] = f; in[f] = e + 1;
        Tape *is = opt_inline && g->small ? offered(w, f) : 0;
        if ((took || is) && !(took && is && is->n == old->n && is->nv == old->nv && !memcmp(is->t, old->t, is->n * sizeof *is->t))) for (u32 k = asked_[f]; k; k = asks[k].next) if (in[asks[k].what] != e + 1) in[asks[k].what] = e + 1, again[nk++] = asks[k].what;
        u32 h = w->nholes, q = w->nasks;
        u32 mk = w->nmarks; for (u32 k = 0; k < nk; k++) times[again[k]]++, make(w, again[k]);
        for (; q < w->nasks; q++) ASK(w->asks[q]);
        for (u32 k = h; mk < w->nmarks; mk++) for (; k < w->marks[mk][1]; k++) { answer(w->holes[k].at, &fns[w->holes[k].fn], w->holes[k].tail); CALLS(w->holes[k], w->marks[mk][0]); }
        for (u32 i = 0; i < nk; i++) for (u32 *l = &called[again[i]], k; (k = *l);) { if (turn[k] != times[by[k]]) { *l = hnext[k]; hnext[k] = free_h; free_h = k; } else answer(holes[k].at, &fns[again[i]], holes[k].tail), answered++, l = &hnext[k]; }
        a = now() - a; each[e] = a; sum += a; made_n += nk; if (nk > most) most = nk;
        w->nholes = h; w->nasks = q; w->nmarks = 0;
    }
    if (report()) exit(1);
    if (to) { FILE *o = fopen(to, "w"); if (!o) die("cannot write %s", to); u32 p = 0; for (u32 k = 0; k < nfns; k++) { fwrite(old_text + p, 1, op[k] - p, o); fwrite(tx + fns[k].params, 1, fns[k].end - fns[k].params, o); p = oe[k]; } fwrite(old_text + p, 1, len - p, o); fclose(o); }
    qsort(each, many, sizeof *each, by_time);
    if (opt_stats) fprintf(stderr, "%u edits: lists %.2f ms; us each: mean %.2f  half %.2f  99 of 100 %.2f  worst %.2f; %.2f functions and %.2f calls each, at most %u functions\n", many, t1 - t0, sum * 1e3 / many, each[many / 2] * 1e3, each[(u64)many * 99 / 100] * 1e3, each[many - 1] * 1e3, (double)made_n / many, (double)answered / many, most);
}

static u8 *stack_lo, *stack_hi; static const Global *computing;
static void on_trap(int sig, siginfo_t *si, void *c) // the processor refused: find who, and say it in the program's words
{
    ucontext_t *u = c; u32 at = (u32)((u8 *)u->uc_mcontext.gregs[REG_RIP] - code_x); out_flush(); int by = computing ? 1 : 0; if (by) dprintf(2, "computing `%.*s`: ", (int)computing->name.len, text + computing->name.pos);
    if (sig == SIGSEGV && (u8 *)si->si_addr >= stack_lo && (u8 *)si->si_addr < stack_lo + GUARD) {
        for (u64 *q = (u64 *)(((uintptr_t)si->si_addr | 4095) + 1), pc = u->uc_mcontext.gregs[REG_RIP]; (u8 *)q < stack_hi; q++) { u64 k = pc - (u64)code_x; if (k >= code_lo && k < CODE_MAX - 64) { at = (u32)k; break; } pc = *q; } // it was in a door: who called it
        u32 best = 0, id = 0; for (u32 i = 0; i < nall; i++) if (fns[i].entry) { u32 e = (u32)((u8 *)fns[i].entry - code_w); if (e <= at && e >= best) best = e, id = i; }
        dprintf(2, "%s:%d:%d: the stack is full\n", file_name, line_of(fns[id].name.pos), col_of(fns[id].name.pos)); _exit(1);
    }
    for (int i = 0; i < nworkers; i++) for (u32 k = 0; k < workers[i]->nstops; k++) if (workers[i]->stops[k].at == at) { Stop p = workers[i]->stops[k]; dprintf(2, "%s:%d:%d: ", file_name, line_of(p.pos), col_of(p.pos)); if (p.len == OF_TURNS) dprintf(2, "more than %lld turns\n", (long long)opt_turns); else if (p.len) dprintf(2, "index out of range (0 to %u)\n", p.len - 1); else dprintf(2, "division by zero\n"); _exit(1); }
    dprintf(2, "stop: signal %d at %p\n", sig, si->si_addr); _exit(102);
}
static void stack_up(void)
{
    size_t sz = GUARD + (64u << 20); stack_lo = mmap(0, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK, -1, 0); mprotect(stack_lo, GUARD, PROT_NONE); stack_hi = stack_lo + sz;
    static char alt[65536]; stack_t ss = {.ss_sp = alt, .ss_size = sizeof alt}; sigaltstack(&ss, 0);
    struct sigaction sa = {.sa_sigaction = on_trap, .sa_flags = SA_SIGINFO | SA_ONSTACK}; sigaction(SIGSEGV, &sa, 0); sigaction(SIGFPE, &sa, 0); sigaction(SIGILL, &sa, 0);
}
// A constant of the module is a function without parameters that runs now: the same two sweeps, the same machine code.
static void constants(Worker *w)
{
    lazy_worker = w; w->no_tail = w->counted = 1; u32 self = nfns; // one line past the last function: the constant being made
    nall = nfns + 1;
    made_table = mmap(0, sizeof *made_table * MADE_MAX * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); madvise(made_table, sizeof *made_table * MADE_MAX * 2, MADV_NOHUGEPAGE);
    for (u32 i = 0; i < nglobals; i++) {
        Global *g = &globals[i]; if (!g->init) continue;
        if (setjmp(w->bail)) die("line %d: %s", line_of(w->msg_pos), w->msg);
        memset(&fns[self], 0, sizeof *fns); begin(w, self); seek(w, g->init); u32 pos = w->pos; Val v = made(w, expr(w, 0));
        if (!g->ty) g->ty = v.ty == T_LIT ? T_I32 : v.ty;
        v = typed(w, v, g->ty, pos); i64 k = v.v;
        if (v.k != 1) { ret(w, v, 1); u32 h = w->nholes; u8 *p = back(w, &w->T, self); for (; h < w->nholes; h++) sites_add(w->holes[h].at, w->holes[h].fn); computing = g; memcpy(data_x + TURNS, &opt_turns, 8); k = run_on(stack_hi, p + to_x); computing = 0; }
        g->k = k; g->known = 1; if (!g->konst) memcpy(data_x + g->at, &k, t_bits[g->ty] / 8);
    }
    w->counted = 0; w->nholes = 0; lazy_made = 0; w->nrels = w->nstops = 0; memset(&fns[self], 0, sizeof *fns); // what was made to run here counted its turns: the program has its own, made again from the text
    for (u32 i = 0; i < nall; i++) if (i > self) fns[fns[i].of].early = 1, atomic_store_explicit(&fns[i].entry, 0, memory_order_relaxed); else if (atomic_load_explicit(&fns[i].entry, memory_order_relaxed)) fns[i].early = 1, atomic_store_explicit(&fns[i].entry, 0, memory_order_relaxed);
}
static void map_code(void)
{
    int fd = memfd_create("code", MFD_CLOEXEC); if (fd < 0 || ftruncate(fd, CODE_MAX)) die("no memory for code");
    u8 *all = mmap(0, (size_t)CODE_MAX + DATA_MAX, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    code_x = mmap(all, CODE_MAX, PROT_READ | PROT_EXEC, MAP_SHARED | MAP_FIXED, fd, 0); code_w = mmap(0, CODE_MAX, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    data_x = mmap(all + CODE_MAX, DATA_MAX, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0); close(fd);
    if (code_x == MAP_FAILED || code_w == MAP_FAILED || data_x == MAP_FAILED) die("no memory for code");
    madvise(data_x, DATA_MAX, MADV_NOHUGEPAGE); // a page of 2 MB costs 0.2 ms to be made clean, and 2 MB
    to_x = code_x - code_w; data_put(0, 64, 16); // the first words are the addresses of what the program asks of its host
}
static void host_calls(void) // four doors to the host, at the end of the code, through four words of the data: nothing to move
{
    u8 *e = code_w + CODE_MAX - 64; u8 **door[] = {&rt_slow, &rt_print, &rt_text, &rt_zero}; void *to[] = {slow_in, print_in, text_in, zero_in};
    for (int i = 0; i < 4; i++, e += 16) { e[0] = 0xff; e[1] = 0x25; int32_t d = (int32_t)(data_x + i * 8 - (e + to_x) - 6); memcpy(e + 2, &d, 4); *door[i] = e; memcpy(data_x + i * 8, &to[i], 8); }
    code_left = CODE_MAX / 2;
}
static int run(u8 *entry)
{
    i64 r = run_on(stack_hi, entry); out_flush();
    return (int)(r & 255);
}
// A kept program is the code and the data as they are: every distance in them is relative, so they work wherever they are put.
typedef struct { char tag[8]; u64 code_at, code_n, data_n, entry; } Kept;
static void keep(const char *path, u8 *entry)
{
    u64 at = code_lo; Kept k = {"shuttle", at, CODE_MAX - at, (data_n + 4095ull) & ~4095ull, (u64)(entry - code_w)}; static char page[4096]; memcpy(page, &k, sizeof k); memset(data_x, 0, 64); // where this compiler has its doors means nothing to whoever runs the file
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0755); if (fd < 0 || write(fd, page, 4096) != 4096 || write(fd, code_w + at, k.code_n) != (ssize_t)k.code_n || write(fd, data_x, k.data_n) != (ssize_t)k.data_n) die("cannot keep the program"); close(fd);
}
static int run_kept(const char *path)
{
    int fd = open(path, O_RDONLY); Kept k; if (fd < 0 || read(fd, &k, sizeof k) != sizeof k || memcmp(k.tag, "shuttle", 8)) die("not a kept program");
    u8 *all = mmap(0, k.code_n + DATA_MAX, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); code_x = all - k.code_at;
    mmap(all, k.code_n, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_FIXED, fd, 4096); data_x = mmap(all + k.code_n, k.data_n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED, fd, (off_t)(4096 + k.code_n));
    void *to[] = {slow_in, print_in, text_in, zero_in}; memcpy(data_x, to, sizeof to);
    return run(code_x + k.entry);
}
// A delivered program: an executable with what `main` reaches and nothing else. No compiler is in it, and no page of it is both written and run.
// These are the doors it may ask for, each only if somebody asks. The numbers 0x1bad.... are places, known when the file is put together.
//   1000 how many bytes wait to go out, where they go (0: the output, 1: the errors), and 4096 bytes for them   2000 the name of the source   3ff0 the line before the first of the sites
//   4ff0 the line before the first of the functions   5000 the length of the name   6000 who hears that the processor refused   6800, 6900 the texts of d_print and of d_refused   7000 the distance to main
//   9000 how many bytes the functions take   a000 where they begin   8000 the 16 KB where a refusal is heard when the stack is full
// The way in and the doors from d_flush to d_refused are written three times: 0 for who may be refused, 2 for who may fill the stack, 1 for both. Who may fill it is given 64 MB, as in `run`: the system
// makes the stack larger as it is used, up to a limit that a process may change; below the limit nothing is mapped, so what goes past it is refused.
#define WAYS(n) extern const u8 d_in##n[], d_in##n##_flush[], d_flush##n[], d_text##n[], d_print##n[], d_refused##n[], d_refused##n##_end[];
WAYS(0) WAYS(1) WAYS(2)
extern const u8 d_quiet[], d_says[], d_says_flush[], d_zero[], d_end[];
__asm__(".section .rodata\n.intel_syntax noprefix\n"
        "d_quiet: .byte 0xe8; .long 0x1bad7000; movzx edi,al; push 60; pop rax; syscall\n"
        "d_says: .byte 0xe8; .long 0x1bad7000; movzx ebx,al; .byte 0xe8; d_says_flush: .long 0; mov edi,ebx; push 60; pop rax; syscall\n"
        ".macro DOORS n\n"
        "d_in\\n:\n"
        ".if \\n\npush 0x4000000; push 0x4000000; mov rsi,rsp; push 3; pop rdi; mov eax,160; syscall; push 16384; push 0; push 0x1bad8000; mov rdi,rsp; xor esi,esi; mov eax,131; syscall; add rsp,40; push 11; pop rdi; call 1f\n.endif\n"
        ".if \\n != 2\npush 4; pop rdi; call 1f; push 8; pop rdi; call 1f\n.endif\n"
        ".byte 0xe8; .long 0x1bad7000; movzx ebx,al; .byte 0xe8; d_in\\n\\()_flush: .long 0; mov edi,ebx; push 60; pop rax; syscall\n"
        "1: push 0; push 0; push 0xc000004; push 0x1bad6000; mov rsi,rsp; xor edx,edx; push 8; pop r10; push 13; pop rax; syscall; add rsp,32; ret\n" // SA_ONSTACK, SA_RESTORER, SA_SIGINFO; nobody comes back from there
        "d_flush\\n: mov esi,0x1bad1000; mov edx,[rsi]; and dword ptr [rsi],0; mov edi,[rsi+4]; inc edi; add esi,8; push 1; pop rax; syscall; ret\n"
        "d_text\\n: mov edx,esi; mov esi,edi; mov edi,0x1bad1000\n"
        "2: mov ecx,[rdi]; cmp ecx,4096; jb 3f; push rdx; push rsi; push rdi; call d_flush\\n; pop rdi; pop rsi; pop rdx; jmp 2b\n"
        "3: lodsb; mov [rdi+rcx+8],al; inc dword ptr [rdi]; dec edx; jnz 2b; ret\n"
        "d_print\\n: mov rax,rdi; dec esi; jg 7f; mov r8,rsp; sub rsp,24; mov r9d,esi; test esi,esi; jnz 4f; test rax,rax; js 5f; dec r9d; jmp 4f; 5: neg rax\n" // r9d: 0 when there is a sign to write
        "4: push 10; pop rcx; 6: xor edx,edx; div rcx; add dl,48; dec r8; mov [r8],dl; test rax,rax; jnz 6b; test r9d,r9d; jnz 8f; dec r8; mov byte ptr [r8],45\n"
        "8: mov rdi,r8; lea esi,[rsp+24]; sub esi,edi; call 9f; add rsp,24; ret\n"
        "9: mov edx,esi; mov rsi,rdi; mov edi,0x1bad1000; jmp 2b\n"
        "7: push 4; pop rsi; mov edi,0x1bad6800; test eax,eax; jnz d_text\\n; mov edi,0x1bad6804; inc esi; jmp d_text\\n\n"
        ".ascii \"truefalse\"\n"
        "d_refused\\n: mov rbx,[rdx+168]\n" // where it was
        ".if \\n == 1\nmov r12d,edi; cmp edi,11; jne 9f\n.endif\n"
        ".if \\n\nmov r8,[rsi+16]; or r8,4095; inc r8; mov ecx,0x1bada000; 3: mov rax,rbx; sub rax,rcx; cmp rax,0x1bad9000; jb 9f; mov rbx,[r8]; add r8,8; jmp 3b; 9:\n.endif\n" // in a door: the first address of the program that the stack has is who called it
        "call d_flush\\n; mov byte ptr [rsi-4],1\n" // rsi is still the place of the bytes
        ".if \\n == 1\ncmp r12d,11; jne 8f\n.endif\n"
        ".if \\n\nmov ebp,0x1bad4ff0; 6: add ebp,16; cmp [rbp+16],ebx; jbe 6b\n.endif\n" // of the functions, the last that begins before it
        ".if \\n == 1\njmp 7f\n.endif\n"
        ".if \\n != 2\n8: mov ebp,0x1bad3ff0; 1: add ebp,16; cmp [rbp],ebx; jne 1b\n.endif\n"
        "7: mov edi,0x1bad2000; mov esi,0x1bad5000; call d_text\\n; call 5f; mov edi,[rbp+4]; xor esi,esi; call d_print\\n; call 5f; mov edi,[rbp+8]; xor esi,esi; call d_print\\n\n"
        ".if \\n\nmov edi,0x1bad6a00; push 20; pop rsi\n.endif\n"
        ".if \\n == 1\ncmp r12d,11; je 2f\n.endif\n"
        ".if \\n != 2\nmov edi,0x1bad6900; push 19; pop rsi; mov ebx,[rbp+12]; test ebx,ebx; jz 2f; mov edi,0x1bad6913; push 27; pop rsi; call d_text\\n\n"
        "lea edi,[rbx-1]; xor esi,esi; call d_print\\n; mov edi,0x1bad692e; push 2; pop rsi\n.endif\n"
        "2: call d_text\\n; call d_flush\\n; push 1; pop rdi; push 60; pop rax; syscall\n"
        "5: mov edi,0x1bad6b00; push 1; pop rsi; jmp d_text\\n\n"
        ".if \\n != 2\n.ascii \": division by zero\"; .byte 10; .ascii \": index out of range (0 to )\"; .byte 10\n.endif\n"
        ".if \\n\n.ascii \": the stack is full\"; .byte 10\n.endif\n"
        "d_refused\\n\\()_end:\n"
        ".endm\nDOORS 0\nDOORS 1\nDOORS 2\n"
        "d_zero: mov ecx,esi; xor eax,eax; rep stosb; ret\n"
        "d_end:\n.att_syntax\n.text\n");
static u32 put_door(u8 *to, u32 at, const u8 *from, const u8 *end) { memcpy(to + at, from, (size_t)(end - from)); return at + (u32)(end - from); }
static void set4(u8 *p, i64 v) { int32_t x = (int32_t)v; memcpy(p, &x, 4); }
// How many bytes of stack the calls from go[0] may need: ~0 when a function may call itself, by any way. at: is it reached (1); 2: it is being looked at; 3: done.
static u32 deepest(const u32 *go, u32 *at, u32 n)
{
    u32 *way = malloc(n * 4), *next_ = calloc(nall, 4), *deep = calloc(nall, 4), k = 0, most = 0; way[k++] = go[0]; at[go[0]] = 2;
    while (k) {
        u32 f = way[k - 1]; const Piece *q = &pieces[f]; const Worker *w = workers[q->who];
        if (q->h0 + next_[f] < q->h1) { const Hole *h = &w->holes[q->h0 + next_[f]]; u32 to = h->fn; if (to == f && h->tail) { next_[f]++; continue; } if (at[to] == 2) { most = ~0u; break; } if (at[to] == 1) at[to] = 2, way[k++] = to; else { if (deep[to] > deep[f]) deep[f] = deep[to]; next_[f]++; } }
        else { at[f] = 3; u64 all = (u64)deep[f] + q->frame; most = deep[f] = all > 1u << 30 ? 1u << 30 : (u32)all; k--; }
    }
    free(way); free(next_); free(deep); return most;
}
static u32 *line_at, nlines; // where every line begins: a program with many places to stop asks for many
static void lines_known(void) { line_at = malloc(((size_t)text_len + 2) * 4); line_at[nlines++] = 0; for (u32 i = 0; i < text_len; i++) if (text[i] == '\n') line_at[nlines++] = i + 1; }
static void place_in(u32 z[2], u32 pos) { u32 lo = 0, hi = nlines; while (hi - lo > 1) { u32 mid = (lo + hi) / 2; if (line_at[mid] <= pos) lo = mid; else hi = mid; } z[0] = lo + 1; z[1] = pos - line_at[lo] + 1; }
static void deliver(const char *path, u32 m)
{
    u32 *go = malloc(nall * 4), *at = calloc(nall, 4), n = 0, size = 0; go[n++] = m; at[m] = 1; int says = 0, stops = 0, zero = 0, data = 0;
    for (u32 k = 0; k < n; k++) { // only what is reached
        const Piece *q = &pieces[go[k]]; const Worker *w = workers[q->who]; size += q->hi - q->lo;
        for (u32 h = q->h0; h < q->h1; h++) if (!at[w->holes[h].fn]) at[w->holes[h].fn] = 1, go[n++] = w->holes[h].fn;
        for (u32 j = q->r0; j < q->r1; j++) { int32_t x; memcpy(&x, code_w + w->rels[j], 4); i64 t = (i64)w->rels[j] + 4 + x - (i64)(CODE_MAX - 64); if (t >= 0 && t < 64) { if (t == 48) zero = 1; else says = 1; } else data = 1; }
        stops += (int)(q->s1 - q->s0);
    }
    int deep = deepest(go, at, n) > 4u << 20, doors = stops || deep; if (doors) says = 1, lines_known(); // deep: the 8 MB a process is given may not be enough
#define WAY(n) {d_in##n, d_in##n##_flush, d_flush##n, d_text##n, d_print##n, d_refused##n, d_refused##n##_end}
    static const u8 *const ways[3][7] = {WAY(0), WAY(1), WAY(2)}; const u8 *const *way = ways[!deep ? 0 : stops ? 1 : 2], *d_flush = way[2], *d_text = way[3], *d_print = way[4], *d_refused = way[5], *d_done = way[6];
    const u32 full = deep ? 20 : 0, texts = full + (stops || !deep ? 48 : 0); // the last bytes of d_refused: what it says
    u32 lines = doors ? (u32)stops + (deep ? n + 1 : 0) : 0;
    u32 name = (u32)strlen(file_name), used = data ? data_n : 0; while (used > 64 && !data_x[used - 1]) used--; // what is zero at its end is not in the file
    u32 kept = used > 64 ? used - 64 : 0, all = data ? data_n - 64 : 0, parts = says || all ? 3 : 2, head = 64 + 56 * parts; u8 *o = calloc(1, head + size + 2048 + name + (size_t)lines * 16 + kept); const u64 base = 0x400000;
    const u8 *from = doors ? way[0] : says ? d_says : d_quiet, *to = doors ? d_flush : says ? d_in0 : d_says; u32 e = put_door(o, head, from, to), body = e, flush = 0, text_ = 0, print = 0, refused = 0, zeros = 0, prints = 0;
    for (u32 k = 0; k < n; k++) { const Piece *q = &pieces[go[k]]; const Worker *w = workers[q->who]; for (u32 j = q->r0; j < q->r1; j++) { int32_t x; memcpy(&x, code_w + w->rels[j], 4); if ((i64)w->rels[j] + 4 + x == (i64)CODE_MAX - 48) prints = 1; } }
    if (says) flush = body, text_ = body + (u32)(d_text - d_flush), print = body + (u32)(d_print - d_flush), refused = body + (u32)(d_refused - d_flush), e = put_door(o, e, d_flush, doors ? d_done : prints ? d_refused : d_print);
    if (zero) zeros = e, e = put_door(o, e, d_zero, d_end);
    u32 file = e; if (doors) memcpy(o + e, file_name, name), e += name;
    u32 sites_ = e, ns = 0, entries = e + (u32)stops * 16; e += lines * 16; const u32 first = e;
    for (u32 k = 0; k < n; k++) at[go[k]] = e - pieces[go[k]].lo, e += pieces[go[k]].hi - pieces[go[k]].lo; // from here on: what to add
    u32 end = e; e += kept; u64 state = base + 0x1000 * ((end + 4095) / 4096) + (end & 4095), vars = state; state += (all + 7) & ~7u; // the page after the last of the code, at the same place in it
    for (u32 k = 0; k < n; k++) {
        const Piece *q = &pieces[go[k]]; const Worker *w = workers[q->who]; u32 by = at[go[k]]; memcpy(o + (u32)(q->lo + by), code_w + q->lo, q->hi - q->lo);
        for (u32 j = q->r0; j < q->r1; j++) {
            int32_t x; u32 p = w->rels[j]; memcpy(&x, code_w + p, 4); i64 t = (i64)p + 4 + x - (i64)(CODE_MAX - 64);
            if (t >= 0 && t < 64) set4(o + (u32)(p + by), (i64)(t == 48 ? zeros : t == 16 ? print : text_) - (p + by + 4)); else set4(o + (u32)(p + by), (i64)(vars - base) + (t - 64 - 64) - (p + by + 4));
        }
        for (u32 h = q->h0; h < q->h1; h++) { u32 p = w->holes[h].at + by, f = w->holes[h].fn; set4(o + p, (i64)((u8 *)fns[f].entry - code_w) + at[f] - (p + 4)); }
        for (u32 h = q->s0; h < q->s1; h++) { const Stop *x = &w->stops[h]; u32 z[4] = {(u32)base + x->at + by, 0, 0, x->len}; place_in(z + 1, x->pos); memcpy(o + sites_ + 16 * ns++, z, 16); }
        if (deep) { const Name *is = &fns[go[k]].name; u32 z[4] = {(u32)base + q->lo + by}; place_in(z + 1, is->pos); memcpy(o + entries + 16 * k, z, 16); }
    }
    if (deep) memset(o + entries + 16 * n, 0xff, 16); // nothing begins after it
    for (u32 p = head; p + 4 <= file; p++) { // the places
        u32 x, y; memcpy(&x, o + p, 4); if (x >> 16 != 0x1bad) continue; y = x & 0xfff;
        switch (x & 0xf000) {
        case 0x1000: set4(o + p, (i64)state + y); break;
        case 0x2000: set4(o + p, (i64)base + file); break;
        case 0x3000: set4(o + p, (i64)(base + sites_) - 16); break;
        case 0x4000: set4(o + p, (i64)(base + entries) - 16); break;
        case 0x5000: set4(o + p, name); break;
        case 0x6000: set4(o + p, (i64)base + (y >= 0x900 ? refused + (u32)(d_done - d_refused) + (y >= 0xb00 ? 0 - texts : y >= 0xa00 ? 0 - full : y - 0x900 - texts) : y >= 0x800 ? refused - 9 + y - 0x800 : refused)); break;
        case 0x8000: set4(o + p, (i64)state + 4112); break;
        case 0x9000: set4(o + p, end - first); break;
        case 0xa000: set4(o + p, (i64)base + first); break;
        case 0x7000: set4(o + p, (i64)((u8 *)fns[m].entry - code_w) + at[m] - (p + 4)); break;
        }
        p += 3;
    }
    if (says) { u32 p = head + (u32)((doors ? way[1] : d_says_flush) - from); set4(o + p, (i64)flush - (p + 4)); }
    if (kept) memcpy(o + end, data_x + 64, kept);
    static const u8 id[] = {0x7f, 'E', 'L', 'F', 2, 1, 1}; memcpy(o, id, 7); u16 h[] = {2, 62}; memcpy(o + 16, h, 4); set4(o + 20, 1); u64 q[] = {base + head, 64}; memcpy(o + 24, q, 16); u16 g[] = {64, 56, (u16)parts, 64}; memcpy(o + 52, g, 8);
    u32 at_ = 64;
#define PART(type, flags, off, where, in_file, in_memory, align) do { u32 a_[] = {type, flags}; u64 b_[] = {off, where, where, in_file, in_memory, align}; memcpy(o + at_, a_, 8); memcpy(o + at_ + 8, b_, 48); at_ += 56; } while (0)
    PART(1, 5, 0, base, end, end, 4096); PART(0x6474e551, 6, 0, 0, 0, 0, 16); if (parts == 3) PART(1, 6, end, vars, kept, ((all + 7) & ~7u) + (says ? 4104 : 0) + (deep ? 8 + 16384 : 0), 4096);
#undef PART
    struct stat to_, src; if (!stat(path, &to_) && !stat(file_name, &src) && to_.st_ino == src.st_ino && to_.st_dev == src.st_dev) die("--out would write over the program itself");
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0755); if (fd < 0 || write(fd, o, e) != (ssize_t)e) die("cannot write %s", path);
    struct stat st; if (!fstat(fd, &st) && !(st.st_mode & 0100)) fchmod(fd, (st.st_mode & 07777) | (st.st_mode & 0444) >> 2); close(fd); // a file that was there: who may read it may run it
    if (opt_stats) fprintf(stderr, "%u bytes: %u of headers, %u of doors, %u of code in %u functions of %u, %u of data, %u for the %d places to stop\n", e, head, file - head + (doors ? name : 0) + (deep ? (n + 1) * 16 : 0), size, n, nfns, kept, (u32)stops * 16, stops);
}
static void show(const Tape *T)
{
    for (u32 i = 0; i < T->n; i++) { const Node *d = &T->t[i]; printf("%4u  %-6s %-4s cc=%-2d a=%s%u  %s%lld\n", i, op_name[d->op], d->ty <= T_LIT ? t_name[d->ty] : "", d->cc, d->a & VAR ? "v" : "", d->a & ~VAR, d->imm ? "#" : (u32)d->b & VAR ? "v" : "", d->imm ? (long long)d->b : (long long)((u32)d->b & ~VAR)); }
}
// The same tape, read forward, as C: a second way out, and a second opinion on the first. The operations are the lines of OPS, as text.
static void c_ref(u32 r) { printf(r & VAR ? "v%u" : "n%u", r & ~VAR); }
static void c_b(const Node *d) { if (d->imm) printf("INT64_C(%lld)%s", (long long)(d->b == INT64_MIN ? d->b + 1 : d->b), d->b == INT64_MIN ? "-1" : ""); else c_ref((u32)d->b); }
static const char *c_ty(int t) { static const char *const n[] = {"i64", "u8", "u8", "u16", "u32", "u64", "int8_t", "int16_t", "int32_t", "i64"}; return n[t]; }
static void c_head(u32 f) { printf("static i64 f%u(", f); for (int k = 0; k < fns[f].np; k++) printf("%si64 p%d", k ? ", " : "", k); printf("%s)", fns[f].np ? "" : "void"); }
static void c_body(const Tape *T, u32 f)
{
    c_head(f); printf("\n{\n    _Alignas(16) u64 frame[%u]; (void)frame;\n", T->arrays + 1);
    for (u32 i = 0; i < T->n; i++) if (T->t[i].op < N_PURE || T->t[i].op == KONST || T->t[i].op == PARAM || T->t[i].op == LDV || T->t[i].op == LDX || T->t[i].op == CALL || (T->t[i].op == LANES && T->t[i].ty)) printf("    i64 n%u;\n", i);
    for (u32 i = 0; i < T->nv; i++) if (T->v[i].entry) printf("    i64 v%u = (i64)(%s + %d);\n", i, T->v[i].entry == 1 ? "data" : "frame", T->v[i].base); else printf("    i64 v%u;\n", i);
    if (T->again) printf("top:;\n");
    for (u32 i = 0; i < T->n; i++) {
        const Node *d = &T->t[i]; printf("    ");
        switch (d->op) {
        case PARAM: printf("n%u = p%u;", i, d->a); break;
        case KONST: printf("n%u = ", i); c_b(&(Node){.imm = 1, .b = d->b}); printf(";"); break;
        case LDV: printf("n%u = *(%s *)(data + %lld);", i, c_ty(d->ty), (long long)d->b); break;
        case STV: printf("*(%s *)(data + %lld) = (%s)", c_ty(d->ty), d->imm ? (long long)d->a : (long long)d->b, c_ty(d->ty)); if (d->imm) c_b(d); else c_ref(d->a); printf(";"); break;
        case LDX: printf("n%u = ((%s *)", i, c_ty(d->ty)); c_ref((u32)d->b); printf(")["); c_ref(d->a); printf("];"); break;
        case STX: printf("((%s *)", c_ty(d->ty)); c_ref((u32)((u64)d->b >> 32)); printf(")["); c_ref(d->a); printf("] = (%s)", c_ty(d->ty)); c_ref((u32)d->b); printf(";"); break;
        case BOUND: printf("if ((u64)"); c_ref(d->a); printf(" >= %lldu) stop(%d, %d, %lld);", (long long)d->b, line_of((u32)T->t[i + 1].b), col_of((u32)T->t[i + 1].b), (long long)d->b); break;
        case SET: printf("v%u = ", d->a); c_b(d); printf(";"); break;
        case CMP: if (d[1].op == CSET) { printf("int k%u = %s(", i, op_name[d[1].cc]); c_ref(d->a); printf(", "); c_b(d); printf(", %d);", is_signed(d->ty)); } break;
        case CSET: { u32 k = i; while (T->t[k].op != CMP) k--; printf("if (k%u) v%u = ", k, d->a ^ VAR); c_ref((u32)d->b); printf(";"); break; }
        case AGAIN: printf("{ "); for (u32 k = 0; k < d->a; k++) { const Node *g = d - d->a + k; printf("i64 q%u = ", g->cc); if (g->imm) c_b(g); else c_ref(g->a); printf("; "); } for (u32 k = 0; k < d->a; k++) printf("p%u = q%u; ", k, k); printf("goto top; }"); break;
        case JF: { const Node *c = d - 1; printf("if (!%s(", op_name[d->cc]); c_ref(c->a); printf(", "); c_b(c); printf(", %d)) goto l%u;", is_signed(d->ty), d->a); break; }
        case JMP: printf("goto l%u;", d->a); break;
        case LABEL: printf("l%u:;", d->a); break;
        case HEAD: printf("h%u:;", i); break;
        case NEXT: { u32 k = i; while (T->t[k].op != BACK) k++; printf("if (v%u == ", d->a); c_b(d); printf(") goto l%u; v%u++;", T->t[k + 1].a, d->a); break; }
        case BACK: printf("goto h%u;", d->a); break;
        case LANE: break;
        case LANES: { // one element at a time: the C compiler makes its own lanes
            const Node *t = d - d->a; int n = (int)d->a; if (d->ty) printf("n%u = 0; ", i); printf("for (i64 k = 0; k < %lld; k++) { ", (long long)d->b);
            for (int k = 0; k < n; k++) {
                const char *of = t[k].b >> 32 == 1 ? "data" : "(u8 *)frame"; if (t[k].cc != STX) printf("%s l%d = (%s)", c_ty(t[k].ty), k, c_ty(t[k].ty));
                if (t[k].cc == KONST) printf("%lld; ", (long long)t[k].b); else if (t[k].cc == PARAM) c_ref(t[k].a), printf("; "); else if (t[k].cc == LDX) printf("((%s *)(%s + %u))[k]; ", c_ty(t[k].ty), of, (u32)t[k].b);
                else if (t[k].cc == STX) printf("((%s *)(%s + %u))[k] = l%u; ", c_ty(t[k].ty), of, (u32)t[k].b, t[k].a); else { printf("%s(l%u, ", op_name[t[k].cc], t[k].a); printf(t[k].imm ? "%lld" : "l%lld", (long long)t[k].b); printf(", %d); ", is_signed(t[k].ty)); }
            }
            if (d->ty) printf("n%u = (%s)((u64)n%u + (u64)(i64)(%s)l%d); ", i, c_ty(d->ty), i, d->cc ? "int32_t" : "u32", n - 1);
            printf("}"); break;
        }
        case ZERO: printf("memset(frame + %u, 0, %lld);", d->a, (long long)d->b); break;
        case CALL: printf("n%u = f%u(", i, d->a); for (int k = 0; k < d->cc; k++) { if (k) printf(", "); const Node *g = d - d->cc + k; if (g->imm) c_b(g); else c_ref(g->a); } printf(");"); break;
        case PRT: if (d->cc) { printf("put("); c_ref(d[-1].a); printf(", %d);", is_signed(d->ty) ? 1 : d->ty == T_BOOL ? 2 : 0); } else { printf("fwrite(\""); for (i64 k = 0; k < d->b; k++) printf("\\%03o", (u8)workers[0]->strs[d->a + k]); printf("\", 1, %lld, stdout);", (long long)d->b); } break;
        case RET: printf("return "); if (d->cc) c_b(d); else printf("0"); printf(";"); break;
        default: if (d->op < N_PURE) {
            if (d->op == DIV && !d->cc) { const Node *q = d + 1; if (q->op == SITE) { printf("if (!"); c_ref((u32)d->b); printf(") stop(%d, %d, 0); ", line_of((u32)q->b), col_of((u32)q->b)); } }
            printf("n%u = (%s)%s(", i, d->op >= EQ ? "i64" : c_ty(d->ty), op_name[d->op]); c_ref(d->a); printf(", "); c_b(d); printf(", %d);", is_signed(d->ty)); }
        }
        printf("\n");
    }
    printf("}\n");
}
static int to_c(u32 m)
{
    printf("#include <inttypes.h>\n#include <stdint.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#pragma GCC diagnostic ignored \"-Wunused\"\ntypedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64; typedef int64_t i64;\n");
#define OP(n, c, e) printf("static inline i64 %s(i64 A, i64 B, int S) { (void)S; return %s; }\n", #n, #e);
    OPS(OP)
#undef OP
    printf("static _Noreturn void stop(int l, int c, long long n) { fflush(stdout); fprintf(stderr, \"%s:%%d:%%d: \", l, c); if (n) fprintf(stderr, \"index out of range (0 to %%lld)\\n\", n - 1); else fprintf(stderr, \"division by zero\\n\"); exit(1); }\n", file_name);
    printf("static void put(i64 v, int k) { if (k == 2) fputs(v ? \"true\" : \"false\", stdout); else if (k) printf(\"%%\" PRId64, v); else printf(\"%%\" PRIu64, (u64)v); }\n");
    Worker *w = workers[0]; if (setjmp(w->bail)) die("line %d: %s", line_of(w->msg_pos), w->msg);
    static Tape *all[1 << 20]; for (u32 i = 0; i < nall; i++) { if (i >= 1 << 20) die("too many functions"); if (i == nfns || (i < nfns && fns[i].ntypes)) continue; ahead(w, i); all[i] = keep_tape(w, &w->T); }
    u32 dn = data_n; printf("_Alignas(16) static u8 data[%u] = {", dn); for (u32 i = 64; i < dn; i++) if (data_x[i]) printf("[%u]=%u,", i, data_x[i]); printf("};\n");
    for (u32 i = 0; i < nall; i++) if (all[i]) c_head(i), printf(";\n");
    for (u32 i = 0; i < nall; i++) if (all[i]) c_body(all[i], i);
    printf("int main(void) { int r = (int)(f%u() & 255); fflush(stdout); return r; }\n", m);
    return 0;
}
// Every operation, in every type, with its operands in registers, in the frame and as numbers, against the line that defines it.
static int prove(void)
{
    static const i64 pick[] = {0, 1, 2, 3, 5, 7, 8, 9, 63, 64, 127, 128, 129, 255, 256, 32767, 32768, 65535, 65536, 2147483647, 2147483648ll, 4294967295ll, 4294967296ll, INT64_MAX, INT64_MIN, -1, -2, -3, -128, -129, -32768, -2147483648ll};
    enum { NP = sizeof pick / sizeof *pick }; Worker *w = workers[0]; u64 n = 0, wrong = 0; fns = calloc(1, sizeof *fns); nfns = 1; fns[0].np = 2;
    if (setjmp(w->bail)) die("%s", w->msg);
    for (int op = 0; op < N_PURE; op++) for (int ty = T_U8; ty <= T_I64; ty++) for (int form = 0; form < 5 + NP; form++) {
        int imm = form >= 5; i64 k = imm ? fit(ty, pick[form - 5]) : 0;
        if (op == SHL || op == SHR) { if (!imm || k < 0 || k >= t_bits[ty] || (op == SHR && is_signed(ty))) continue; }
        if (imm && (!is32(k) || op == SUB || (op == DIV && (!is_signed(ty) || k < 2 || log2_of(k) < 0)))) continue; // ahead() never writes these: x - 1 is x + -1
        // forms 0: a op b; 1: both read again after; 2: b op a's twin; 3 and 4: enough alive at once to push operands to the frame
        begin(w, 0); raw(w, (Node){.op = PARAM, .ty = (u8)ty}); raw(w, (Node){.op = PARAM, .ty = (u8)ty, .a = 1});
        u32 live[20], nl = 0; if (form >= 3 && form < 5) for (; nl < 14; nl++) live[nl] = put(w, ADD, T_U64, 0, nl & 1, 1, 1000 + nl);
        u32 a = 0, b = 1; if (form == 4) { a = put(w, ADD, ty, 0, 0, 1, 0); b = put(w, ADD, ty, 0, 1, 1, 0); }
        u32 r = put(w, op, ty, 0, a, imm, imm ? k : b); u32 res = r;
        if (form == 1) { u32 x = put(w, MUL, T_U64, 0, 0, 1, 0), y = put(w, MUL, T_U64, 0, 1, 1, 0); x = put(w, ADD, T_U64, 0, x, 0, y); res = put(w, ADD, T_U64, 0, x, 0, r); }
        for (u32 i = 0; i < nl; i++) { u32 z = put(w, MUL, T_U64, 0, live[i], 1, 0); res = put(w, ADD, T_U64, 0, res, 0, z); }
        put(w, RET, T_U64, 1, 0, 0, res);
        i64 (*fn)(i64, i64) = (i64 (*)(i64, i64))(back(w, &w->T, 0) + to_x);
        for (int i = 0; i < NP; i++) for (int j = 0; j < (imm ? 1 : NP); j++) {
            i64 A = fit(ty, pick[i]), B = imm ? k : fit(ty, pick[j]); if (op == DIV && !B) continue;
            i64 want = kernel(op, ty, A, B), got = fn(A, imm ? 0 : B); n++;
            if (want != got && wrong++ < 10) printf("wrong: %s %s form %d: %lld, %lld gives %lld, not %lld\n", op_name[op], t_name[ty], form, (long long)A, (long long)B, (long long)got, (long long)want);
        }
    }
    printf("%llu checks, %llu wrong\n", (unsigned long long)n, (unsigned long long)wrong);
    return wrong != 0;
}
int main(int argc, char **argv)
{
    double t0 = now(); const char *file = 0, *keep_to = 0, *code_to = 0, *edit_to = 0, *write_to = 0, *out_to = 0; u32 many = 0; int mode = 0; // 0 run, 1 tape, 2 prove, 3 kept, 4 check
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--lazy")) opt_lazy = 1; else if (!strcmp(argv[i], "--run")) mode = 0; else if (!strcmp(argv[i], "--tape")) mode = 1; else if (!strcmp(argv[i], "--prove")) mode = 2; else if (!strcmp(argv[i], "--c")) mode = 5; else if (!strcmp(argv[i], "--scan")) mode = 6; else if (!strcmp(argv[i], "--edit") && i + 1 < argc) edit_to = argv[++i], opt_edit = 1;
        else if (!strcmp(argv[i], "--check")) mode = 4; else if (!strcmp(argv[i], "--keep") && i + 1 < argc) keep_to = argv[++i]; else if (!strcmp(argv[i], "--kept")) mode = 3; else if (!strcmp(argv[i], "--out") && i + 1 < argc) out_to = argv[++i]; else if (!strcmp(argv[i], "--code") && i + 1 < argc) code_to = argv[++i];
        else if (!strcmp(argv[i], "--no-inline")) opt_inline = 0; else if (!strcmp(argv[i], "--again")) opt_again = 1; else if (!strcmp(argv[i], "--select")) opt_select = 1; else if (!strncmp(argv[i], "--edits=", 8)) many = (u32)atoi(argv[i] + 8), opt_edit = 1; else if (!strcmp(argv[i], "--write") && i + 1 < argc) write_to = argv[++i]; else if (!strcmp(argv[i], "--no-pin")) opt_pin = 0; else if (!strcmp(argv[i], "--no-lift")) opt_lift = 0; else if (!strcmp(argv[i], "--no-fuse")) opt_fuse = 0; else if (!strcmp(argv[i], "--no-lanes")) opt_lanes = 0; else if (!strncmp(argv[i], "--turns=", 8)) opt_turns = atoll(argv[i] + 8); else if (!strncmp(argv[i], "--pad=", 6)) opt_pad = atoi(argv[i] + 6); else if (!strcmp(argv[i], "--patch")) opt_patch = 1, opt_inline = 0; else if (!strcmp(argv[i], "--stats")) opt_stats = 1; else if (!strncmp(argv[i], "--jobs=", 7)) nworkers = atoi(argv[i] + 7); else file = argv[i];
    }
    stack_up();
    if (mode == 3) return run_kept(file);
    for (int c = 0; c < 256; c++) cls[c] = (u8)((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ? 1 : c >= '0' && c <= '9' ? 2 : 0);
    static const char *const words[] = {"if", "else", "for", "return", "and", "or", "true", "false"}; for (int i = 0; i < 8; i++) kw[i] = hash_of(words[i]);
    for (int i = T_BOOL; i < T_LIT; i++) type_hash[i] = hash_of(t_name[i]); type_hash[10] = hash_of("int");
    if (out_to && (opt_lazy || mode || keep_to || edit_to || many || code_to)) die("--out does not go with another way of using the program");
    if (nworkers < 1 || nworkers > 64) nworkers = 1;
    keep_marks = many > 0;
    for (int i = 0; i < nworkers; i++) workers[i] = calloc(1, sizeof(Worker));
    if (mode == 2) { map_code(); host_calls(); return prove(); }
    text = read_text(file, &text_len); file_name = file;
    if (mode == 6) { // how fast the text is read, alone
        double best = 1e9; u32 k = 0; for (int i = 0; i < 9; i++) { double a = now(); k = 0; for (seek(workers[0], 0); workers[0]->tk != K_END; k++) next(workers[0]); a = now() - a; if (a < best) best = a; }
        printf("%u tokens, %u bytes, %.2f ms, %.2f ns a byte\n", k, text_len, best, best * 1e6 / text_len); return 0; }
    map_code(); host_calls();
    double t1 = now(); skim(); double t2 = now(); constants(workers[0]); double t3 = now();
    u32 id = lookup(hash_of("main")); if (!id || id & VAR) die("no `main`"); u32 m = id - 1;
    if (mode == 1) { for (u32 i = 0; i < nall; i++) { Worker *w = workers[0]; if (i == nfns || (i < nfns && fns[i].ntypes)) continue; if (setjmp(w->bail)) { printf("line %d: %s\n", line_of(w->msg_pos), w->msg); continue; } FORWARD(w, i); printf("%.*s\n", (int)fns[i].name.len, text + fns[i].name.pos); show(&w->T); } return 0; }
    if (mode == 5) return to_c(m);
    u8 *entry; double t4, t5; if (out_to) { opt_deliver = 1; pieces = calloc(nfns + 1ull + MADE_MAX, sizeof *pieces); }
    if (opt_lazy || mode == 4) { only_read = 1; round_(); if (report()) return 1; t4 = now(); if (mode == 4) { if (opt_stats) fprintf(stderr, "read %.2f  faces %.2f  bodies %.2f  all %.2f ms\n", t1 - t0, t2 - t1, t4 - t3, t4 - t0); return 0; } make(workers[0], m); for (u32 h = 0; h < workers[0]->nholes; h++) sites_add(workers[0]->holes[h].at, workers[0]->holes[h].fn); entry = fns[m].entry; t5 = now(); }
    else { workers[0]->no_tail = 0; round_(); if (report()) return 1; if (out_to) { deliver(out_to, m); return 0; } t4 = now(); finish(); entry = fns[m].entry; t5 = now(); }
#ifdef PHASES
    if (opt_stats) say_phases();
#endif
    if (opt_stats) {
        u32 b = 0, n = 0, again = 0, holes = 0, fit = 0; for (int i = 0; i < nworkers; i++) for (u32 k = 0; k < workers[i]->nholes; k++) fit += fns[workers[i]->holes[k].fn].fits != 0;
        for (int i = 0; i < nworkers; i++) b += workers[i]->bodies, n += workers[i]->nodes, again += workers[i]->again, holes += workers[i]->nholes;
        fprintf(stderr, "read %.2f  faces %.2f  constants %.2f  bodies %.2f  holes %.2f  all %.2f ms; %u bodies, %.1f lines of tape each, %u written twice, %u holes (%u of them for a function that fits), %lld bytes of code\n", t1 - t0, t2 - t1, t3 - t2, t4 - t3, t5 - t4, t5 - t0, b, b ? (double)n / b : 0, again, holes, fit, (long long)(CODE_MAX - code_lo));
    }
    if (code_to) { int o = open(code_to, O_CREAT | O_TRUNC | O_WRONLY, 0644); for (u32 i = 0; i < nall; i++) if (fns[i].entry) printf("%06llx %.*s\n", (unsigned long long)((u8 *)fns[i].entry - code_w - code_lo), (int)fns[i].name.len, text + fns[i].name.pos); u64 at = code_lo; if (write(o, code_w + at, CODE_MAX - at) < 0) return 1; close(o); return 0; }
    if (edit_to) { edit(edit_to); entry = fns[m].entry; t5 = now(); }
    if (many) { edits(many, m, write_to); entry = fns[m].entry; t5 = now(); }
    if (keep_to) { keep(keep_to, entry); return 0; }
    int r = run(entry + to_x); if (opt_stats) { fprintf(stderr, "the program %.2f ms", now() - t5); if (opt_lazy) fprintf(stderr, "; %u made when called", lazy_made); fputc('\n', stderr); }
    return r;
}
