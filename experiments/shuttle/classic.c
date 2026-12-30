// classic.c: what a middle end pays to ask, in passes, the questions the shuttle answers while it writes the tape and while it reads it back.
// The tapes are the ones of the prototype, so nothing is left to fold, to share or to remove: the passes below only walk and ask, and rewrite nothing.
// What they cost is a floor of what the same optimizations cost as passes over a form of 16-byte lines, the cheapest form there is here.
//   gcc -O2 -std=gnu2x -pthread classic.c -o classic && ./classic FILE.modal [TURNS]
#define main shuttle_main
#include "shuttle.c"
#undef main
#define KEEP_ALIVE(x) __asm__ volatile("" ::"r"(x) : "memory")

typedef struct { u32 lo, hi, n, s[2]; } Block; // lines lo to hi, and the blocks it goes to
static Block *bl; static u32 nbl, *block_of_label, *at_block, bcap;
static u64 *gen, *kill_, *in, *out; static u32 words, vals; static u32 *uses; static i64 *known; static u8 *is_known;
static u32 *start, *stop_, *by_start; static u64 sink;
static u32 *tab, tab_mask; static u32 cap_n, cap_w;
static u32 id(const Tape *T, u32 r) { return r & VAR ? T->n + (r ^ VAR) : r; }
static int reads(const Tape *T, u32 i, u32 at[3]) { u32 *p[3]; int n = refs((Tape *)T, i, p); for (int k = 0; k < n; k++) at[k] = id(T, *p[k]); return n; }
static int gives(const Tape *T, u32 i) { int op = T->t[i].op; return op < N_PURE || op == KONST || op == PARAM || op == LDV || op == LDX || op == CALL; }
static int writes(const Tape *T, u32 i) { int op = T->t[i].op; return op == SET || op == NEXT ? (int)(T->n + T->t[i].a) : gives(T, i) ? (int)i : -1; }
static void size_for(const Tape *T)
{
    vals = T->n + T->nv; words = (vals + 63) / 64;
    if (vals + 8 > cap_n) { cap_n = (vals + 8) * 2; bl = realloc(bl, cap_n * sizeof *bl); at_block = realloc(at_block, cap_n * 4); uses = realloc(uses, cap_n * 4); known = realloc(known, cap_n * 8); is_known = realloc(is_known, cap_n); start = realloc(start, cap_n * 4); stop_ = realloc(stop_, cap_n * 4); by_start = realloc(by_start, cap_n * 4); block_of_label = realloc(block_of_label, 16384 * 4); u32 m = 64; while (m < cap_n * 2) m *= 2; tab = realloc(tab, m * 4); }
    tab_mask = 16; while (tab_mask < T->n * 2) tab_mask *= 2; tab_mask--;
}
static void p_blocks(const Tape *T) // where control goes
{
    nbl = 0; u32 lo = 0;
    for (u32 i = 0; i < T->n; i++) {
        int op = T->t[i].op;
        if ((op == LABEL || op == HEAD) && i > lo) bl[nbl++] = (Block){lo, i, 0, {0, 0}}, lo = i;
        if (op == LABEL) block_of_label[T->t[i].a] = nbl;
        at_block[i] = nbl;
        if (op == JF || op == JMP || op == RET || op == BACK || op == NEXT) bl[nbl++] = (Block){lo, i + 1, 0, {0, 0}}, lo = i + 1;
    }
    if (lo < T->n) bl[nbl++] = (Block){lo, T->n, 0, {0, 0}};
    for (u32 b = 0; b < nbl; b++) {
        const Node *d = &T->t[bl[b].hi - 1]; Block *B = &bl[b];
        if (d->op == JF) { B->s[B->n++] = b + 1; B->s[B->n++] = block_of_label[d->a]; }
        else if (d->op == JMP) B->s[B->n++] = block_of_label[d->a];
        else if (d->op == BACK) B->s[B->n++] = at_block[d->a]; // back to the head
        else if (d->op != RET && b + 1 < nbl) { B->s[B->n++] = b + 1; if (d->op == NEXT) { u32 q = b + 1; while (q < nbl && T->t[bl[q].hi - 1].op != BACK) q++; if (q + 1 < nbl) B->s[B->n++] = q + 1; } } // the way out of a counted loop
        for (u32 k = 0; k < B->n; k++) if (B->s[k] >= nbl) B->s[k] = nbl - 1;
    }
}
static void p_fold(const Tape *T) // which lines are of numbers only
{
    memset(is_known, 0, vals); u32 found = 0;
    for (u32 i = 0; i < T->n; i++) {
        const Node *d = &T->t[i]; if (d->op == KONST) { is_known[i] = 1; known[i] = d->b; continue; } if (d->op >= N_PURE) continue;
        u32 a = id(T, d->a); if (!is_known[a] || !(d->imm || is_known[id(T, (u32)d->b)])) continue;
        known[i] = kernel(d->op, d->ty, known[a], d->imm ? d->b : known[id(T, (u32)d->b)]); is_known[i] = 1; found++;
    }
    sink += found;
}
static void p_share(const Tape *T) // the same thing asked twice in a block
{
    memset(tab, 0xff, (tab_mask + 1) * 4); u32 found = 0;
    for (u32 i = 0; i < T->n; i++) {
        const Node *d = &T->t[i]; if (d->op >= N_PURE) continue;
        u32 h = (u32)(((u64)d->a * 0x9e3779b1u + (u64)d->b * 0x85ebca77u + d->op * 0xc2b2ae3du + d->ty) >> 7) & tab_mask;
        for (; tab[h] != ~0u; h = (h + 1) & tab_mask) { const Node *q = &T->t[tab[h]]; if (q->op == d->op && q->a == d->a && q->b == d->b && q->ty == d->ty && q->imm == d->imm && at_block[tab[h]] == at_block[i]) { found++; break; } }
        if (tab[h] == ~0u) tab[h] = i;
    }
    sink += found;
}
static void p_dead(const Tape *T) // what nobody reads
{
    memset(uses, 0, vals * 4); u32 at[3], found = 0;
    for (u32 i = 0; i < T->n; i++) if (T->t[i].op != KEEP) for (int k = reads(T, i, at); k--;) uses[at[k]]++;
    for (u32 i = T->n; i--;) if (T->t[i].op < N_PURE && !uses[i]) { found++; for (int k = reads(T, i, at); k--;) uses[at[k]]--; }
    sink += found;
}
static void p_live(const Tape *T) // what each block needs and leaves, until nothing changes
{
    if (nbl * words > cap_w) { cap_w = nbl * words * 2; gen = realloc(gen, cap_w * 8); kill_ = realloc(kill_, cap_w * 8); in = realloc(in, cap_w * 8); out = realloc(out, cap_w * 8); }
    size_t all = (size_t)nbl * words * 8; memset(gen, 0, all); memset(kill_, 0, all); memset(in, 0, all); memset(out, 0, all); u32 at[3];
    for (u32 b = 0; b < nbl; b++) for (u32 i = bl[b].lo; i < bl[b].hi; i++) {
        u64 *g = gen + b * words, *k = kill_ + b * words; int q = T->t[i].op == KEEP ? 0 : reads(T, i, at); while (q--) if (!(k[at[q] / 64] >> (at[q] & 63) & 1)) g[at[q] / 64] |= 1ull << (at[q] & 63);
        if (T->t[i].op == NEXT) { u32 v = T->n + T->t[i].a; if (!(k[v / 64] >> (v & 63) & 1)) g[v / 64] |= 1ull << (v & 63); }
        int d = writes(T, i); if (d >= 0) k[d / 64] |= 1ull << (d & 63);
    }
    for (int again = 1; again;) {
        again = 0;
        for (u32 b = nbl; b--;) {
            u64 *o = out + b * words, *n = in + b * words, *g = gen + b * words, *k = kill_ + b * words;
            for (u32 s = 0; s < bl[b].n; s++) for (u32 x = 0; x < words; x++) o[x] |= in[bl[b].s[s] * words + x];
            for (u32 x = 0; x < words; x++) { u64 v = g[x] | (o[x] & ~k[x]); again |= v != n[x]; n[x] = v; }
        }
    }
}
static void p_spans(const Tape *T) // from where to where each value lives
{
    memset(start, 0xff, vals * 4); memset(stop_, 0, vals * 4); u32 at[3];
    for (u32 b = nbl; b--;) {
        for (u32 x = 0; x < words; x++) { for (u64 v = out[b * words + x]; v; v &= v - 1) { u32 r = x * 64 + (u32)__builtin_ctzll(v); if (stop_[r] < bl[b].hi) stop_[r] = bl[b].hi; if (start[r] > bl[b].lo) start[r] = bl[b].lo; } for (u64 v = in[b * words + x]; v; v &= v - 1) { u32 r = x * 64 + (u32)__builtin_ctzll(v); if (start[r] > bl[b].lo) start[r] = bl[b].lo; if (stop_[r] < bl[b].lo) stop_[r] = bl[b].lo; } }
        for (u32 i = bl[b].hi; i-- > bl[b].lo;) { if (T->t[i].op != KEEP) for (int k = reads(T, i, at); k--;) { if (stop_[at[k]] < i) stop_[at[k]] = i; if (start[at[k]] > i) start[at[k]] = i; } int d = writes(T, i); if (d >= 0) { if (start[d] > i) start[d] = i; if (stop_[d] < i) stop_[d] = i; } }
    }
}
static void p_registers(const Tape *T) // linear scan: by where they begin, the one that ends last goes to memory
{
    u32 n = 0, active[13], na = 0, lost = 0; // values are numbered in the order they are made, so only the variables need a place found: an insertion sort that hardly moves
    for (u32 r = 0; r < vals; r++) if (start[r] != ~0u) { u32 j = n++; for (; j && start[by_start[j - 1]] > start[r]; j--) by_start[j] = by_start[j - 1]; by_start[j] = r; }
    for (u32 q = 0; q < n; q++) {
        u32 r = by_start[q], k = 0; for (u32 j = 0; j < na; j++) if (stop_[active[j]] > start[r]) active[k++] = active[j]; na = k;
        if (na < 13) active[na++] = r; else { u32 far = 0; for (u32 j = 1; j < na; j++) if (stop_[active[j]] > stop_[active[far]]) far = j; if (stop_[active[far]] > stop_[r]) active[far] = r; lost++; }
    }
    sink += lost;
}
static double ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e9 + (double)t.tv_nsec; }
int main(int argc, char **argv)
{
    if (argc < 2) return 1; int turns = argc > 2 ? atoi(argv[2]) : 5; Worker *w = workers[0] = calloc(1, sizeof *w);
    for (int c = 0; c < 256; c++) cls[c] = (u8)((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ? 1 : c >= '0' && c <= '9' ? 2 : 0);
    static const char *const words_[] = {"if", "else", "for", "return", "and", "or", "true", "false"}; for (int i = 0; i < 8; i++) kw[i] = hash_of(words_[i]);
    for (int i = T_BOOL; i < T_LIT; i++) type_hash[i] = hash_of(t_name[i]); type_hash[10] = hash_of("int");
    text = read_text(argv[1], &text_len); file_name = argv[1]; stack_up(); map_code(); host_calls(); skim(); constants(w);
    static void (*const pass[])(const Tape *) = {p_blocks, p_fold, p_share, p_dead, p_live, p_spans, p_registers}; enum { NP = sizeof pass / sizeof *pass };
    static const char *const name[] = {"blocks", "fold", "share", "dead", "live", "spans", "registers"};
    double best[NP + 3]; for (int i = 0; i < NP + 3; i++) best[i] = 1e18; u64 lines = 0, bodies = 0; if (setjmp(w->bail)) die("%s", w->msg);
    // the tapes first, kept, so that each pass is timed over all of them with one reading of the clock
    Tape **kept = malloc((nfns + 1) * sizeof *kept); u32 nk = 0; for (u32 f = 0; f < nfns; f++) if (!fns[f].ntypes) { ahead(w, f); kept[nk++] = keep_tape(w, &w->T); lines += w->T.n; bodies++; }
    for (int t = 0; t < turns; t++) {
        double a = ns(); for (u32 f = 0; f < nfns; f++) if (!fns[f].ntypes) ahead(w, f); a = ns() - a; if (a < best[0]) best[0] = a;
        // forward and back, as the shuttle does; less the way forward, it is the way back with its code
        code_left = CODE_MAX / 2; w->e = w->lim = 0; w->nsegs = w->nholes = w->nstops = w->nrels = 0; w->seg_on = 0; room(w, 65536);
        a = ns(); for (u32 f = 0; f < nfns; f++) if (!fns[f].ntypes) { ahead(w, f); back(w, &w->T, f); } a = ns() - a; if (a < best[1]) best[1] = a;
        double sum[NP] = {0}, clock = 1e18; for (int i = 0; i < 100; i++) { double x = ns(), y = ns() - x; if (y < clock) clock = y; }
        enum { MANY = 64 }; // each pass needs the answers of the ones before it for the same function, so the first ones are asked again, outside of the clock
        for (int p = 0; p < NP; p++) for (u32 from = 0; from < nk; from += MANY) for (u32 k = from; k < nk && k < from + MANY; k++) {
            Tape *T = kept[k]; size_for(T); for (int q = 0; q < p; q++) if (q != 1 && q != 2 && q != 3) pass[q](T);
            enum { REP = 8 }; double x = ns(); for (int r = 0; r < REP; r++) { pass[p](T); KEEP_ALIVE(T); } sum[p] += (ns() - x - clock) / REP;
        }
        for (int p = 0; p < NP; p++) if (sum[p] < best[p + 2]) best[p + 2] = sum[p];
    }
    printf("%llu functions, %.1f lines each\n", (unsigned long long)bodies, (double)lines / (double)bodies); double all = 0; for (int p = 0; p < NP; p++) all += best[p + 2];
    printf("  %-34s %8.0f ns a function  %6.2f ns a line\n", "the way forward, from the text", best[0] / (double)bodies, best[0] / (double)lines);
    printf("  %-34s %8.0f ns a function  %6.2f ns a line\n", "the way back, with registers and code", (best[1] - best[0]) / (double)bodies, (best[1] - best[0]) / (double)lines);
    for (int p = 0; p < NP; p++) printf("    pass %-29s %8.0f ns a function  %6.2f ns a line\n", name[p], best[p + 2] / (double)bodies, best[p + 2] / (double)lines);
    printf("  %-34s %8.0f ns a function  %6.2f ns a line  (%llu)\n", "the seven passes, writing nothing", all / (double)bodies, all / (double)lines, (unsigned long long)sink);
    return 0;
}
