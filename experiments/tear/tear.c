// tear.c: prototype of phase-free compilation. Each worker OWNS part of the program; workers only
// talk through one single-producer single-consumer ring per ordered pair ("fio"). Facts climb a
// lattice (join is commutative, associative, idempotent), so any schedule reaches the same least
// fixpoint. Then everything freezes and the "cut" writes bytes in parallel.
//   cc -O2 -std=gnu17 -pthread tear.c -lm -o tear
//   ./tear MODE WORKERS NFUNCS MEANSIZE REPS SEED [JITTER]
// MODE: fio (own wires) | loan (fio + lending big functions; LEND=min size) | lock (shared queue + per-function mutexes) | bsp (rounds with barriers)
//       | steal (shared facts with per-function mutexes, one queue per worker, idle ones steal)
//       | phases (sequential separate passes; WORKERS = rounds)
// Optimizes, at the same time: reachability, constants through calls, dead branches, dead code.
#define _GNU_SOURCE
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>

typedef uint64_t Val; // lattice: 0 = unknown yet, 1<<32|c = the constant c, TOP = varies
#define BOT 0ull
#define TOP (1ull << 33)
#define K(c) ((1ull << 32) | (uint32_t)(c))
#define ISK(v) ((v) >> 32 == 1)
static inline Val join(Val a, Val b) { return a == b ? a : !a ? b : !b ? a : TOP; }

enum { PARAM, CONST, ADD, MUL, XOR, EQ, LOAD, STORE, CALL };
typedef struct { uint8_t op, pad; uint16_t g; uint32_t imm; uint16_t x, y, z, site; } Ins;
typedef struct { uint32_t caller; uint16_t site; } Sub;
typedef struct {
    Ins *code; uint32_t n, ncall;
    Val par[3], ret;
    Val *cret;               // what each call site has heard back
    uint64_t *sent;          // last arguments sent per site, packed
    uint8_t *has;            // site already told its callee
    Sub *subs; uint32_t nsub, csub;
    uint8_t reached, queued, lent;
    pthread_mutex_t mu;      // lock mode only
} Fn;

static uint32_t N; static Fn *F;
static int W, jitter, lend; static uint32_t lend_min = 512;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static uint64_t rng(uint64_t *s) { *s ^= *s << 13; *s ^= *s >> 7; *s ^= *s << 17; return *s * 0x2545F4914F6CDD1Dull; }

// ---------- the program: 70% live tree, 30% "debug" functions behind a flag nobody turns on.
// Debug functions call live ones with the flag ON, so a pass that believes debug is reachable
// can never prove the flag is off: only solving both questions at once can.
static void gen(uint32_t n, uint32_t mean, uint64_t seed)
{
    N = n; F = calloc(n, sizeof *F); uint64_t s = seed * 0x9E3779B97F4A7C15ull + 1;
    uint32_t live = n * 7 / 10;
    for (uint32_t i = 0; i < n; i++) {
        Fn *f = &F[i];
        double u = (rng(&s) >> 11) * 0x1p-53;            // heavy tail (Pareto, a = 1.6)
        double sz = mean * 0.375 / __builtin_pow(1 - u, 1 / 1.6);
        uint32_t m = sz < 14 ? 14 : sz > 20000 ? 20000 : (uint32_t)sz;
        Ins *c = f->code = calloc(m + 8, sizeof *c); uint32_t k = 0;
        for (int p = 0; p < 3; p++) c[k++] = (Ins){ .op = PARAM, .imm = p };
        c[k++] = (Ins){ .op = CONST, .imm = 1 };
        c[k++] = (Ins){ .op = EQ, .x = 0, .y = 3 };      // flag == 1
        uint32_t tree = 0;
        while (k < m) {
            uint32_t r = rng(&s) % 100; uint16_t x = rng(&s) % k, y = rng(&s) % k, z = rng(&s) % k;
            if (r < 10) c[k] = (Ins){ .op = CONST, .imm = rng(&s) % 64 };
            else if (r < 40) c[k] = (Ins){ .op = ADD, .x = x, .y = y };
            else if (r < 50) c[k] = (Ins){ .op = MUL, .x = x, .y = y };
            else if (r < 62) c[k] = (Ins){ .op = XOR, .x = x, .y = y };
            else if (r < 78) c[k] = (Ins){ .op = LOAD, .x = x };
            else if (r < 90) c[k] = (Ins){ .op = STORE, .x = x, .y = y };
            else {
                Ins q = { .op = CALL, .g = 3, .x = 0, .y = y, .z = z, .site = f->ncall++ };
                if (i < live) {
                    uint64_t t = 2ull * i + 1 + tree;
                    if (tree < 2 && t < live) { q.imm = (uint32_t)t; tree++; }
                    else if (r < 95) q.imm = rng(&s) % live;
                    else { q.g = 4; q.imm = live + rng(&s) % (n - live); }       // if flag == 1 { debug() }
                } else { q.x = 3; q.imm = rng(&s) % n; }                          // debug turns the flag on
                c[k] = q;
            }
            k++;
        }
        if (i < live) for (; tree < 2; tree++) {         // the tree always connects
            uint64_t t = 2ull * i + 1 + tree; if (t >= live) break;
            c[k++] = (Ins){ .op = CALL, .g = 3, .x = 0, .y = 1, .z = 2, .imm = (uint32_t)t, .site = f->ncall++ };
        }
        f->n = k;
        f->cret = calloc(f->ncall + 1, 8); f->sent = calloc(f->ncall + 1, 8); f->has = calloc(f->ncall + 1, 1);
        pthread_mutex_init(&f->mu, 0);
    }
}
static void reset(void)
{
    for (uint32_t i = 0; i < N; i++) {
        Fn *f = &F[i]; memset(f->par, 0, sizeof f->par); f->ret = BOT; f->nsub = 0; f->reached = f->queued = 0;
        memset(f->cret, 0, f->ncall * 8); memset(f->sent, 0, f->ncall * 8); memset(f->has, 0, f->ncall);
    }
}

// ---------- messages and wires
typedef struct { uint32_t to, from; uint16_t site; uint8_t kind, st; uint32_t a[3]; uint64_t v; } Msg; // 32 bytes
_Static_assert(sizeof(Msg) == 32, "two messages per cache line");
#define CAP 4096u
typedef struct {
    _Alignas(128) _Atomic uint32_t tail;
    _Alignas(128) _Atomic uint32_t head;
    _Alignas(128) uint32_t t_local, h_cache; Msg *over; uint32_t no, co; // producer side; overflow never blocks
    _Alignas(128) uint32_t h_local, t_cache;                             // consumer side
    _Alignas(128) Msg cell[CAP];
} Ring;
static Ring *rings; // [from * W + to]

typedef struct {
    _Alignas(128) _Atomic uint64_t sent, recv; _Atomic int idle, promised, asleep;
    _Alignas(128) uint32_t *q; uint32_t qh, qt, qcap; Val *v; uint32_t vcap;
    uint64_t evals, msgs, local, rs; double t_conv, t_cut, busy;
    uint8_t *buf; size_t nb, cb; uint32_t *fx; uint32_t nfx, cfx;
    Msg *def; uint32_t ndef, cdef; uint64_t loans, sleeps; Msg *out, *late; uint32_t nout, cout, nlate, clate; int id;
} Worker;
static Worker *ws; static pthread_barrier_t bar; static _Atomic int done;
static int naps = 1; // sleep after spinning for a while; NAP=0 spins forever
static void futex_wake(_Atomic int *a) { syscall(SYS_futex, a, FUTEX_WAKE_PRIVATE, 1, 0, 0, 0); }
static inline void wake(int k) { if (atomic_load(&ws[k].asleep) && atomic_exchange(&ws[k].asleep, 0)) futex_wake(&ws[k].asleep); }
static inline int owner(uint32_t f) { return (int)((uint64_t)(f * 2654435769u) * (uint32_t)W >> 32); }

static void push(Worker *w, uint32_t f)
{
    if (F[f].queued) return;
    F[f].queued = 1;
    w->q[w->qt] = f; if (++w->qt == w->qcap) w->qt = 0;
}
static void sub_add(Fn *f, uint32_t caller, uint16_t site)
{
    if (f->nsub == f->csub) f->subs = realloc(f->subs, (f->csub = f->csub ? f->csub * 2 : 4) * sizeof *f->subs);
    f->subs[f->nsub++] = (Sub){ caller, site };
}
static inline Val unpack(const Msg *m, int i) { int s = m->st >> (2 * i) & 3; return s == 0 ? BOT : s == 1 ? K(m->a[i]) : TOP; }
static inline void packarg(Msg *m, int i, Val v) { int s = v == BOT ? 0 : v == TOP ? 2 : 1; m->st |= (uint8_t)(s << (2 * i)); m->a[i] = (uint32_t)v; }

static void deliver(Worker *w, const Msg *m);
static void ring_send(Worker *w, int to, const Msg *m)
{
    Ring *r = &rings[w->id * W + to];
    if (!r->no && r->t_local - r->h_cache == CAP) r->h_cache = atomic_load_explicit(&r->head, memory_order_acquire);
    if (r->no || r->t_local - r->h_cache == CAP) {
        if (r->no == r->co) r->over = realloc(r->over, (r->co = r->co ? r->co * 2 : 256) * sizeof *m);
        r->over[r->no++] = *m; return;
    }
    r->cell[r->t_local++ & (CAP - 1)] = *m;
}
static void flush(Worker *w)
{
    for (int to = 0; to < W; to++) {
        Ring *r = &rings[w->id * W + to];
        if (r->no) {
            r->h_cache = atomic_load_explicit(&r->head, memory_order_acquire); uint32_t i = 0;
            while (i < r->no && r->t_local - r->h_cache < CAP) r->cell[r->t_local++ & (CAP - 1)] = r->over[i++];
            memmove(r->over, r->over + i, (r->no - i) * sizeof *r->over); r->no -= i;
        }
        if (atomic_load_explicit(&r->tail, memory_order_relaxed) != r->t_local)
        { atomic_store_explicit(&r->tail, r->t_local, naps ? memory_order_seq_cst : memory_order_release); if (naps) wake(to); }
    }
}
static int drain(Worker *w)
{
    int got = 0;
    for (int from = 0; from < W; from++) {
        Ring *r = &rings[from * W + w->id];
        r->t_cache = atomic_load_explicit(&r->tail, memory_order_acquire);
        uint32_t k = r->t_cache - r->h_local; if (!k) continue;
        while (r->h_local != r->t_cache) deliver(w, &r->cell[r->h_local++ & (CAP - 1)]);
        atomic_store_explicit(&r->head, r->h_local, memory_order_release);
        atomic_fetch_add(&w->recv, k); got += (int)k;
    }
    return got;
}

static enum { M_FIO, M_LOCK, M_BSP } mode; static int steal; // steal: M_LOCK's shared facts, a queue per worker
typedef struct { _Alignas(128) _Atomic uint32_t head; _Alignas(128) _Atomic uint32_t tail; _Atomic uint32_t *q; } Deq; // FIFO: owner and thieves take the oldest
static Deq *dq; static uint32_t dmask; static _Atomic int nidle; static _Atomic uint64_t nsteals;
static void dpush(int k, uint32_t f)
{
    Deq *d = &dq[k]; uint32_t t = atomic_load_explicit(&d->tail, memory_order_relaxed);
    atomic_store_explicit(&d->q[t & dmask], f, memory_order_relaxed); atomic_store_explicit(&d->tail, t + 1, memory_order_release);
}
static int dtake(int k, uint32_t *f)
{
    Deq *d = &dq[k]; uint32_t h = atomic_load_explicit(&d->head, memory_order_acquire);
    while (h != atomic_load_explicit(&d->tail, memory_order_acquire))
    {
        *f = atomic_load_explicit(&d->q[h & dmask], memory_order_relaxed);
        if (atomic_compare_exchange_weak_explicit(&d->head, &h, h + 1, memory_order_acq_rel, memory_order_acquire)) return 1;
    }
    return 0;
}
static pthread_mutex_t gm = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t gc = PTHREAD_COND_INITIALIZER;
static uint32_t *gq, gh, gt; static int gidle, gdone;
static void gpush(uint32_t f)
{
    pthread_mutex_lock(&gm); gq[gt] = f; if (++gt == N + 1) gt = 0; pthread_cond_signal(&gc); pthread_mutex_unlock(&gm);
}
static void send(Worker *w, const Msg *m)
{
    w->msgs++;
    if (mode == M_BSP) {
        if (w->nout == w->cout) w->out = realloc(w->out, (w->cout = w->cout ? w->cout * 2 : 1024) * sizeof *m);
        w->out[w->nout++] = *m; return;
    }
    if (mode == M_LOCK) { deliver(w, m); return; }
    int to = owner(m->to);
    if (to == w->id) { w->local++; deliver(w, m); return; }
    atomic_store_explicit(&w->sent, atomic_load_explicit(&w->sent, memory_order_relaxed) + 1, memory_order_relaxed);
    ring_send(w, to, m);
}
static void eval(Worker *w, uint32_t id);
static void send(Worker *w, const Msg *m);
static void defer(Worker *w, const Msg *m)
{
    if (w->ndef == w->cdef) w->def = realloc(w->def, (w->cdef = w->cdef ? w->cdef * 2 : 256) * sizeof *m);
    w->def[w->ndef++] = *m;
}
static void to_worker(Worker *w, int to, const Msg *m)
{
    atomic_store_explicit(&w->sent, atomic_load_explicit(&w->sent, memory_order_relaxed) + 1, memory_order_relaxed);
    ring_send(w, to, m);
}
static void deliver(Worker *w, const Msg *m)
{
    if (m->kind == 2) { // borrowed: solve it here, then hand it back to its owner
        uint32_t f = m->to; int home = (int)m->from; eval(w, f);
        Msg b = { .to = f, .kind = 3 }; to_worker(w, home, &b); return;
    }
    if (m->kind == 3) { // back home: what arrived meanwhile applies now
        F[m->to].lent = 0; uint32_t n = w->ndef, keep = 0; Msg *d = w->def; w->def = 0; w->ndef = w->cdef = 0;
        for (uint32_t i = 0; i < n; i++) if (d[i].to == m->to) deliver(w, &d[i]); else d[keep++] = d[i];
        for (uint32_t i = 0; i < keep; i++) defer(w, &d[i]);
        free(d); return;
    }
    if (lend && F[m->to].lent) { defer(w, m); return; }
    Fn *f = &F[m->to]; int dirty = 0; Val back = BOT; int answer = 0;
    if (mode == M_LOCK) pthread_mutex_lock(&f->mu);
    if (m->kind == 1) { Val v = join(f->cret[m->site], m->v); if (v != f->cret[m->site]) { f->cret[m->site] = v; dirty = 1; } }
    else {
        if (!f->reached) { f->reached = 1; dirty = 1; }
        for (int i = 0; i < 3; i++) { Val v = join(f->par[i], unpack(m, i)); if (v != f->par[i]) { f->par[i] = v; dirty = 1; } }
        if (m->st & 0x80) { sub_add(f, m->from, m->site); if (f->ret != BOT) { back = f->ret; answer = 1; } }
    }
    int q = 0; if (dirty && mode == M_LOCK && !f->queued) { f->queued = 1; q = 1; }
    if (mode == M_LOCK) pthread_mutex_unlock(&f->mu);
    if (q) { if (steal) dpush(w->id, m->to); else gpush(m->to); }
    if (dirty && mode != M_LOCK) push(w, m->to);
    if (answer) { Msg r = { .to = m->from, .from = m->to, .site = m->site, .kind = 1, .v = back };
        if (mode == M_BSP) { // goes out in the next round: others are reading the outboxes now
            w->msgs++;
            if (w->nlate == w->clate) w->late = realloc(w->late, (w->clate = w->clate ? w->clate * 2 : 1024) * sizeof r);
            w->late[w->nlate++] = r;
        } else send(w, &r); }
}

static inline Val step(const Ins *i, const Val *v)
{
    Val a = v[i->x], b = v[i->y];
    switch (i->op) {
    case ADD: return a == BOT || b == BOT ? BOT : ISK(a) && ISK(b) ? K(a + b) : TOP;
    case XOR: return a == BOT || b == BOT ? BOT : ISK(a) && ISK(b) ? K((uint32_t)a ^ (uint32_t)b) : TOP;
    case EQ:  return a == BOT || b == BOT ? BOT : ISK(a) && ISK(b) ? K((uint32_t)a == (uint32_t)b) : TOP;
    case MUL: return a == BOT || b == BOT ? BOT : a == K(0) || b == K(0) ? K(0) : ISK(a) && ISK(b) ? K((uint32_t)a * (uint32_t)b) : TOP;
    case LOAD: return a == BOT ? BOT : TOP;
    default: return BOT;
    }
}
static void eval(Worker *w, uint32_t id)
{
    Fn *f = &F[id]; w->evals++;
    if (w->vcap < f->n) w->v = realloc(w->v, (w->vcap = f->n * 2) * sizeof *w->v);
    Val *v = w->v, par[3];
    static __thread Val *cr; static __thread uint32_t ccr;
    const Val *cret = f->cret;
    if (mode == M_LOCK) { // snapshot under the lock
        if (ccr < f->ncall) cr = realloc(cr, (ccr = f->ncall * 2) * sizeof *cr);
        pthread_mutex_lock(&f->mu); f->queued = 0; memcpy(par, f->par, sizeof par); memcpy(cr, f->cret, f->ncall * 8);
        pthread_mutex_unlock(&f->mu); cret = cr;
    } else { f->queued = 0; memcpy(par, f->par, sizeof par); }
    for (uint32_t k = 0; k < f->n; k++) {
        const Ins *i = &f->code[k];
        if (i->op == PARAM) v[k] = par[i->imm];
        else if (i->op == CONST) v[k] = K(i->imm);
        else if (i->op == STORE) v[k] = K(0);
        else if (i->op != CALL) v[k] = step(i, v);
        else {
            Val g = v[i->g];
            if (g == BOT) { v[k] = BOT; continue; }
            if (g == K(0)) { v[k] = K(0); continue; }
            Msg m = { .to = i->imm, .from = id, .site = i->site };
            packarg(&m, 0, v[i->x]); packarg(&m, 1, v[i->y]); packarg(&m, 2, v[i->z]);
            uint64_t sig = 1 + ((((uint64_t)m.a[0] * 0x9E3779B97F4A7C15ull ^ m.a[1]) * 0x9E3779B97F4A7C15ull ^ m.a[2]) * 0x9E3779B97F4A7C15ull ^ m.st) * 2;
            int tell = 0;
            if (mode == M_LOCK) pthread_mutex_lock(&f->mu);
            if (!f->has[i->site]) { f->has[i->site] = 1; m.st |= 0x80; tell = 1; }
            if (f->sent[i->site] != sig) { f->sent[i->site] = sig; tell = 1; }
            if (mode == M_LOCK) pthread_mutex_unlock(&f->mu);
            if (tell) send(w, &m);
            v[k] = g == TOP ? join(K(0), cret[i->site]) : cret[i->site];
        }
    }
    Val r = v[f->n - 1]; int changed = 0; uint32_t ns = 0;
    if (mode == M_LOCK) pthread_mutex_lock(&f->mu);
    r = join(f->ret, r);
    if (r != f->ret) { f->ret = r; changed = 1; }
    ns = f->nsub;
    Sub *copy = 0;
    if (changed && mode == M_LOCK && ns) { copy = malloc(ns * sizeof *copy); memcpy(copy, f->subs, ns * sizeof *copy); }
    if (mode == M_LOCK) pthread_mutex_unlock(&f->mu);
    if (changed) for (uint32_t s = 0; s < ns; s++) {
        Sub u = copy ? copy[s] : f->subs[s];
        Msg m = { .to = u.caller, .from = id, .site = u.site, .kind = 1, .v = r }; send(w, &m);
    }
    free(copy);
}

static void seed_main(Worker *w)
{
    Msg m = { .to = 0 }; packarg(&m, 0, K(0)); packarg(&m, 1, TOP); packarg(&m, 2, K(7));
    if (mode == M_BSP) { F[0].reached = 1; for (int i = 0; i < 3; i++) F[0].par[i] = unpack(&m, i); }
    else deliver(w, &m);
}

static void converge_fio(Worker *w)
{
    if (owner(0) == w->id) seed_main(w);
    uint32_t since = 0;
    for (;;) {
        while (w->qh != w->qt) {
            uint32_t at = w->qh;
            if (jitter && rng(&w->rs) % 4 == 0) { // any order must give the same answer
                uint32_t len = (w->qt + w->qcap - w->qh) % w->qcap, j = (w->qh + rng(&w->rs) % len) % w->qcap;
                uint32_t t = w->q[at]; w->q[at] = w->q[j]; w->q[j] = t;
                if (rng(&w->rs) % 64 == 0) sched_yield();
            }
            uint32_t f = w->q[at]; if (++w->qh == w->qcap) w->qh = 0;
            if (lend && F[f].n >= lend_min && w->qh != w->qt) { // others wait: give this one away
                int k; for (k = 0; k < W; k++) if (k != w->id && atomic_load_explicit(&ws[k].idle, memory_order_relaxed) && !ws[k].promised) break;
                if (k < W) {
                    F[f].lent = 1; F[f].queued = 0; w->loans++; atomic_store_explicit(&ws[k].promised, 1, memory_order_relaxed);
                    Msg m = { .to = f, .from = (uint32_t)w->id, .kind = 2 }; to_worker(w, k, &m); flush(w); continue;
                }
            }
            eval(w, f);
            since += 1 + F[f].n / 256;
            if (since >= 16) { since = 0; flush(w); drain(w); }
        }
        flush(w);
        if (drain(w)) continue;
        // quiescence: everyone idle and every message sent was received, read twice
        atomic_store(&w->idle, 1);
        for (int spin = 0;; spin++) {
            if (atomic_load(&done)) return;
            int more = 0;
            for (int k = 0; k < W; k++) { Ring *r = &rings[k * W + w->id]; if (atomic_load(&r->tail) != r->h_local) more = 1; if (rings[w->id * W + k].no) more = 1; }
            if (more) { atomic_store(&w->asleep, 0); atomic_store(&w->idle, 0); atomic_store_explicit(&w->promised, 0, memory_order_relaxed); break; }
            uint64_t a[2][2] = { { 0 } }; int ok = 1; // whoever goes idle last sees everyone idle
            for (int p = 0; p < 2 && ok; p++) for (int k = 0; k < W; k++) {
                ok &= atomic_load(&ws[k].idle); a[p][0] += atomic_load(&ws[k].sent); a[p][1] += atomic_load(&ws[k].recv);
            }
            if (ok && a[0][0] == a[0][1] && a[1][0] == a[1][1] && a[0][0] == a[1][0]) { atomic_store(&done, 1); for (int k = 0; k < W; k++) wake(k); return; }
            if (!naps || spin < 200) { __builtin_ia32_pause(); continue; }
            if (!atomic_load(&w->asleep)) { atomic_store(&w->asleep, 1); continue; } // announce, then look once more
            struct timespec t = { 0, 2000000 }; w->sleeps++; syscall(SYS_futex, &w->asleep, FUTEX_WAIT_PRIVATE, 1, &t, 0, 0);
        }
    }
}
static void converge_lock(Worker *w)
{
    if (w->id == 0) seed_main(w);
    pthread_barrier_wait(&bar);
    pthread_mutex_lock(&gm);
    for (;;) {
        while (gh == gt && !gdone) {
            if (++gidle == W) { gdone = 1; pthread_cond_broadcast(&gc); break; }
            pthread_cond_wait(&gc, &gm); gidle--;
        }
        if (gdone) break;
        uint32_t f = gq[gh]; if (++gh == N + 1) gh = 0;
        pthread_mutex_unlock(&gm); eval(w, f); pthread_mutex_lock(&gm);
    }
    pthread_mutex_unlock(&gm);
}
static void converge_steal(Worker *w)
{
    if (w->id == 0) seed_main(w);
    pthread_barrier_wait(&bar);
    for (;;)
    {
        uint32_t f; int got = dtake(w->id, &f);
        for (int k = 1; k < W && !got; k++) if ((got = dtake((w->id + k) % W, &f))) atomic_fetch_add_explicit(&nsteals, 1, memory_order_relaxed);
        if (got) { eval(w, f); continue; }
        atomic_fetch_add(&nidle, 1); // its own queue is empty, and only it fills it
        for (int spin = 0;; spin++)
        {
            if (atomic_load(&nidle) == W) return;
            int some = 0; for (int k = 0; k < W; k++) some |= atomic_load(&dq[k].head) != atomic_load(&dq[k].tail);
            if (some) { atomic_fetch_sub(&nidle, 1); break; }
            if (spin < 200) __builtin_ia32_pause(); else sched_yield();
        }
    }
}
static uint32_t *cur; static uint32_t ncur, pend; static _Atomic uint32_t next; static int rounds;
static void converge_bsp(Worker *w)
{
    if (w->id == 0) { seed_main(w); cur[0] = 0; ncur = 1; pend = 0; rounds = 0; atomic_store(&next, 0); }
    pthread_barrier_wait(&bar);
    while (ncur || pend) {
        for (;;) { uint32_t i = atomic_fetch_add(&next, 8); if (i >= ncur) break; for (uint32_t k = i; k < i + 8 && k < ncur; k++) eval(w, cur[k]); }
        pthread_barrier_wait(&bar);
        w->qh = w->qt = 0; // each worker applies what is addressed to functions it owns
        for (int k = 0; k < W; k++) for (uint32_t i = 0; i < ws[k].nout; i++) if (owner(ws[k].out[i].to) == w->id) {
            Msg m = ws[k].out[i];
            deliver(w, &m);
        }
        pthread_barrier_wait(&bar);
        if (w->id == 0) {
            ncur = 0; for (int k = 0; k < W; k++) { for (uint32_t i = ws[k].qh; i < ws[k].qt; i++) cur[ncur++] = ws[k].q[i]; ws[k].nout = 0; }
            pend = 0; for (int k = 0; k < W; k++) { Worker *o = &ws[k]; Msg *t = o->out; uint32_t c = o->cout; o->out = o->late; o->cout = o->clate; o->nout = o->nlate; o->late = t; o->clate = c; o->nlate = 0; pend += o->nout; }
            atomic_store(&next, 0); rounds++;
        }
        pthread_barrier_wait(&bar);
    }
}

// ---------- the cut: facts are frozen, so any worker may read all of them; bytes are placed by prefix sums
static uint32_t *fsize, *faddr; static uint8_t *image; static uint32_t image_n;
typedef struct { uint8_t *p; uint32_t n; uint32_t *fx; uint32_t nfx; } Frag; static Frag *frag; static _Atomic uint32_t cut_next;
static inline void put(Worker *w, const void *p, size_t n) { memcpy(w->buf + w->nb, p, n); w->nb += n; }
static void gen_code(Worker *w, uint32_t id)
{
    Fn *f = &F[id];
    if (w->vcap < f->n) w->v = realloc(w->v, (w->vcap = f->n * 2) * sizeof *w->v);
    static __thread uint8_t *use; static __thread uint32_t cu; if (cu < f->n) use = realloc(use, cu = f->n * 2);
    Val *v = w->v; memset(use, 0, f->n);
    for (uint32_t k = 0; k < f->n; k++) {
        const Ins *i = &f->code[k];
        if (i->op == PARAM) v[k] = f->par[i->imm]; else if (i->op == CONST) v[k] = K(i->imm); else if (i->op == STORE) v[k] = K(0);
        else if (i->op != CALL) v[k] = step(i, v);
        else { Val g = v[i->g]; v[k] = g == BOT || g == K(0) ? K(0) : g == TOP ? join(K(0), f->cret[i->site]) : f->cret[i->site]; }
    }
#define USE(r) do { if (v[r] == TOP) use[r] = 1; } while (0)
    if (v[f->n - 1] == TOP) use[f->n - 1] = 1;
    for (uint32_t k = f->n; k-- > 0;) {
        const Ins *i = &f->code[k];
        if (i->op == STORE) { USE(i->x); USE(i->y); }
        else if (i->op == CALL) { Val g = v[i->g]; if (g == BOT || g == K(0)) continue; if (g == TOP) USE(i->g); USE(i->x); USE(i->y); USE(i->z); }
        else if (use[k] && i->op > CONST) { USE(i->x); if (i->op != LOAD) USE(i->y); }
    }
    if (w->cb < w->nb + f->n * 24 + 64) abort(); // sized by the caller
    uint32_t start = (uint32_t)w->nb, fx0 = w->nfx;
    for (uint32_t k = 0; k < f->n; k++) { // a stand-in encoder: fixed sizes close to x86-64
        const Ins *i = &f->code[k]; uint8_t b[8] = { 0x48, i->op, (uint8_t)k, (uint8_t)i->x, (uint8_t)i->y };
        if (i->op == STORE) put(w, b, 4);
        else if (i->op == CALL) {
            Val g = v[i->g]; if (g == BOT || g == K(0)) continue;
            if (g == TOP) put(w, b, 5);
            uint16_t a[3] = { i->x, i->y, i->z };
            for (int j = 0; j < 3; j++) if (ISK(v[a[j]])) { b[1] = 0xB8; memcpy(b + 2, &v[a[j]], 4); put(w, b + 1, 5); } else put(w, b, 3);
            uint8_t c = 0xE8; put(w, &c, 1);
            if (w->nfx + 2 > w->cfx) w->fx = realloc(w->fx, (w->cfx = w->cfx ? w->cfx * 2 : 4096) * 4); // fragments keep offsets, not pointers
            w->fx[w->nfx++] = (uint32_t)w->nb - start; w->fx[w->nfx++] = i->imm; uint32_t z = 0; put(w, &z, 4);
        } else if (use[k] && i->op != PARAM) put(w, b, i->op == MUL ? 4 : 3);
    }
    uint8_t r = 0xC3; if (ISK(v[f->n - 1])) { uint8_t b[5] = { 0xB8 }; memcpy(b + 1, &v[f->n - 1], 4); put(w, b, 5); } put(w, &r, 1);
    frag[id] = (Frag){ (uint8_t *)(uintptr_t)start, (uint32_t)w->nb - start, (uint32_t *)(uintptr_t)fx0, (w->nfx - fx0) / 2 };
    fsize[id] = frag[id].n;
}
static uint8_t *fowner;
static void cut(Worker *w)
{
    w->nb = 0; w->nfx = 0;
    for (;;) { uint32_t a = atomic_fetch_add(&cut_next, 32); if (a >= N) break;
        for (uint32_t i = a; i < a + 32 && i < N; i++) if (F[i].reached) {
            size_t need = w->nb + F[i].n * 24 + 64; if (need > w->cb) w->buf = realloc(w->buf, w->cb = need * 2);
            gen_code(w, i); fowner[i] = (uint8_t)w->id; } }
    if (W > 1) pthread_barrier_wait(&bar);
    if (w->id == 0) { uint32_t at = 0; for (uint32_t i = 0; i < N; i++) { faddr[i] = at; if (F[i].reached) at += fsize[i]; } image_n = at; atomic_store(&cut_next, 0); }
    if (W > 1) pthread_barrier_wait(&bar);
    for (;;) { uint32_t a = atomic_fetch_add(&cut_next, 64); if (a >= N) break;
        for (uint32_t i = a; i < a + 64 && i < N; i++) if (F[i].reached) {
            Worker *o = &ws[fowner[i]]; uint8_t *d = image + faddr[i]; memcpy(d, o->buf + (uintptr_t)frag[i].p, frag[i].n);
            uint32_t *x = o->fx + (uintptr_t)frag[i].fx;
            for (uint32_t k = 0; k < frag[i].nfx; k++) { int32_t rel = (int32_t)(faddr[x[2 * k + 1]] - (faddr[i] + x[2 * k] + 4)); memcpy(d + x[2 * k], &rel, 4); } } }
}
static uint64_t hash(void) { uint64_t h = 1469598103934665603ull; for (uint32_t i = 0; i < image_n; i++) h = (h ^ image[i]) * 1099511628211ull; return h; }

static void *body(void *p)
{
    Worker *w = p; cpu_set_t s; CPU_ZERO(&s); CPU_SET(w->id % 4, &s); if (!jitter) pthread_setaffinity_np(pthread_self(), sizeof s, &s);
    pthread_barrier_wait(&bar); double t0 = now();
    if (mode == M_FIO) converge_fio(w); else if (mode == M_LOCK) { if (steal) converge_steal(w); else converge_lock(w); } else converge_bsp(w);
    w->busy = now() - t0;
    pthread_barrier_wait(&bar); double t1 = now();
    cut(w); pthread_barrier_wait(&bar); double t2 = now();
    w->t_conv = t1 - t0; w->t_cut = t2 - t1; return 0;
}

// ---------- the usual way: one question at a time, each pass trusting the previous one
static void phases(int R)
{
    W = 1; ws = calloc(1, sizeof *ws); ws->q = malloc((N + 1) * 4); ws->qcap = N + 1; mode = M_FIO; rings = aligned_alloc(128, sizeof(Ring)); memset(rings, 0, sizeof(Ring));
    uint8_t *live = malloc(N), *callok = malloc(1); (void)callok; memset(live, 1, N);
    Val *par = malloc(N * 3 * sizeof *par), *ret = malloc(N * sizeof *ret), *v = malloc(65536 * sizeof *v); double t0 = now(); uint64_t ev = 0;
    for (uint32_t i = 0; i < N * 3; i++) par[i] = TOP;
    for (uint32_t i = 0; i < N; i++) ret[i] = TOP;
    for (int r = 0; r < R; r++) {
        // pass 1: constants through calls, over every function believed live
        Val *np = calloc(N * 3, sizeof *np), *nr = calloc(N, sizeof *nr);
        np[0] = K(0); np[1] = TOP; np[2] = K(7);
        for (uint32_t i = 0; i < N; i++) if (live[i]) { Fn *f = &F[i]; ev++;
            for (uint32_t k = 0; k < f->n; k++) { const Ins *c = &f->code[k];
                if (c->op == PARAM) v[k] = par[i * 3 + c->imm]; else if (c->op == CONST) v[k] = K(c->imm); else if (c->op == STORE) v[k] = K(0);
                else if (c->op != CALL) v[k] = step(c, v);
                else { Val g = v[c->g]; if (g == K(0)) { v[k] = K(0); continue; }
                    Val *q = np + c->imm * 3ull; q[0] = join(q[0], v[c->x]); q[1] = join(q[1], v[c->y]); q[2] = join(q[2], v[c->z]);
                    v[k] = g == TOP ? join(K(0), ret[c->imm]) : ret[c->imm]; } }
            nr[i] = v[f->n - 1]; }
        // pass 2: which functions are still reached with the branches just folded
        memset(live, 0, N); uint32_t *st = malloc(N * 4), n = 0; st[n++] = 0; live[0] = 1;
        while (n) { uint32_t i = st[--n]; Fn *f = &F[i];
            for (uint32_t k = 0; k < f->n; k++) { const Ins *c = &f->code[k]; if (c->op != CALL) continue;
                int dead = 0; if (c->g == 4) { Val g = np[i * 3ull]; dead = ISK(g) && (uint32_t)g != 1; }
                if (!dead && !live[c->imm]) { live[c->imm] = 1; st[n++] = c->imm; } } }
        free(st); memcpy(par, np, N * 3 * sizeof *par); memcpy(ret, nr, N * sizeof *ret); free(np); free(nr);
    }
    double t1 = now();
    for (uint32_t i = 0; i < N; i++) { Fn *f = &F[i]; f->reached = live[i]; memcpy(f->par, par + i * 3ull, sizeof f->par); f->ret = ret[i];
        for (uint32_t k = 0; k < f->n; k++) if (f->code[k].op == CALL) f->cret[f->code[k].site] = ret[f->code[k].imm]; }
    double t2 = now(); atomic_store(&cut_next, 0); cut(ws); double t3 = now(); uint32_t nl = 0; for (uint32_t i = 0; i < N; i++) nl += live[i];
    printf("phases rounds=%d  solve %.2f ms  cut %.2f ms  bytes %u  functions kept %u  evals %lu\n", R, t1 - t0, t3 - t2, image_n, nl, (unsigned long)ev);
}

static int cmpd(const void *a, const void *b) { double x = *(double *)a, y = *(double *)b; return (x > y) - (x < y); }
int main(int argc, char **argv)
{
    if (argc < 7) return 2;
    int nw = atoi(argv[2]), reps = atoi(argv[5]); if (getenv("NAP")) naps = atoi(getenv("NAP")); jitter = argc > 7 ? atoi(argv[7]) : 0;
    gen((uint32_t)atoi(argv[3]), (uint32_t)atoi(argv[4]), strtoull(argv[6], 0, 10));
    uint64_t ins = 0; for (uint32_t i = 0; i < N; i++) ins += F[i].n;
    fsize = calloc(N, 4); faddr = calloc(N, 4); frag = calloc(N, sizeof *frag); fowner = calloc(N, 1); image = malloc(ins * 24 + 64);
    if (!strcmp(argv[1], "phases")) { phases(nw); return 0; }
    W = nw; if (!strcmp(argv[1], "loan")) { lend = 1; argv[1] = "fio"; if (getenv("LEND")) lend_min = (uint32_t)atoi(getenv("LEND")); } mode = !strcmp(argv[1], "fio") ? M_FIO : !strcmp(argv[1], "lock") ? M_LOCK : M_BSP;
    if (!strcmp(argv[1], "steal")) { steal = 1; mode = M_LOCK; dmask = 1; while (dmask < N + 1) dmask *= 2; dq = aligned_alloc(128, sizeof *dq * (size_t)W); for (int i = 0; i < W; i++) dq[i].q = malloc(dmask * 4ull); dmask--; }
    ws = aligned_alloc(128, sizeof *ws * (size_t)W); memset(ws, 0, sizeof *ws * (size_t)W);
    rings = aligned_alloc(128, sizeof(Ring) * (size_t)(W * W)); memset(rings, 0, sizeof(Ring) * (size_t)(W * W));
    gq = malloc((N + 1) * 4); cur = malloc(N * 4); pthread_barrier_init(&bar, 0, (unsigned)W);
    for (int i = 0; i < W; i++) { ws[i].id = i; ws[i].qcap = N + 1; ws[i].q = malloc((N + 1) * 4); }
    double *c = malloc(reps * sizeof *c), *u = malloc(reps * sizeof *u), *t = malloc(reps * sizeof *t); uint64_t h0 = 0; int same = 1; uint64_t ev = 0, ms = 0, lo = 0; double bal = 0;
    for (int r = 0; r < reps; r++) {
        reset(); atomic_store(&done, 0); atomic_store(&cut_next, 0); gh = gt = 0; gidle = gdone = 0; atomic_store(&nidle, 0); for (int i = 0; steal && i < W; i++) { atomic_store(&dq[i].head, 0); atomic_store(&dq[i].tail, 0); }
        for (int i = 0; i < W; i++) { Worker *w = &ws[i]; w->sent = w->recv = 0; w->idle = 0; w->promised = 0; w->asleep = 0; w->loans = 0; w->ndef = 0; w->qh = w->qt = 0; w->evals = w->msgs = w->local = 0; w->nout = w->nlate = 0; w->rs = (uint64_t)r * 7919 + i * 104729 + 12345; }
        pthread_t th[64]; for (int i = 1; i < W; i++) pthread_create(&th[i], 0, body, &ws[i]);
        body(&ws[0]); for (int i = 1; i < W; i++) pthread_join(th[i], 0);
        c[r] = ws[0].t_conv; u[r] = ws[0].t_cut; t[r] = c[r] + u[r]; uint64_t h = hash(); if (!r) h0 = h; same &= h == h0;
        ev = ms = lo = 0; uint64_t mx = 0; for (int i = 0; i < W; i++) { ev += ws[i].evals; ms += ws[i].msgs; lo += ws[i].local; if (ws[i].evals > mx) mx = ws[i].evals; } bal = (double)mx * W / ev;
    }
    uint32_t nl = 0; for (uint32_t i = 0; i < N; i++) nl += F[i].reached;
    qsort(c, reps, 8, cmpd); qsort(u, reps, 8, cmpd); qsort(t, reps, 8, cmpd);
    printf("%-4s w=%d  converge %.2f (med %.2f)  cut %.2f  total min %.2f med %.2f max %.2f ms  bytes %u kept %u/%u ins %lu evals %lu msgs %lu local %.0f%% bal %.2f hash %016lx %s loans %lu\n",
           lend ? "loan" : argv[1], W, c[0], c[reps / 2], u[0], t[0], t[reps / 2], t[reps - 1], image_n, nl, N, (unsigned long)ins, (unsigned long)ev, (unsigned long)ms, ms ? 100.0 * lo / ms : 0, bal, (unsigned long)h0, same ? "same" : "DIFFERENT", (unsigned long)({ uint64_t l = 0; for (int i = 0; i < W; i++) l += ws[i].loans; l; }));
    return !same;
}
