// stages.c: the same compiler, cut the usual way. A front end (tree, names and types, lowering), a middle end (one pass for each optimization) and
// a back end (what is alive, intervals, a linear scan, code). It includes shuttle.c and shares with it everything that is not the cut: the scanner, the table
// of operations, the line of 16 bytes, the encoder, the constants, the workers, the end and the runtime. So what differs between the two is the cut.
// The passes do what the shuttle does and no more, and each one is written the cheapest way I know.
//   gcc -O2 -std=gnu2x -pthread stages.c -o stages          it takes every option of shuttle.c
//   gcc -O2 -std=gnu2x -pthread -DPHASES stages.c -o phases  where the time goes, with --stats
#define STAGED
#include "shuttle.c"

// ---- the memory of the stages: used again for every body, like the one of the two sweeps
typedef struct { u8 k, op, ty, of; u32 pos, a, b, c, next; union { i64 v; u64 h; }; } Ast; // 32 bytes; of: the type compared, or whether a name may change
typedef struct { u32 lo, hi, n, s[2]; } Block;
typedef struct Stage {
    Ast *t; u32 n, cap; Val *sym; u32 nsym, symcap; // the tree; what each name became
    Node *tmp; u32 *to; u32 tcap;                   // to: the line that has the answer of this one
    struct { u32 gen, line; } *seen; u32 seen_mask, gen; // the lines of this block, by what they compute
    u32 vals_cap; u32 *uses, *start, *stop, *weight, *gid, *first, *link; int *at; // of each value: a line, or a variable after the lines
    Block *bl; u32 nbl, blcap; u32 *at_block, block_of[16384];
    u64 *bits; u32 bitcap, ngid, *gids; int one; // one: every name lives in a single block
    u32 used, frame; Loop loop;
    u64 tick[16], at_tick; u32 lines0, lines1; u64 trees;
} Stage;
enum { S_PARSE, S_CHECK, S_LOWER, S_INLINE, S_FOLD, S_SHARE, S_RANGES, S_DEAD, S_LIFT, S_BLOCKS, S_LIVE, S_SPANS, S_SCAN, S_CODE, S_N };
static const char *const s_name[] = {"parse", "check", "lower", "inline", "fold", "share", "ranges", "dead", "lift", "blocks", "live", "spans", "scan", "code"};
#ifdef PHASES
static _Atomic u64 all_ticks[S_N]; static _Atomic u64 all_l0, all_l1, all_ast, all_n;
#define TICK(s, k) do { u64 x = __builtin_ia32_rdtsc(); atomic_fetch_add_explicit(&all_ticks[k], x - (s)->at_tick, memory_order_relaxed); (s)->at_tick = __builtin_ia32_rdtsc(); } while (0)
#define TICK0(s) ((s)->at_tick = __builtin_ia32_rdtsc())
static void say_phases(void)
{
    u64 all = 0; for (int i = 0; i < S_N; i++) all += all_ticks[i];
    fprintf(stderr, "%llu bodies, %.1f nodes of tree, %.1f lines lowered, %.1f after the middle\n", (unsigned long long)all_n, (double)all_ast / (double)all_n, (double)all_l0 / (double)all_n, (double)all_l1 / (double)all_n);
    for (int i = 0; i < S_N; i++) fprintf(stderr, "  %-8s %5.1f%%  %8.0f ticks a body\n", s_name[i], 100. * (double)all_ticks[i] / (double)all, (double)all_ticks[i] / (double)all_n);
}
static void code_done(Worker *w) { if (w->fixed || w->st) TICK(w->st, S_CODE); }
#else
#define TICK(s, k) (void)0
#define TICK0(s) (void)0
#endif

// ================================================================ the front end
// ---- one: the tree
enum { A_NUM, A_NAME, A_INDEX, A_CALL, A_NEG, A_NOT, A_BIN, A_AND, A_OR, A_TYPE, A_STR, A_BLOCK, A_RETURN, A_IF, A_RANGE, A_WHILE, A_ARRAY, A_VAR, A_BIND, A_SET, A_PUT, A_DO,
       A_VALUE, A_LOAD, A_FRAME, A_DATA, A_SAY }; // the last five are names after the check: a value, a module variable, an array of the frame or of the module, the print
#define N(i) (s->t[i])
static u32 node(Stage *s, int k, u32 pos)
{
    if (s->n == s->cap) s->t = realloc(s->t, (s->cap = s->cap ? s->cap * 2 : 1024) * sizeof *s->t);
    s->t[s->n] = (Ast){.k = (u8)k, .pos = pos}; return s->n++;
}
static u32 p_expr(Worker *w, int prec);
static u32 p_primary(Worker *w)
{
    Stage *s = w->st; u32 pos = w->pos, n;
    switch (w->tk) {
    case K_NUM: n = node(s, A_NUM, pos); N(n).ty = T_LIT; N(n).v = w->num; next(w); return n;
    case K_TRUE: case K_FALSE: n = node(s, A_NUM, pos); N(n).ty = T_BOOL; N(n).v = w->tk == K_TRUE; next(w); return n;
    case K_STR: n = node(s, A_STR, pos); N(n).a = w->len; next(w); return n;
    case '(': next(w); w->paren++; n = p_expr(w, 0); w->paren--; expect(w, ')', "`)`"); return n;
    case '-': case '!': { int k = w->tk == '-' ? A_NEG : A_NOT; next(w); u32 a = p_primary(w); n = node(s, k, pos); N(n).a = a; return n; }
    case K_NAME: {
        int ty = type_word(w); u64 h = w->h; next(w);
        if (ty) {
            if (w->tk == '.') { next(w); if (w->len != 4 || memcmp(text + w->pos, "size", 4)) fail(w, w->pos, "expected `size`"); next(w); n = node(s, A_NUM, pos); N(n).ty = T_U64; N(n).v = t_bits[ty] / 8; return n; }
            if (w->paren && (w->tk == ',' || w->tk == ')')) { n = node(s, A_TYPE, pos); N(n).ty = (u8)ty; N(n).h = h; return n; } // or a name that is spelled like a type
        }
        if (w->nl && !w->paren) { n = node(s, A_NAME, pos); N(n).h = h; return n; }
        if (w->tk == '[') { next(w); w->paren++; u32 a = p_expr(w, 0); w->paren--; expect(w, ']', "`]`"); n = node(s, A_INDEX, pos); N(n).h = h; N(n).a = a; return n; }
        if (w->tk == '(') {
            if (w->into) longjmp(w->bail, 1); // only who calls nobody is offered, and it is seen here as early as in the shuttle
            next(w); w->paren++; u32 first = 0, last = 0;
            while (w->tk != ')') { u32 a = p_expr(w, 0); if (last) N(last).next = a; else first = a; last = a; if (!accept(w, ',')) break; }
            w->paren--; expect(w, ')', "`)`"); n = node(s, A_CALL, pos); N(n).h = h; N(n).a = first; return n;
        }
        n = node(s, A_NAME, pos); N(n).h = h; return n;
    }
    }
    fail(w, pos, "expected a value"); return 0;
}
static u32 p_expr(Worker *w, int prec)
{
    Stage *s = w->st; u32 a = p_primary(w);
    for (;;) {
        if (w->nl && !w->paren) return a;
        u32 pos = w->pos; int p, k = A_BIN, op = 0;
        if (w->tk == K_AND) k = A_AND, p = 1; else if (w->tk == K_OR) k = A_OR, p = 0; else if ((op = bin(w->tk, &p)) < 0) return a;
        if (k == A_AND ? prec >= 2 : k == A_OR ? prec >= 1 : p <= prec) return a;
        next(w); u32 b = p_expr(w, k == A_AND ? 2 : k == A_OR ? 1 : p), n = node(s, k, pos); N(n).op = (u8)op; N(n).a = a; N(n).b = b; a = n;
    }
}
static u32 p_block(Worker *w);
static u32 p_statement(Worker *w, u32 *more);
static u32 p_branch(Worker *w) { if (w->tk == '{') return p_block(w); Stage *s = w->st; u32 b = node(s, A_BLOCK, w->pos), more, a = p_statement(w, &more); N(b).a = a; return b; }
static u32 p_block(Worker *w)
{
    Stage *s = w->st; u32 b = node(s, A_BLOCK, w->pos), last = 0; int paren = w->paren; w->paren = 0; expect(w, '{', "`{`");
    while (w->tk != '}') {
        if (w->tk == K_END) fail(w, w->pos, "expected `}`"); if (accept(w, ';')) continue;
        u32 end, a = p_statement(w, &end); if (last) N(last).next = a; else N(b).a = a; last = end;
    }
    next(w); w->paren = paren; return b;
}
static u32 p_statement(Worker *w, u32 *end) // end: the last of the lines it became
{
    Stage *s = w->st; u32 pos = w->pos, n; int ty;
    switch (w->tk) {
    case '{': return *end = p_block(w);
    case K_RETURN: { next(w); int none = w->tk == '}' || (w->nl && !fns[w->fn].ret); u32 a = none ? 0 : p_expr(w, 0); n = node(s, A_RETURN, pos); N(n).a = a; N(n).b = !none; return *end = n; }
    case K_IF: { next(w); u32 c = p_expr(w, 0), a = p_branch(w), b = 0; if (w->tk == K_ELSE) next(w), b = p_branch(w); n = node(s, A_IF, pos); N(n).a = c; N(n).b = a; N(n).c = b; return *end = n; }
    case K_FOR: {
        next(w); u32 at = w->pos, first = w->tk; u64 h = w->h; next(w);
        if (first == K_NAME && w->tk == ':') { next(w); u32 lo = p_expr(w, 0); expect(w, K_RANGE, "`..`"); u32 hi = p_expr(w, 0), body = p_block(w); n = node(s, A_RANGE, at); N(n).h = h; N(n).a = lo; N(n).b = hi; N(n).c = body; return *end = n; }
        seek(w, at); u32 c = p_expr(w, 0), body = p_block(w); n = node(s, A_WHILE, at); N(n).a = c; N(n).c = body; return *end = n;
    }
    case '[': {
        next(w); u32 count = (u32)w->num; expect(w, K_NUM, "a number"); expect(w, ']', "`]`"); if (!(ty = type_word(w))) fail(w, w->pos, "expected a type"); next(w); if (w->tk != K_NAME || !count || count > 1 << 21) fail(w, w->pos, "expected a name, and a length that fits the stack");
        n = node(s, A_ARRAY, w->pos); N(n).h = w->h; N(n).a = count; N(n).ty = (u8)ty; next(w); return *end = n;
    }
    }
    if ((ty = type_word(w))) {
        u32 first = 0, last = 0;
        do { next(w); if (w->tk != K_NAME) fail(w, w->pos, "expected a name"); u64 h = w->h; u32 at = w->pos; next(w); u32 a = 0; int has = accept(w, '='); if (has) a = p_expr(w, 0);
            n = node(s, A_VAR, at); N(n).h = h; N(n).ty = (u8)ty; N(n).a = a; N(n).b = (u32)has; if (last) N(last).next = n; else first = n; last = n; } while (w->tk == ',');
        *end = last; return first;
    }
    if (w->tk != K_NAME) fail(w, pos, "expected a statement");
    const char *p = w->p; u64 h = w->h; u32 len = w->len; next(w);
    if (w->tk == K_DEF || w->tk == ':') { int t = 0; if (w->tk == ':') { next(w); if (!(t = type_word(w))) fail(w, w->pos, "expected a type"); next(w); expect(w, '=', "`=`"); } else next(w); u32 a = p_expr(w, 0); n = node(s, A_BIND, pos); N(n).h = h; N(n).ty = (u8)t; N(n).a = a; return *end = n; }
    if (w->tk == '=') { next(w); u32 b = p_expr(w, 0); n = node(s, A_SET, pos); N(n).h = h; N(n).b = b; return *end = n; }
    w->p = p; w->tk = K_NAME; w->h = h; w->pos = pos; w->len = len; u32 a = p_expr(w, 0);
    if (w->tk == '=' && N(a).k == A_INDEX) { next(w); u32 b = p_expr(w, 0); n = node(s, A_PUT, pos); N(n).h = h; N(n).a = N(a).a; N(n).b = b; return *end = n; }
    n = node(s, A_DO, pos); N(n).a = a; return *end = n;
}

// ---- two: names and types, written on the tree
static int c_expr(Worker *w, u32 n);
static Val c_lit(Stage *s, u32 n) { Val v = num(T_LIT, N(n).v); v.a = N(n).of; return v; } // a number as it was written; of: it is below zero
static void c_typed(Worker *w, u32 n, int ty, u32 pos) // it is of this type, or a number that fits
{
    Stage *s = w->st; int t = c_expr(w, n);
    if (t == T_LIT && is_num(ty)) { typed(w, c_lit(s, n), ty, pos); N(n).ty = (u8)ty; return; }
    if (t != ty) fail(w, pos, "expected %s, got %s", t_name[ty], t_name[t]);
}
static u32 new_sym(Stage *s) { if (s->nsym == s->symcap) s->sym = realloc(s->sym, (s->symcap = s->symcap ? s->symcap * 2 : 1024) * sizeof *s->sym); s->sym[s->nsym] = (Val){0}; return s->nsym++; }
static int c_index(Worker *w, u32 n, Local *l, u32 id) // which array, and its index
{
    Stage *s = w->st; u32 count; int ty;
    if (l) { if (l->v.k != 4) fail(w, N(n).pos, "this is not an array"); N(n).of = A_FRAME; N(n).c = (u32)l->v.v; count = l->v.a; ty = l->ty; }
    else { Global *g = id & VAR ? &globals[(id ^ VAR) - 1] : 0; if (!g || !g->count) fail(w, N(n).pos, "this is not an array"); N(n).of = A_DATA; N(n).c = g->at; count = g->count; ty = g->ty; }
    int t = c_expr(w, N(n).a); if (t == T_LIT) N(N(n).a).ty = (u8)(t = T_U64); if (!is_num(t) || is_signed(t)) fail(w, N(N(n).a).pos, "an index is an unsigned number");
    N(n).ty = (u8)ty; N(n).v = count; return ty;
}
static int c_expr(Worker *w, u32 n)
{
    Stage *s = w->st; Ast *d = &N(n);
    switch (d->k) {
    case A_NUM: return d->ty;
    case A_NAME: case A_TYPE: {
        Local *l = local_of(w, d->h); if (l) { d->k = A_VALUE; d->c = (u32)l->v.v; return d->ty = l->ty; }
        u32 id = lookup(d->h); if (!id) fail(w, d->pos, "unknown name"); if (!(id & VAR)) fail(w, d->pos, "a function needs its arguments");
        Global *g = &globals[(id ^ VAR) - 1]; if (g->konst) { d->k = A_NUM; d->v = g->k; return d->ty = g->ty; }
        d->k = A_LOAD; d->c = g->at; return d->ty = g->ty;
    }
    case A_INDEX: { Local *l = local_of(w, d->h); return c_index(w, n, l, l ? 0 : lookup(d->h)); }
    case A_CALL: {
        u32 f = lookup(d->h); if (!f || f & VAR) fail(w, d->pos, "this is not a function");
        if (d->h == print_hash) { for (u32 a = d->a; a; a = N(a).next) if (N(a).k != A_STR) { int t = c_expr(w, a); if (t == T_NIL) fail(w, N(a).pos, "nothing to print"); if (t == T_LIT) N(a).ty = !N(a).of && N(a).v < 0 ? T_U64 : T_I64; } N(n).k = A_SAY; return N(n).ty = T_NIL; }
        Fn *g = &fns[--f]; u32 a = d->a; if (g->ntypes) { u8 types[4] = {0}; for (int i = 0; i < g->ntypes; i++, a = N(a).next) { if (!a || N(a).k != A_TYPE) fail(w, d->pos, "expected a type"); types[i] = N(a).ty; } g = &fns[f = made_with(w, f, types)]; }
        int k = 0; N(n).b = a; for (; a; a = N(a).next, k++) { if (k == g->np) fail(w, N(n).pos, "too many arguments"); c_typed(w, a, g->pty[k], N(a).pos); } if (k != g->np) fail(w, N(n).pos, "expected %d arguments, got %d", g->np, k);
        N(n).c = f; return N(n).ty = g->ret;
    }
    case A_NEG: { int t = c_expr(w, d->a); if (!is_num(t)) fail(w, N(n).pos, "`-` wants a number"); d = &N(n); if (N(d->a).k == A_NUM) { i64 v = N(d->a).v; d->k = A_NUM; d->of = 0; if (t == T_LIT) { Val x = op2(w, SUB, T_LIT, num(T_LIT, 0), c_lit(s, d->a)); d->v = x.v; d->of = (u8)x.a; } else d->v = fit(t, -v); } return d->ty = (u8)t; }
    case A_NOT: if (c_expr(w, d->a) != T_BOOL) fail(w, N(n).pos, "`!` wants a bool"); return N(n).ty = T_BOOL;
    case A_AND: case A_OR: { u32 a = d->a, b = d->b; if (c_expr(w, a) != T_BOOL || c_expr(w, b) != T_BOOL) fail(w, N(n).pos, "expected bool"); return N(n).ty = T_BOOL; }
    case A_BIN: {
        u32 a = d->a, b = d->b; int op = d->op, ta = c_expr(w, a), tb = c_expr(w, b); d = &N(n);
        if (ta == T_LIT && tb == T_LIT) { if (op == DIV && !N(b).v) fail(w, d->pos, "division by zero"); w->pos = d->pos; Val x = op2(w, op, T_LIT, c_lit(s, a), c_lit(s, b)); d->k = A_NUM; d->v = x.v; d->of = (u8)x.a; return d->ty = op >= EQ ? T_BOOL : T_LIT; }
        for (int side = 0; side < 2; side++) { u32 x = side ? b : a; int t = side ? ta : tb; if (N(x).ty == T_LIT) { if (!is_num(t)) fail(w, d->pos, "%lld does not fit in %s", (long long)N(x).v, t_name[t]); typed(w, c_lit(s, x), t, d->pos); N(x).ty = (u8)t; if (side) tb = t; else ta = t; } }
        if (ta != tb || (!is_num(ta) && op != EQ && op != NE)) fail(w, d->pos, "%s and %s do not go together here", t_name[ta], t_name[tb]);
        d->of = (u8)ta; return d->ty = op >= EQ ? T_BOOL : (u8)ta;
    }
    }
    fail(w, d->pos, "expected a value"); return 0;
}
static void c_bool(Worker *w, u32 n) { Stage *s = w->st; int t = c_expr(w, n); if (t != T_BOOL) fail(w, N(n).pos, "expected bool, got %s", t_name[t]); }
static u32 c_bind(Worker *w, u64 h, u32 pos, int ty, int mut) { u32 id = new_sym(w->st); bind(w, h, pos, ref(ty, id), ty, mut); return id; }
static int c_block(Worker *w, u32 n);
static int c_statement(Worker *w, u32 n) // does what comes after it never run?
{
    Stage *s = w->st; Ast *d = &N(n); u32 pos = d->pos;
    switch (d->k) {
    case A_BLOCK: return c_block(w, n);
    case A_RETURN: { int want = fns[w->fn].ret; if (!d->b) { if (want) fail(w, pos, "this function gives %s", t_name[want]); return 1; } c_typed(w, d->a, want, N(d->a).pos); return 1; }
    case A_IF: { u32 a = d->b, b = d->c; c_bool(w, d->a); int x = c_block(w, a), y = b ? c_block(w, b) : 0; return x && y; }
    case A_RANGE: {
        u32 lo = d->a, hi = d->b, body = d->c; u64 h = d->h; int a = c_expr(w, lo), b = c_expr(w, hi); if (a == T_LIT && b == T_LIT) { int is = N(lo).of || N(hi).of ? T_I64 : T_U64; c_typed(w, lo, is, pos); c_typed(w, hi, is, pos); a = b = is; }
        if (a == T_LIT) c_typed(w, lo, b, pos), a = b; else if (b == T_LIT) c_typed(w, hi, a, pos), b = a; if (a != b || !is_num(a)) fail(w, pos, "a range is of numbers");
        int k = w->nloc; u32 id = c_bind(w, h, pos, a, 0); N(n).ty = (u8)a; N(n).v = id; c_block(w, body); unbind(w, k); return 0;
    }
    case A_WHILE: { u32 body = d->c; c_bool(w, d->a); c_block(w, body); return 0; }
    case A_ARRAY: { u32 bytes = d->a * (t_bits[d->ty] / 8), slot = w->T.arrays; w->T.arrays += (bytes + 7) / 8; bind(w, d->h, pos, (Val){.k = 4, .ty = d->ty, .v = slot, .a = d->a}, d->ty, 1); d->b = slot; d->c = bytes; return 0; }
    case A_VAR: { int ty = d->ty; if (d->b) c_typed(w, d->a, ty, N(d->a).pos); u32 id = c_bind(w, N(n).h, pos, ty, 1); N(n).c = id; return 0; }
    case A_BIND: { int ty = d->ty; if (ty) c_typed(w, d->a, ty, N(d->a).pos); else if ((ty = c_expr(w, d->a)) == T_LIT) c_typed(w, N(n).a, ty = T_I32, pos); if (ty == T_NIL) fail(w, pos, "this gives nothing"); u32 id = c_bind(w, N(n).h, pos, ty, 0); N(n).c = id; N(n).ty = (u8)ty; return 0; }
    case A_SET: {
        Local *l = local_of(w, d->h); if (l) { if (!l->mut || l->v.k == 4) fail(w, pos, "this never changes: its type comes last"); d->of = 0; d->c = (u32)l->v.v; d->ty = l->ty; c_typed(w, d->b, l->ty, N(d->b).pos); return 0; }
        u32 id = lookup(d->h); if (!(id & VAR) || globals[(id ^ VAR) - 1].konst || globals[(id ^ VAR) - 1].count) fail(w, pos, "this is not a variable"); Global *g = &globals[(id ^ VAR) - 1]; d->of = 1; d->c = g->at; d->ty = g->ty; c_typed(w, d->b, g->ty, N(d->b).pos); return 0;
    }
    case A_PUT: { u32 b = d->b; Local *l = local_of(w, d->h); int ty = c_index(w, n, l, l ? 0 : lookup(d->h)); c_typed(w, b, ty, N(b).pos); return 0; }
    case A_DO: if (c_expr(w, d->a) != T_NIL) fail(w, pos, "this value is not used"); return 0;
    }
    return 0;
}
static int c_block(Worker *w, u32 n) { Stage *s = w->st; int k = w->nloc, end = 0; for (u32 a = N(n).a; a; a = N(a).next) end |= c_statement(w, a); unbind(w, k); return end; }

// ---- three: from the tree to the lines, one line for everything written
static u32 line(Worker *w, int op, int ty, int cc, u32 a, int imm, i64 b) { return raw(w, (Node){(u8)op, (u8)ty, (u8)imm, (u8)cc, a, b}); }
static u32 l_ref(Worker *w, Val v) { return v.k == 2 ? (u32)v.v : line(w, KONST, v.ty, 0, 0, 1, v.v); }
static void l_mark(Worker *w, u32 i) { w->T.calls[w->T.ncalls++] = i; }
static u32 l_label(Worker *w) { if (w->T.nlabels >= 16000) fail(w, w->pos, "too many branches"); return w->T.nlabels++; }
static Val l_expr(Worker *w, u32 n);
static u32 l_two(Worker *w, int op, int ty, Val a, Val b) // the line of a sum or of a comparison: a number may only be on the right
{
    if (a.k == 1 && b.k != 1 && (commutes[op] || op >= EQ)) { Val t = a; a = b; b = t; if (op >= EQ) op = flip(op); }
    u32 ra = l_ref(w, a); int imm = b.k == 1 && is32(b.v) && op != DIV; i64 bv = imm ? b.v : l_ref(w, b);
    return line(w, op, ty, 0, ra, imm, bv);
}
static u32 l_base(Worker *w, u32 at, int entry)
{
    for (u32 i = 0; i < w->T.nv; i++) if (w->T.v[i].entry == entry && w->T.v[i].base == (int)at) return i | VAR;
    u32 v = new_var(w, T_U64); w->T.v[v].entry = (u8)entry; w->T.v[v].base = (int)at; return v | VAR;
}
static u32 l_index(Worker *w, u32 n) // a line with the index, checked
{
    Stage *s = w->st; u32 a = N(n).a; Val i = l_expr(w, a);
    if (i.k == 1) { if ((u64)i.v >= (u64)N(n).v) fail(w, N(a).pos, "index %lld of %u", (long long)i.v, (u32)N(n).v); return l_ref(w, i); }
    line(w, BOUND, i.ty, 0, (u32)i.v, 1, N(n).v); line(w, SITE, 0, 0, 0, 1, N(a).pos); return (u32)i.v;
}
static void l_if_not(Worker *w, u32 n, u32 to);
static void l_if(Worker *w, u32 n, u32 to);
static void l_leaf(Worker *w, u32 n, u32 to, int when) // jumps when the condition is `when`
{
    Stage *s = w->st; Ast *d = &N(n); int cc = NE, ty = T_BOOL; Val a, b = num(T_BOOL, 0);
    if (d->k == A_NUM) { if ((d->v != 0) == when) line(w, JMP, 0, 0, to, 1, 0); return; }
    if (d->k == A_BIN && d->op >= EQ) { cc = d->op; ty = d->of; u32 y = d->b; a = l_expr(w, d->a); b = l_expr(w, y); if (a.k == 1 && b.k != 1) { Val t = a; a = b; b = t; cc = flip(cc); } } else a = l_expr(w, n);
    u32 ra = l_ref(w, a); int imm = b.k == 1 && is32(b.v); i64 bv = imm ? b.v : l_ref(w, b); if (when) cc = negate(cc);
    line(w, CMP, ty, cc, ra, imm, bv); line(w, JF, ty, cc, to, 1, 0);
}
static void l_if_not(Worker *w, u32 n, u32 to)
{
    Stage *s = w->st; u32 a = N(n).a, b = N(n).b;
    switch (N(n).k) { case A_AND: l_if_not(w, a, to); l_if_not(w, b, to); return; case A_OR: { u32 yes = l_label(w); l_if(w, a, yes); l_if_not(w, b, to); line(w, LABEL, 0, 0, yes, 0, 0); return; } case A_NOT: l_if(w, a, to); return; }
    l_leaf(w, n, to, 0);
}
static void l_if(Worker *w, u32 n, u32 to)
{
    Stage *s = w->st; u32 a = N(n).a, b = N(n).b;
    switch (N(n).k) { case A_OR: l_if(w, a, to); l_if(w, b, to); return; case A_AND: { u32 no = l_label(w); l_if_not(w, a, no); l_if(w, b, to); line(w, LABEL, 0, 0, no, 0, 0); return; } case A_NOT: l_if_not(w, a, to); return; }
    l_leaf(w, n, to, 1);
}
static void l_set(Worker *w, u32 v, Val x, int first) { int imm = x.k == 1 && is32(x.v); i64 b = imm ? x.v : l_ref(w, x); line(w, SET, w->T.v[v].ty, first, v, imm, b); }
static void l_say(Worker *w, u32 n)
{
    Stage *s = w->st; char b[512]; u32 k = 0; int first = 1;
#define OUT() do { if (k) { l_mark(w, line(w, PRT, 0, 0, text_put(w, b, k), 1, k)); k = 0; } } while (0)
    for (u32 a = N(n).a; a; a = N(a).next, first = 0) {
        if (!first) b[k++] = ' ';
        if (N(a).k == A_STR) { if (N(a).a > 400) fail(w, N(a).pos, "text too long"); if (k + N(a).a > 500) OUT(); memcpy(b + k, text + N(a).pos + 1, N(a).a); k += N(a).a; continue; }
        OUT(); int ty = N(a).ty; u32 r = l_ref(w, l_expr(w, a)); line(w, ARG, ty, 0, r, 1, 0); l_mark(w, line(w, PRT, ty, 1, 0, 1, 0));
    }
    b[k++] = '\n'; OUT();
}
static Val l_expr(Worker *w, u32 n)
{
    Stage *s = w->st; Ast *d = &N(n);
    switch (d->k) {
    case A_NUM: return num(d->ty, d->v);
    case A_VALUE: return s->sym[d->c];
    case A_LOAD: return ref(d->ty, line(w, LDV, d->ty, 0, 0, 1, d->c));
    case A_INDEX: { u32 i = l_index(w, n); return ref(d->ty, line(w, LDX, d->ty, 0, i, 1, l_base(w, d->c, d->of == A_DATA ? 1 : 2))); }
    case A_NEG: return ref(d->ty, l_two(w, SUB, d->ty, num(d->ty, 0), l_expr(w, d->a)));
    case A_NOT: return ref(T_BOOL, l_two(w, EQ, T_BOOL, l_expr(w, d->a), num(T_BOOL, 0)));
    case A_BIN: { Val a = l_expr(w, d->a), b = l_expr(w, d->b); u32 r = l_two(w, d->op, d->of, a, b); if (d->op == DIV) line(w, SITE, 0, 0, 0, 1, d->pos); return ref(d->ty, r); }
    case A_AND: case A_OR: {
        u32 v = new_var(w, T_BOOL), done = l_label(w); line(w, DECL, 0, 0, v, 0, 0); l_set(w, v, l_expr(w, d->a), 0); int cc = d->k == A_AND ? NE : EQ;
        line(w, CMP, T_BOOL, cc, v | VAR, 1, 0); line(w, JF, T_BOOL, cc, done, 1, 0); l_set(w, v, l_expr(w, d->b), 0); line(w, LABEL, 0, 0, done, 0, 0); return ref(T_BOOL, v | VAR);
    }
    case A_CALL: {
        if (w->into) longjmp(w->bail, 1); // only who calls nobody is offered
        Val a[6]; int k = 0; for (u32 x = d->b; x; x = N(x).next) a[k++] = l_expr(w, x);
        for (int i = 0; i < k; i++) if (a[i].k == 1 && !is32(a[i].v)) a[i] = ref(a[i].ty, l_ref(w, a[i]));
        for (int i = 0; i < k; i++) line(w, ARG, a[i].ty, i, a[i].k == 1 ? 0 : (u32)a[i].v, a[i].k == 1, a[i].k == 1 ? a[i].v : 0);
        u32 r = line(w, CALL, d->ty, k, d->c, 1, 0); l_mark(w, r); return ref(d->ty, r);
    }
    case A_SAY: l_say(w, n); return ref(T_NIL, 0);
    }
    fail(w, d->pos, "expected a value"); return (Val){0};
}
static void l_block(Worker *w, u32 n);
static void l_statement(Worker *w, u32 n)
{
    Stage *s = w->st; Ast *d = &N(n);
    switch (d->k) {
    case A_BLOCK: l_block(w, n); return;
    case A_RETURN: { Val v = d->b ? l_expr(w, d->a) : num(0, 0); int imm = v.k == 1 && is32(v.v); i64 b = imm ? v.v : l_ref(w, v); line(w, RET, d->b ? v.ty : 0, (int)d->b, 0, imm, b); return; }
    case A_IF: { u32 no = l_label(w); l_if_not(w, d->a, no); l_block(w, d->b); if (d->c) { u32 out = l_label(w); line(w, JMP, 0, 0, out, 1, 0); line(w, LABEL, 0, 0, no, 0, 0); l_block(w, d->c); no = out; } line(w, LABEL, 0, 0, no, 0, 0); return; }
    case A_RANGE: {
        int ty = d->ty; Val lo = l_expr(w, d->a), hi = l_expr(w, d->b); if (hi.k == 2 && (u32)hi.v & VAR) { u32 c = new_var(w, ty); l_set(w, c, hi, 1); hi = ref(ty, c | VAR); } if (hi.k == 1 && !is32(hi.v)) hi = ref(ty, l_ref(w, hi));
        u32 v = new_var(w, ty), out = l_label(w); l_set(w, v, lo, 1); line(w, CMP, ty, LE, v | VAR, hi.k == 1, hi.v); line(w, JF, ty, LE, out, 1, 0);
        u32 head = line(w, HEAD, 0, 0, 0, 0, 0); line(w, TOP, 0, 0, 0, 0, 0); s->sym[d->v] = ref(ty, v | VAR); l_block(w, d->c); line(w, NEXT, ty, 0, v, hi.k == 1, hi.v); line(w, BACK, 0, 1, head, 0, 0); line(w, LABEL, 0, 0, out, 0, 0); return;
    }
    case A_WHILE: { u32 head = line(w, HEAD, 0, 0, 0, 0, 0), out = l_label(w); l_if_not(w, d->a, out); w->T.t[head].b = line(w, TOP, 0, 0, 0, 0, 0); l_block(w, d->c); line(w, BACK, 0, 0, head, 0, 0); line(w, LABEL, 0, 0, out, 0, 0); return; }
    case A_ARRAY: { u32 r = line(w, ZERO, 0, 0, d->b, 1, d->c); if (d->c > SMALL) l_mark(w, r); return; }
    case A_VAR: { Val x = d->b ? l_expr(w, d->a) : num(d->ty, 0); u32 v = new_var(w, d->ty); l_set(w, v, x, 1); s->sym[d->c] = ref(d->ty, v | VAR); return; }
    case A_BIND: { Val x = l_expr(w, d->a); if (x.k == 2 && (u32)x.v & VAR) { u32 v = new_var(w, d->ty); l_set(w, v, x, 1); x = ref(d->ty, v | VAR); } s->sym[d->c] = x; return; }
    case A_SET: { Val x = l_expr(w, d->b); if (!d->of) { l_set(w, (u32)s->sym[d->c].v ^ VAR, x, 0); return; } int imm = x.k == 1 && is32(x.v); u32 a = imm ? d->c : l_ref(w, x); line(w, STV, d->ty, 0, a, imm, imm ? x.v : d->c); return; }
    case A_PUT: { u32 i = l_index(w, n), v = l_ref(w, l_expr(w, d->b)), base = l_base(w, d->c, d->of == A_DATA ? 1 : 2); line(w, STX, d->ty, 0, i, 0, (i64)((u64)v | (u64)base << 32)); return; }
    case A_DO: l_expr(w, d->a); return;
    }
}
static void l_block(Worker *w, u32 n) { Stage *s = w->st; for (u32 a = N(n).a; a; a = N(a).next) l_statement(w, a); }

// ================================================================ the middle end: each pass walks the whole body. A line that goes away is a NOP until the lines are put together
#define NOP N_OPS
static void sized(Stage *s, u32 n) // for each line
{
    if (n <= s->tcap) return; s->tcap = n * 2; s->tmp = realloc(s->tmp, s->tcap * sizeof *s->tmp); s->to = realloc(s->to, s->tcap * 4); s->at_block = realloc(s->at_block, s->tcap * 4);
    u32 m = 64; while (m < s->tcap * 2) m *= 2; free(s->seen); s->seen = calloc(m, sizeof *s->seen); s->seen_mask = m - 1; s->gen = 0;
}
static void m_inline(Worker *w) // a call to a short function becomes its lines
{
    Tape *T = &w->T; Stage *s = w->st; if (!opt_inline || w->into) return; int any = 0;
    for (u32 k = 0; k < T->ncalls; k++) {
        Node *d = &T->t[T->calls[k]]; if (d->op != CALL) continue; u32 f = d->a; int yes = fns[f].small && f != w->fn && offered(w, f); d->imm = yes ? 2 : 1; any |= yes;
        if (opt_edit) { if (w->nasks == w->acap) w->asks = realloc(w->asks, (w->acap = w->acap ? w->acap * 2 : 1024) * sizeof *w->asks); w->asks[w->nasks++] = (Asked){w->fn, f}; }
    }
    if (!any) return;
    u32 n = T->n; sized(s, n); Node *old = s->tmp; memcpy(old, T->t, n * sizeof *old); T->n = 0; T->ncalls = 0; u32 *at[3], *to = s->to;
    for (u32 i = 0; i < n; i++) {
        Node d = old[i]; u32 c = i; if (d.op == ARG) while (old[c].op == ARG) c++;
        if (old[c].op == CALL && old[c].imm == 2) {
            Tape *g = offered(w, old[c].a); Val map[64], res = num(0, 0); u32 v0 = T->nv, l0 = T->nlabels, out = 0, end = 0; int rets = 0, ty = old[c].ty; T->nlabels += g->nlabels; if (T->nlabels > 16000) fail(w, 0, "too many branches");
            for (u32 k = 0; k < g->n; k++) rets += g->t[k].op == RET; int many = rets > 1 || g->t[g->n - 1].op != RET; for (u32 k = 0; k < g->nv; k++) new_var(w, g->v[k].ty);
            if (many) { end = l_label(w); if (ty) out = new_var(w, ty), line(w, DECL, 0, 0, out, 0, 0); }
#define G(r) ((r) & VAR ? (r) + v0 : (u32)map[r].v)
            for (u32 k = 0; k < g->n; k++) {
                Node q = g->t[k];
                switch (q.op) {
                case PARAM: { Node *a = &old[i + q.a]; map[k] = ref(q.ty, a->imm ? line(w, KONST, q.ty, 0, 0, 1, a->b) : a->a & VAR ? a->a : to[a->a]); continue; }
                case RET: if (ty && many) line(w, SET, ty, 0, out, q.imm, q.imm ? q.b : G((u32)q.b)); else if (ty) res = ref(ty, q.imm ? line(w, KONST, ty, 0, 0, 1, q.b) : G((u32)q.b)); if (many && k + 1 < g->n) line(w, JMP, 0, 0, end, 1, 0); continue;
                case LABEL: case JF: case JMP: q.a += l0; break;
                case SET: case DECL: q.a += v0; if (q.op == SET && !q.imm) q.b = G((u32)q.b); break;
                default: { int r = refs(&(Tape){.t = &q}, 0, at); while (r--) *at[r] = G(*at[r]); }
                }
                map[k] = ref(q.ty, raw(w, q));
            }
            if (many) { line(w, LABEL, 0, 0, end, 0, 0); if (ty) res = ref(ty, out | VAR); }
            to[c] = (u32)res.v; i = c; continue;
        }
        if (d.op == CALL) d.imm = 1;
        int r = refs(&(Tape){.t = &d}, 0, at); while (r--) if (!(*at[r] & VAR)) *at[r] = to[*at[r]];
        if (d.op == BACK) d.a = to[d.a]; to[i] = raw(w, d); if (d.op == TOP) { u32 h = i; int deep = 0; for (; h-- && (deep || old[h].op != HEAD);) deep += old[h].op == BACK ? 1 : old[h].op == HEAD ? -1 : 0; if (old[h].b) T->t[to[h]].b = to[i]; }
    }
}
// Constants, identities, and what is never reached.
static u32 m_fold(Worker *w)
{
    Tape *T = &w->T; Stage *s = w->st; Node *t = T->t; u32 n = T->n, *at[3], open[17], no = 0, *to = s->to, changed = 0; int dead = 0; memset(w->aimed, 0, T->nlabels);
#define KNOWN(r) (!((r) & VAR) && t[r].op == KONST)
#define IMM(d) do { if (!(d)->imm && KNOWN((u32)(d)->b) && is32(t[(u32)(d)->b].b)) (d)->imm = 1, (d)->b = t[(u32)(d)->b].b; } while (0)
    for (u32 i = 0; i < n; i++) {
        Node *d = &t[i]; to[i] = i; int op = d->op; if (op == NOP) continue;
        if (op == LABEL) { if (!w->aimed[d->a]) d->op = NOP; else dead = 0; continue; }
        if (op == HEAD) { if (no == 17) fail(w, 0, "too many loops, one in another"); open[no++] = dead ? ~0u : i; if (dead) d->op = NOP; continue; }
        if (op == TOP) { if (dead) { if (open[no - 1] != ~0u) t[open[no - 1]].op = NOP; open[no - 1] = ~0u; d->op = NOP; } continue; }
        if (op == BACK) { if (open[--no] == ~0u) d->op = NOP; dead = 1; continue; }
        if (dead) { d->op = NOP; continue; }
        for (int k = refs(T, i, at); k--;) if (!(*at[k] & VAR)) *at[k] = to[*at[k]];
        if (op < N_PURE) {
            int ty = d->ty; if (d->op != DIV) IMM(d); int ak = KNOWN(d->a), bk = d->imm || KNOWN((u32)d->b); i64 k = d->imm ? d->b : bk ? t[(u32)d->b].b : 0;
            if (ak && bk && !(op == DIV && !k)) { if (op == DIV && t[i + 1].op == SITE) t[i + 1].op = NOP; *d = (Node){KONST, (u8)(op >= EQ ? T_BOOL : ty), 1, 0, 0, kernel(op, ty, t[d->a].b, k)}; changed++; continue; }
            if (ak && !bk && (commutes[op] || op >= EQ)) { u32 x = d->a; d->a = (u32)d->b; d->b = x; if (op >= EQ) d->op = (u8)(op = flip(op)); bk = 1; k = t[x].b; IMM(d); }
            if (!bk) continue;
            if (op == SUB && d->imm && is32(-k)) d->op = (u8)(op = ADD), d->b = k = -k;
            if (op == ADD && d->imm && t_bits[ty] == 64 && !(d->a & VAR)) { Node *q = &t[d->a]; i64 sum = k + q->b; if (q->op == ADD && q->imm && q->ty == ty && !(q->a & VAR) && is32(sum)) d->a = q->a, d->b = k = sum, changed++; }
            if ((k == 0 && (op == ADD || op == SHL || op == SHR || op == SUB)) || (k == 1 && (op == MUL || op == DIV))) { to[i] = d->a; if (op == DIV && t[i + 1].op == SITE) t[i + 1].op = NOP; d->op = NOP; changed++; continue; }
            if (op == MUL) { int x = log2_of(k); if (!k) { *d = (Node){KONST, (u8)ty, 1, 0, 0, 0}; changed++; } else if (x > 0) d->op = SHL, d->imm = 1, d->b = x; }
            if (op == DIV && !d->cc && k) { int x = log2_of(k); if (t[i + 1].op == SITE) t[i + 1].op = NOP; d->cc = k == -1 ? 1 : 2; if (x > 0 && !is_signed(ty)) d->op = SHR, d->cc = 0, d->imm = 1, d->b = x; else if (x > 0 && is32(k)) d->imm = 1, d->b = k; }
            continue;
        }
        switch (op) {
        case SET: case RET: case NEXT: IMM(d); if (op == RET) dead = 1; if (op == NEXT) { u32 k = i; while (t[k].op != BACK) k++; w->aimed[t[k + 1].a] = 1; } break;
        case ARG: if (d->imm == 0 && KNOWN(d->a) && is32(t[d->a].b)) { u32 k = i; while (t[k].op == ARG) k++; if (t[k].op == CALL) d->imm = 1, d->b = t[d->a].b, d->a = 0; } break;
        case STV: if (!d->imm && KNOWN(d->a) && is32(t[d->a].b)) { u32 where = (u32)d->b; d->imm = 1; d->b = t[d->a].b; d->a = where; } break;
        case BOUND: if (KNOWN(d->a) && (u64)t[d->a].b < (u64)d->b) d->op = t[i + 1].op = NOP; break;
        case LDX: if (KNOWN(d->a) && T->v[(u32)d->b ^ VAR].entry == 1) d->op = LDV, d->imm = 1, d->b = T->v[(u32)d->b ^ VAR].base + t[d->a].b * (t_bits[d->ty] / 8), d->a = 0; break;
        case STX: { u32 v = (u32)d->b, base = (u32)((u64)d->b >> 32); if (KNOWN(d->a) && T->v[base ^ VAR].entry == 1) { u32 where = (u32)T->v[base ^ VAR].base + (u32)t[d->a].b * (t_bits[d->ty] / 8u); d->op = STV; if (KNOWN(v) && is32(t[v].b)) d->imm = 1, d->a = where, d->b = t[v].b; else d->imm = 0, d->a = v, d->b = where; } break; }
        case JMP: w->aimed[d->a] = 1; dead = 1; break;
        case CMP: {
            Node *j = &t[i + 1]; int cc = d->cc; if (KNOWN(d->a) && !d->imm && !KNOWN((u32)d->b)) { u32 x = d->a; d->a = (u32)d->b; d->b = x; d->cc = j->cc = (u8)(cc = flip(cc)); } IMM(d);
            int ak = KNOWN(d->a), bk = d->imm || KNOWN((u32)d->b); i64 av = ak ? t[d->a].b : 0; if (d->a & VAR && i && t[i - 1].op == SET && t[i - 1].imm && t[i - 1].a == (d->a ^ VAR)) ak = 1, av = t[i - 1].b; // set just above
            if (ak && bk) { int yes = kernel(cc, d->ty, av, d->imm ? d->b : t[(u32)d->b].b) != 0; d->op = j->op = NOP; to[i + 1] = i + 1; if (!yes) { *j = (Node){.op = JMP, .imm = 1, .a = j->a}; w->aimed[j->a] = 1; dead = 1; } changed++; i++; }
            break;
        }
        case JF: w->aimed[d->a] = 1; break;
        }
    }
    return changed;
}
static u32 m_share(Worker *w) // the same thing asked twice, and what is still in a register of what was read or written. Gives how many became a number: then there is more to fold
{
    Tape *T = &w->T; Stage *s = w->st; Node *t = T->t; u32 n = T->n, *at[3], *to = s->to, more = 0, nm = 0; struct { u32 at, line; } mem[16]; s->gen++;
    for (u32 i = 0; i < n; i++) {
        Node *d = &t[i]; to[i] = i; int op = d->op; if (op == NOP) continue;
        if (op == LABEL || op == HEAD || op == TOP) { s->gen++; nm = 0; continue; } if (op == CALL || op == STX) nm = 0;
        for (int k = refs(T, i, at); k--;) if (!(*at[k] & VAR)) *at[k] = to[*at[k]];
        if (op == LDV || op == STV) {
            u32 where = op == STV && d->imm ? d->a : (u32)d->b, k = 0; while (k < nm && mem[k].at != where) k++;
            if (op == LDV && k < nm) { Node *q = &t[mem[k].line]; if (q->op == LDV) { to[i] = mem[k].line; d->op = NOP; } else if (q->imm) { *d = (Node){KONST, d->ty, 1, 0, 0, q->b}; more++; } else if (!(q->a & VAR)) { to[i] = q->a; d->op = NOP; more += t[q->a].op == KONST; } else mem[k].line = i; continue; }
            if (k == nm) { if (nm == 16) nm = k = 0; nm++; } mem[k].at = where; mem[k].line = i; continue;
        }
        if (op >= N_PURE || op == DIV || d->a & VAR || (!d->imm && (u32)d->b & VAR)) continue;
        u32 h = (u32)(((u64)d->a * 0x9e3779b1u + (u64)d->b * 0x85ebca77u + (u64)op * 0xc2b2ae3du + d->ty) * 0x9e3779b97f4a7c15ull >> 40) & s->seen_mask;
        for (;; h = (h + 1) & s->seen_mask) { if (s->seen[h].gen != s->gen) { s->seen[h].gen = s->gen; s->seen[h].line = i; break; } Node *q = &t[s->seen[h].line]; if (q->op == op && q->a == d->a && q->b == d->b && q->ty == d->ty && q->imm == d->imm) { to[i] = s->seen[h].line; d->op = NOP; break; } }
    }
    return more;
}
static void m_ranges(Worker *w) // an index that a loop proves
{
    Tape *T = &w->T; u32 any = 0; for (u32 i = 0; i < T->n; i++) if (T->t[i].op == NEXT && T->t[i].imm && !is_signed(T->t[i].ty)) T->v[T->t[i].a].known = 1, T->v[T->t[i].a].max = T->t[i].b, any = 1;
    if (any) for (u32 i = 0; i < T->n; i++) { Node *d = &T->t[i]; if (d->op == BOUND && d->a & VAR && T->v[d->a ^ VAR].known && (u64)T->v[d->a ^ VAR].max < (u64)d->b) d->op = T->t[i + 1].op = NOP; }
}
static void valued(Stage *s, u32 n) { if (n <= s->vals_cap) return; s->vals_cap = n * 2; n = s->vals_cap; s->uses = realloc(s->uses, n * 4); s->start = realloc(s->start, n * 4); s->stop = realloc(s->stop, n * 4); s->weight = realloc(s->weight, n * 4); s->gid = realloc(s->gid, n * 4); s->first = realloc(s->first, n * 4); s->link = realloc(s->link, n * 4); s->gids = realloc(s->gids, n * 4); s->at = realloc(s->at, n * sizeof *s->at); }
static void m_dead(Worker *w) // what nobody reads, and then the lines put together
{
    Tape *T = &w->T; Stage *s = w->st; Node *t = T->t; u32 n = T->n, *at[3], *uses, *to = s->to, k = 0; valued(s, n + T->nv); uses = s->uses; memset(uses, 0, (n + T->nv) * 4);
#define ID(r) ((r) & VAR ? n + ((r) ^ VAR) : (r))
    for (u32 i = 0; i < n; i++) { if (t[i].op == NEXT) uses[n + t[i].a]++; for (int q = refs(T, i, at); q--;) if (*at[q] & VAR) uses[ID(*at[q])]++; }
    for (u32 i = n; i--;) {
        Node *d = &t[i]; int op = d->op; if (op == NOP) continue;
        if ((!uses[i] && ((op < N_PURE && (op != DIV || d->cc)) || op == KONST || op == LDV || op == LDX)) || (op == SET && !uses[n + d->a])) { for (int q = refs(T, i, at); q--;) if (*at[q] & VAR) uses[ID(*at[q])]--; d->op = NOP; continue; }
        for (int q = refs(T, i, at); q--;) if (!(*at[q] & VAR)) uses[*at[q]]++;
    }
    T->ncalls = 0; for (u32 v = 0; v < T->nv; v++) T->v[v].decl = 0;
    for (u32 i = 0; i < n; i++) {
        Node d = t[i]; if (d.op == NOP) continue; to[i] = k; t[k] = d; T->w[k] = 0; w->stamp[k] = 0; Node *e = &t[k];
        for (int q = refs(T, k, at); q--;) if (!(*at[q] & VAR)) *at[q] = to[*at[q]];
        if (d.op == CALL || d.op == PRT || (d.op == ZERO && d.b > SMALL)) T->calls[T->ncalls++] = k;
        if (d.op == DECL || (d.op == SET && d.cc)) T->v[d.a].decl = k; if (d.op == BACK) e->a = to[d.a]; if (d.op == HEAD) s->first[k] = i; if (d.op == TOP) { u32 h = k; int deep = 0; for (; h-- && (deep || t[h].op != HEAD);) deep += t[h].op == BACK ? 1 : t[h].op == HEAD ? -1 : 0; if (t[h].b) t[h].b = k; }
        k++;
    }
    T->n = k;
}
static void m_lift(Worker *w) // what does not change in a loop, inner loops first
{
    Tape *T = &w->T; Stage *s = w->st; Loop *l = &s->loop; if (!opt_lift) return; if (!l->cap) l->keep = malloc((l->cap = 128) * 4); int loops = 0; for (u32 i = 0; i < T->n; i++) loops |= T->t[i].op == BACK && T->t[i].cc; if (!loops) return;
    w->depth = 0; w->lastcall = 0;
    for (u32 e = 0; e < T->n; e++) if (T->t[e].op == BACK && T->t[e].cc) { u32 n = T->n, nc = T->ncalls, h = T->t[e].a; T->n = e; while (T->ncalls && T->calls[T->ncalls - 1] >= e) T->ncalls--; l->head = h; l->n = 0; lift(w, l); T->n = n; T->ncalls = nc; T->t[e].a = l->head; }
}
static void staged(Worker *w, u32 f)
{
    if (!w->st) w->st = calloc(1, sizeof *w->st); Stage *s = w->st; Tape *T = &w->T; Fn *g = &fns[f]; begin(w, f); s->n = 0; s->nsym = 0; node(s, 0, 0); TICK0(s);
    seek(w, g->params); w->made_of = g->ntypes ? g : 0; for (int i = 0; i < g->ntypes; i++) next(w), next(w), next(w), accept(w, ',');
    u64 ph[6]; u32 pp[6]; for (int i = 0; i < g->np; i++) { if (i) expect(w, ',', "`,`"); int ty = type_word(w); if (ty) next(w); ph[i] = w->h; pp[i] = w->pos; next(w); if (!ty) { expect(w, ':', "`:`"); next(w); } }
    seek(w, g->body); u32 body = p_block(w); TICK(s, S_PARSE);
    for (int i = 0; i < g->np; i++) c_bind(w, ph[i], pp[i], g->pty[i], (g->pmut >> i & 1));
    int end = c_block(w, body); if (!end && g->ret) fail(w, w->pos, "`%.*s` ends without giving %s", (int)g->name.len, text + g->name.pos, t_name[g->ret]); TICK(s, S_CHECK);
    for (int i = 0; i < g->np; i++) line(w, PARAM, g->pty[i], 0, (u32)i, 0, 0);
    for (int i = 0; i < g->np; i++) { Val v = ref(g->pty[i], (u32)i); if ((g->pmut >> i & 1)) { u32 x = new_var(w, g->pty[i]); l_set(w, x, v, 1); v = ref(g->pty[i], x | VAR); } s->sym[i] = v; }
    l_block(w, body); if (!end) line(w, RET, 0, 0, 0, 1, 0); TICK(s, S_LOWER);
#ifdef PHASES
    all_l0 += T->n; all_ast += s->n; all_n++;
#endif
    m_inline(w); TICK(s, S_INLINE); sized(s, T->n); m_fold(w); TICK(s, S_FOLD);
    for (int k = 0; k < 4; k++) { u32 more = m_share(w); TICK(s, S_SHARE); if (!more) break; m_fold(w); TICK(s, S_FOLD); } // a number found by one pass is work for the other
    { u32 *at[3]; for (u32 i = 0; i < T->n; i++) for (int k = refs(T, i, at); k--;) if (!(*at[k] & VAR)) *at[k] = s->to[*at[k]]; }
    m_ranges(w); TICK(s, S_RANGES); m_dead(w); TICK(s, S_DEAD); m_lift(w); TICK(s, S_LIFT);
    early_out(T, g->np); w->bodies++; w->nodes += T->n;
#ifdef PHASES
    all_l1 += T->n;
#endif
}

// ================================================================ the back end: where each value lives, chosen before any code is written
static int defines(const Tape *T, u32 i, u32 n) { int op = T->t[i].op; return op == SET || op == NEXT ? (int)(n + T->t[i].a) : op < N_PURE || op == KONST || op == PARAM || op == LDV || op == LDX || op == CALL ? (int)i : -1; }
static int reads(const Tape *T, u32 i, u32 n, u32 r[4]) { u32 *at[3]; int k = refs((Tape *)T, i, at); for (int q = 0; q < k; q++) r[q] = ID(*at[q]); if (T->t[i].op == NEXT) r[k++] = n + T->t[i].a; return k; }
static void b_blocks(Stage *s, const Tape *T)
{
    if (T->n + 2 > s->blcap) s->bl = realloc(s->bl, (s->blcap = T->n * 2 + 64) * sizeof *s->bl); s->nbl = 0; u32 lo = 0, n = T->n; Block *bl = s->bl;
    for (u32 i = 0; i < n; i++) {
        int op = T->t[i].op; if ((op == LABEL || op == HEAD) && i > lo) bl[s->nbl++] = (Block){lo, i, 0, {0, 0}}, lo = i;
        if (op == LABEL) s->block_of[T->t[i].a] = s->nbl; s->at_block[i] = s->nbl;
        if (op == JF || op == JMP || op == RET || op == BACK || op == NEXT) bl[s->nbl++] = (Block){lo, i + 1, 0, {0, 0}}, lo = i + 1;
    }
    if (lo < n) bl[s->nbl++] = (Block){lo, n, 0, {0, 0}};
    for (u32 b = 0; b < s->nbl; b++) {
        const Node *d = &T->t[bl[b].hi - 1]; Block *B = &bl[b];
        if (d->op == JF) B->s[B->n++] = b + 1, B->s[B->n++] = s->block_of[d->a]; else if (d->op == JMP) B->s[B->n++] = s->block_of[d->a]; else if (d->op == BACK) B->s[B->n++] = s->at_block[d->a];
        else if (d->op != RET && b + 1 < s->nbl) { B->s[B->n++] = b + 1; if (d->op == NEXT) { u32 k = bl[b].hi; while (T->t[k].op != BACK) k++; B->s[B->n++] = s->at_block[k + 1]; } }
    }
}
static void b_live(Stage *s, const Tape *T) // what each block needs and leaves, until nothing changes: only for the names more than one block sees
{
    u32 n = T->n, r[4], ng = 0; s->ngid = 0; if (s->nbl < 2) return; memset(s->gid, 0xff, (n + T->nv) * 4);
    for (u32 i = 0; i < n; i++) for (int k = reads(T, i, n, r); k--;) if ((r[k] >= n || s->at_block[r[k]] != s->at_block[i]) && s->gid[r[k]] == ~0u) s->gids[ng] = r[k], s->gid[r[k]] = ng++;
    s->ngid = ng; if (!ng) return; u32 words = (ng + 63) / 64, nb = s->nbl; if (nb * words * 4 > s->bitcap) s->bits = realloc(s->bits, (s->bitcap = nb * words * 8) * 8); memset(s->bits, 0, (size_t)nb * words * 32);
    u64 *gen = s->bits, *kill_ = gen + nb * words, *in = kill_ + nb * words, *out = in + nb * words;
    for (u32 b = 0; b < nb; b++) for (u32 i = s->bl[b].lo; i < s->bl[b].hi; i++) {
        u64 *g = gen + b * words, *k = kill_ + b * words; for (int q = reads(T, i, n, r); q--;) { u32 x = s->gid[r[q]]; if (x != ~0u && !(k[x / 64] >> (x & 63) & 1)) g[x / 64] |= 1ull << (x & 63); }
        int d = defines(T, i, n); u32 x = d < 0 ? ~0u : s->gid[d]; if (x != ~0u) k[x / 64] |= 1ull << (x & 63);
    }
    for (int again = 1; again;) {
        again = 0;
        for (u32 b = nb; b--;) { u64 *o = out + b * words, *v = in + b * words; for (u32 q = 0; q < s->bl[b].n; q++) for (u32 x = 0; x < words; x++) o[x] |= in[s->bl[b].s[q] * words + x]; for (u32 x = 0; x < words; x++) { u64 y = gen[b * words + x] | (o[x] & ~kill_[b * words + x]); again |= y != v[x]; v[x] = y; } }
    }
}
static void b_spans(Stage *s, const Tape *T) // from where to where each value lives, and how much it is read
{
    u32 n = T->n, all = n + T->nv, r[4], *start = s->start, *stop = s->stop, *weight = s->weight, depth = 0; memset(start, 0xff, all * 4); memset(stop, 0, all * 4); memset(weight, 0, all * 4);
    for (u32 i = 0; i < n; i++) {
        depth += T->t[i].op == HEAD; int d = defines(T, i, n); if (d >= 0 && start[d] == ~0u) start[d] = i; if (d >= 0 && stop[d] < i) stop[d] = i;
        for (int k = reads(T, i, n, r); k--;) { if (stop[r[k]] < i) stop[r[k]] = i; if (start[r[k]] == ~0u) start[r[k]] = i; weight[r[k]] += 1u << (3 * (depth > 8 ? 8 : depth)); }
        depth -= T->t[i].op == BACK;
    }
    if (s->ngid) { u32 words = (s->ngid + 63) / 64; u64 *in = s->bits + 2 * s->nbl * words, *out = in + s->nbl * words;
        for (u32 b = 0; b < s->nbl; b++) for (u32 x = 0; x < words; x++) { for (u64 v = in[b * words + x]; v; v &= v - 1) { u32 q = s->gids[x * 64 + (u32)__builtin_ctzll(v)]; if (start[q] > s->bl[b].lo) start[q] = s->bl[b].lo; } for (u64 v = out[b * words + x]; v; v &= v - 1) { u32 q = s->gids[x * 64 + (u32)__builtin_ctzll(v)]; if (stop[q] < s->bl[b].hi) stop[q] = s->bl[b].hi; } } }
    for (u32 v = 0; v < T->nv; v++) if (T->v[v].entry && start[n + v] != ~0u) start[n + v] = 0; // the address of an array is made at the entry
    for (u32 v = 0; v < T->nv; v++) if (!weight[n + v]) start[n + v] = ~0u; // never read: it has no place
    for (u32 i = 0; i < n; i++) if (!weight[i]) start[i] = ~0u;
}
static void b_scan(Stage *s, const Tape *T) // in the order they begin; when there is no register, the one read the least goes to the frame
{
    u32 n = T->n, *start = s->start, *stop = s->stop, *weight = s->weight, who[16], busy = 0, c = 0; int *at = s->at; memset(at, 0xff, (n + T->nv) * sizeof *at); s->used = 0; s->frame = T->arrays;
    if (T->nv) { memset(s->first, 0xff, n * 4); for (u32 v = T->nv; v--;) if (start[n + v] != ~0u) s->link[v] = s->first[start[n + v]], s->first[start[n + v]] = v; }
    for (u32 i = 0; i < n; i++) {
        while (c < T->ncalls && T->calls[c] <= i) c++;
        for (u32 v = T->nv ? s->first[i] : ~0u, own_ = 1; own_ || v != ~0u;) {
            u32 x; if (own_) { own_ = 0; if (start[i] != i) continue; x = i; } else { x = n + v; v = s->link[v]; }
            const Node *d = &T->t[i]; int hint = -1;
            for (u32 b = busy; b; b &= b - 1) { int r = __builtin_ctz(b); if (stop[who[r]] <= i) busy &= ~(1u << r); }
            if (x == i && stop[i] == i + 1 && i + 1 < n && d->op != PARAM) { // made for the line below
                const Node *e = d + 1; if (e->op == RET && !e->imm && e->cc && (u32)e->b == i) { at[i] = RAX; continue; }
                if (e->op == SET && !e->imm && (u32)e->b == i && !e->cc && at[n + e->a] != NONE && at[n + e->a] < SLOT) { at[i] = at[n + e->a]; continue; }
            }
            u32 pool = (c < T->ncalls && T->calls[c] < stop[x] ? SAVED : ANY) & ~busy;
            if (d->op == PARAM) hint = arg_reg[d->a]; else if (x >= n) { if (d->op == SET && !d->imm && d->a == x - n) hint = at[ID((u32)d->b)]; }
            else if (stop[x] < n && T->t[stop[x]].op == ARG) hint = arg_reg[T->t[stop[x]].cc]; else if (d->op < N_PURE) { hint = at[ID(d->a)]; if ((hint < 0 || hint >= SLOT || busy >> hint & 1) && !d->imm && commutes[d->op]) hint = at[ID((u32)d->b)]; }
            int r = -1; if (hint >= 0 && hint < SLOT && pool >> hint & 1) r = hint; else for (int k = 0; k < 13 && pool; k++) if (pool >> order[k] & 1) { r = order[k]; break; }
            if (r < 0) { u32 can = c < T->ncalls && T->calls[c] < stop[x] ? SAVED : ANY, least = weight[x]; for (u32 b = busy & can; b; b &= b - 1) { int q = __builtin_ctz(b); if (weight[who[q]] < least) least = weight[who[q]], r = q; } if (r < 0) { at[x] = SLOT + (int)s->frame++; continue; } at[who[r]] = SLOT + (int)s->frame++; }
            at[x] = r; who[r] = x; busy |= 1u << r; s->used |= 1u << r;
        }
    }
}
static void places(Worker *w, Tape *T, u32 f)
{
    (void)f; if (!w->st) w->st = calloc(1, sizeof *w->st); Stage *s = w->st; sized(s, T->n + 1); valued(s, T->n + T->nv); TICK0(s); b_blocks(s, T); TICK(s, S_BLOCKS); b_live(s, T); TICK(s, S_LIVE); b_spans(s, T); TICK(s, S_SPANS); b_scan(s, T); TICK(s, S_SCAN); w->used = s->used; w->frame = s->frame;
}
static void places_begin(Worker *w, const Tape *T) { Stage *s = w->st; memcpy(w->nl_, s->at, T->n * sizeof *w->nl_); memcpy(w->vl_, s->at + T->n, T->nv * sizeof *w->vl_); w->used = s->used; w->frame = s->frame; w->fixed = 1; }
static void places_wrap(Worker *w, u32 i) { Stage *s = w->st; for (u32 k = 0; k < i; k++) if (w->nl_[k] != NONE && s->stop[k] <= i) w->nl_[k] = NONE; w->freeregs = ANY; for (int r = 0; r < 16; r++) w->owner[r] = ~0u; w->fixed = 0; } // above this line the few values there are find a place as in the shuttle
