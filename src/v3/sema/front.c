// front.c (v3): see front.h.
#include "v3/sema/front.h"

#include "v3/base/diag.h"
#include "v3/base/ptime.h"
#include "v3/syntax/parser.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/openat2.h>
#include <sys/syscall.h>
#endif

#define CHECK (&regions[REGION_CHECK])
#define LINES 1024 // of the table: a power of two
// Below this many bytes of source waiting to be parsed, the other cores are not worth waking.
#define WORTH ((size_t)96 << 10)
// The most a byte of source takes in tokens (12) and nodes, with room to spare: a file that could
// pass what is left of its worker's part is left to who asks for it.
#define TREE_BYTES 64
// A file of two pieces or more is scanned and parsed by pieces of about this many bytes, or bigger
// ones, if it would have more than PIECES of them. (TEAR_JITTER, a test, cuts every file, small.)
#define PIECE ((uint32_t)64 << 10)
#define PIECES 1024

struct Front
{
    Tear *t;
    TearGreen *g;
    ModuleSet *ms;
    const Ahead *entry; // the program's file, if the caller has loaded it; if not,
    const char *path;   // where it is, for the first task to load it
    Mod *first;         // its module
    uint32_t piece;     // the bytes of a piece, or a little more
    // Each worker's trees are in its part of the caller's region: a node has a place in it.
    char *trees;
    size_t part;
    uint8_t sliced[TEAR_MAX_WORKERS];
    uint32_t taken, again; // files the first task asked for, and those it has to make again
    uint32_t cut, miscut;  // of the taken: made in pieces, and those that were cut in vain
    uint32_t ordered;      // of those in pieces: something in it had to be declared in order
    pthread_mutex_t lock;  // the table's
    Ahead *line[LINES];
};

typedef struct
{
    Front *f;
    const char *path; // of the file it is written in
    ImportName name;
} Lookup;

static Ahead **line_of(Front *f, const char *canon, size_t len)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++)
    {
        h = (h ^ (uint8_t)canon[i]) * 16777619u;
    }
    return &f->line[(h ^ h >> 15) & (LINES - 1)];
}

static Ahead *find(Ahead *a, const char *canon, size_t len)
{
    while (a && (a->canon_len != len || memcmp(a->canon, canon, len) != 0))
    {
        a = a->next;
    }
    return a;
}

// The file's place in the table. *mine: it was not there, and who asks is to make it.
static Ahead *claim(Front *f, const char *path, const char *canon, size_t len, int *mine)
{
    *mine = 0;
    Ahead **line = line_of(f, canon, len);
    pthread_mutex_lock(&f->lock);
    Ahead *a = find(*line, canon, len);
    if (!a)
    {
        size_t n = strlen(path);
        a = REGION_ZNEW(CHECK, Ahead, 1);
        char *text = REGION_NEW(CHECK, char, len + n + 2);
        memcpy(text, canon, len + 1);
        memcpy(text + len + 1, path, n + 1);
        a->canon = text, a->canon_len = len, a->path = text + len + 1;
        a->next = *line;
        *line = a;
        *mine = 1;
    }
    pthread_mutex_unlock(&f->lock);
    return a;
}

// ---- reading ----------------------------------------------------------------------------------
//
// What the system has in memory is read here: that is a copy. What it would go to the disk for is
// asked by a thread of the engine while this worker runs other tasks.

typedef struct
{
    const char *path;
    char *buf;
    size_t size, got;
    int fd;
    struct stat st;
} Reading;

static void open_slow(void *arg)
{
    Reading *r = arg;
    r->fd = open(r->path, O_RDONLY | O_CLOEXEC);
    if (r->fd >= 0 && fstat(r->fd, &r->st) != 0)
    {
        close(r->fd);
        r->fd = -1;
    }
}

static void read_slow(void *arg)
{
    Reading *r = arg;
    for (ssize_t n; r->got < r->size && (n = read(r->fd, r->buf + r->got, r->size - r->got)) > 0;)
    {
        r->got += (size_t)n;
    }
}

// Opens what is in memory: 1 done (fd < 0: there is no such file), 0 the disk is needed.
static int open_fast(Reading *r)
{
#if defined(__linux__) && defined(RESOLVE_CACHED)
    struct open_how how = {.flags = O_RDONLY | O_CLOEXEC, .resolve = RESOLVE_CACHED};
    r->fd = (int)syscall(SYS_openat2, AT_FDCWD, r->path, &how, sizeof(how));
    if (r->fd < 0)
    {
        return errno == ENOENT || errno == ENOTDIR;
    }
    if (fstat(r->fd, &r->st) != 0)
    {
        close(r->fd);
        r->fd = -1;
    }
    return 1;
#else
    (void)r;
    return 0;
#endif
}

static void read_fast(Reading *r)
{
#if defined(__linux__) && defined(RWF_NOWAIT)
    while (r->got < r->size)
    {
        struct iovec v = {r->buf + r->got, r->size - r->got};
        ssize_t n = preadv2(r->fd, &v, 1, -1, RWF_NOWAIT);
        if (n < 0 &&
            errno == EOPNOTSUPP) // (a file system that is memory: there is no disk to wait for)
        {
            read_slow(r);
        }
        if (n <= 0)
        {
            return;
        }
        r->got += (size_t)n;
    }
#else
    (void)r;
#endif
}

static void file_read(Front *f, Ahead *a)
{
    Reading r = {.path = a->canon};
    if (!open_fast(&r))
    {
        tear_block(f->g, open_slow, &r);
    }
    if (r.fd < 0)
    {
        return;
    }
    if (S_ISREG(r.st.st_mode))
    {
        r.size = (size_t)r.st.st_size;
        r.buf = REGION_NEW(&regions[REGION_SOURCE], char, r.size + 1);
        read_fast(&r);
        if (r.got < r.size)
        {
            tear_block(f->g, read_slow, &r);
        }
        r.buf[r.got] = 0;
        a->len = strlen(r.buf); // (as source_read)
        a->dev = (uint64_t)r.st.st_dev, a->ino = (uint64_t)r.st.st_ino;
        a->src = r.buf;
    }
    close(r.fd);
}

// ---- the tasks --------------------------------------------------------------------------------

static void lookup(TearGreen *g, void *ctx);

// Goes for what the file names. (The cost of a file is not known before it is read: this one's.)
static void go_for(Front *f, const Ahead *a)
{
    for (uint32_t i = 0; i < a->imports.len; i++)
    {
        ImportName name = import_name(a->src, tok_at(a->toks.data, a->imports.data[i].import->tok));
        if (name.len > 0 && !name.compiler)
        {
            Lookup *l = REGION_NEW(CHECK, Lookup, 1);
            *l = (Lookup){f, a->path, name};
            tear_ahead(f->g, lookup, l, a->len);
        }
    }
}

static int room_for(Front *f, size_t bytes)
{
    uint32_t w = tear_worker(f->g);
    Region *trees = &regions[REGION_PARSE];
    if (w && !f->sliced[w]) // (the caller, worker 0, goes on in its own)
    {
        f->sliced[w] = 1; // (only this worker looks at it)
        region_part(trees, f->trees, f->part, w - 1);
        node_chunk_at = node_chunk_end = NULL;
    }
    return bytes < (trees->reserved - trees->used) / TREE_BYTES;
}

// ---- a big file, in pieces
//
// Its text is cut at lines where a declaration may begin, and each piece is scanned alone; its
// tokens then go to their place among the file's, which is known once those before it are counted.
// When all are there, each piece is parsed. Where to cut was a guess. It was right if each piece
// ends exactly where the next begins: then the tree is the one `parse` makes. If one does not, or
// something is wrong in it, no tree is made here.

typedef struct Draft
{
    struct Draft *next;
    Token toks[];
} Draft;

typedef struct
{
    Front *f;
    const char *src;
    Token *toks;                     // all of the file's
    size_t room;                     // the bytes of a draft: it holds the tokens of any piece
    Draft *drafts[TEAR_MAX_WORKERS]; // of each worker, not in use
    Unit unit;                       // the file, for who declares it
    ResolvePiece *names;             // of each piece
    uint32_t n;                      // how many pieces
    ResolvePart *part;
    Resolver *r;
} Pieces;

typedef struct
{
    Pieces *all;
    uint32_t from, to; // its bytes
    uint32_t first, n; // its tokens
    int last, whole;
    List decls;
    ResolvePiece *names;
    ImportSites imports;
    TearCell counted, placed, parsed;
} Piece;

static void piece_scan(TearGreen *g, void *ctx)
{
    Piece *p = ctx;
    Pieces *all = p->all;
    // (memory never touched before costs more than what is written there: a draft is used again)
    Draft **mine = &all->drafts[tear_worker(g)], *d = *mine;
    if (d)
    {
        *mine = d->next;
    }
    else
    {
        d = malloc(all->room);
    }
    diag_hush(1);
    p->whole = d && scan_piece(all->src, p->from, p->to, d->toks, &p->n);
    diag_hush(0);
    if (p->from)
    {
        tear_wait(g, &p[-1].counted);
        p->first = p[-1].first + p[-1].n;
        p->whole &= p[-1].whole;
    }
    tear_fill(g, &p->counted);
    if (p->whole)
    {
        scan_place(d->toks, p->n, all->toks + p->first, p->first);
        if (p->last)
        {
            all->toks[p->first + p->n] = (Token){.start = p->to, .kind = TOK_EOF, .nl = 1};
        }
    }
    if (d)
    {
        d->next = *mine;
        *mine = d;
    }
    tear_fill(g, &p->placed);
}

static void piece_parse(TearGreen *g, void *ctx)
{
    Piece *p = ctx;
    diag_hush(1);
    p->whole = room_for(p->all->f, p->to - p->from) &&
               parse_piece(p->all->src, p->all->toks, p->first, p->first + p->n, &p->decls);
    p->whole &= !diag_hush(0);
    for (const Node *d = p->whole ? p->decls.head : NULL; d; d = d->next)
    {
        import_sites(d, &p->imports);
    }
    if (p->whole) // (its tree is in this core's cache)
    {
        diag_hush(1);
        resolve_piece(p->names, &p->all->unit, p->decls.head);
        p->names->rest.errors += diag_hush(0); // (a warning too is to be said in order)
    }
    tear_fill(g, &p->parsed);
}

static Node *tree_in_pieces(Front *f, Ahead *a, Pieces *all)
{
    uint32_t len = (uint32_t)a->len, longest = 0;
    uint32_t step = len / PIECES > f->piece ? len / PIECES + 1 : f->piece;
    uint32_t *at = REGION_NEW(CHECK, uint32_t, PIECES + 1);
    uint32_t n = scan_cuts(a->src, len, step, at, PIECES);
    if (n < 2)
    {
        return NULL;
    }
    Piece *p = REGION_ZNEW(CHECK, Piece, n);
    Token *toks =
        REGION_NEW(&regions[REGION_PARSE], Token, (size_t)len + 1); // (one a byte, at most)
    *all = (Pieces){.f = f,
                    .src = a->src,
                    .toks = toks,
                    .unit = {.path = a->path, .src = a->src, .toks = toks},
                    .n = n};
    unit_name_of(a->canon, &all->unit.name, &all->unit.name_len);
    all->names = REGION_NEW(CHECK, ResolvePiece, n);
    for (uint32_t i = 0; i < n; i++)
    {
        p[i] = (Piece){.all = all,
                       .from = at[i],
                       .to = at[i + 1],
                       .last = i + 1 == n,
                       .names = &all->names[i]};
        longest = p[i].to - p[i].from > longest ? p[i].to - p[i].from : longest;
    }
    all->room = sizeof(Draft) + longest * sizeof(Token);
    for (uint32_t i = 0; i < n; i++)
    {
        tear_spawn(f->g, piece_scan, &p[i], p[i].to - p[i].from);
    }
    for (uint32_t i = 0; i < n; i++)
    {
        tear_wait(f->g, &p[i].placed);
    }
    for (uint32_t w = 0; w < TEAR_MAX_WORKERS; w++)
    {
        for (Draft *d = all->drafts[w], *next; d; d = next)
        {
            next = d->next;
            free(d);
        }
    }
    if (!p[n - 1].whole) // (it is, if all are)
    {
        return NULL;
    }
    for (uint32_t i = 0; i < n; i++)
    {
        tear_spawn(f->g, piece_parse, &p[i], p[i].to - p[i].from);
    }
    int whole = 1;
    for (uint32_t i = 0; i < n; i++)
    {
        tear_wait(f->g, &p[i].parsed);
        whole &= p[i].whole;
    }
    List decls = {0};
    for (uint32_t i = 0; whole && i < n; i++)
    {
        const List *l = &p[i].decls;
        if (l->head)
        {
            *(decls.tail ? &decls.tail->next : &decls.head) = l->head;
            decls.tail = l->tail;
        }
        for (uint32_t k = 0; k < p[i].imports.len; k++)
        {
            VEC_PUSH(CHECK, &a->imports, p[i].imports.data[k]);
        }
    }
    a->toks = (TokenList){toks, p[n - 1].first + p[n - 1].n + 1};
    all->unit.ntoks = a->toks.len;
    all->unit.root = whole ? new_Module(0, decls.head) : NULL;
    return all->unit.root;
}

typedef struct
{
    Pieces *all;
    uint32_t i;
    TearCell done;
} Naming;

static void piece_listed(TearGreen *g, void *ctx)
{
    Naming *k = ctx;
    resolve_listed(k->all->r, &k->all->names[k->i]);
    tear_fill(g, &k->done);
}

static void part_declared(TearGreen *g, void *ctx)
{
    Naming *k = ctx;
    diag_hush(1);
    resolve_part(&k->all->part[k->i], k->i, k->all->names, k->all->n);
    k->all->part[k->i].r.errors += diag_hush(0);
    tear_fill(g, &k->done);
}

// 0: it is to be declared in order.
static int declare_in_pieces(Front *f, Ahead *a, Pieces *all)
{
    const char *domain;
    uint32_t domain_len, n = all->n;
    domain_name_of(a->canon, &domain, &domain_len);
    all->r = &a->r;
    all->part = REGION_NEW(CHECK, ResolvePart, RESOLVE_PARTS);
    resolve_pieces(all->r, &all->unit, domain, domain_len, all->names, n, all->part);
    if (all->r->errors)
    {
        return 0;
    }
    Naming *k = REGION_ZNEW(CHECK, Naming, n + RESOLVE_PARTS);
    for (uint32_t i = 0; i < n + RESOLVE_PARTS; i++)
    {
        k[i].all = all;
        k[i].i = i < RESOLVE_PARTS ? i : i - RESOLVE_PARTS;
        tear_spawn(f->g, i < RESOLVE_PARTS ? part_declared : piece_listed, &k[i], a->len / n);
    }
    for (uint32_t i = 0; i < n + RESOLVE_PARTS; i++)
    {
        tear_wait(f->g, &k[i].done);
    }
    diag_hush(1); // (after the last wait: other tasks of this worker say when they are to be heard)
    int made = resolve_end(all->r, all->names, n, all->part);
    return !diag_hush(0) && made;
}

static Node *tree_whole(Ahead *a)
{
    diag_hush(1);
    scan(0, a->src, a->len, &a->toks);
    Node *root = parse(0, a->src, &a->toks);
    if (diag_hush(0))
    {
        return NULL;
    }
    import_sites(root, &a->imports);
    return root;
}

static void declare(Ahead *a, Node *root)
{
    Unit u = {.path = a->path, .src = a->src, .toks = a->toks.data, .ntoks = a->toks.len, .root = root};
    const char *domain;
    uint32_t domain_len;
    unit_name_of(a->canon, &u.name, &u.name_len);
    domain_name_of(a->canon, &domain, &domain_len);
    // (its file and number: resolve_place)
    resolve_unit(&a->r, &u, RESOLVE_NO_FILE, NULL, 0, domain, domain_len);
}

static void file_make(Front *f, Ahead *a)
{
    file_read(f, a);
    tear_fill(f->g, &a->read);
    Node *root = NULL;
    Pieces pieces;
    if (a->src && room_for(f, a->len))
    {
        int cut = a->len >= 2 * f->piece && tear_workers(f->t) > 1;
        root = cut ? tree_in_pieces(f, a, &pieces) : NULL;
        a->cut = (uint8_t)(root ? 1 : 2 * cut);
        root = root ? root : tree_whole(a);
    }
    if (root)
    {
        go_for(f, a);
        int made = a->cut == 1 && declare_in_pieces(f, a, &pieces);
        if (!made)
        {
            a->ordered = a->cut == 1;
            diag_hush(1);
            declare(a, root);
            made = !diag_hush(0);
        }
        a->root = made ? root : NULL;
    }
    tear_fill(f->g, &a->parsed);
}

// The first who needs a file makes it; the others wait for it.
Ahead *front_take(Front *f, const char *path, const char *canon, size_t len)
{
    int mine;
    Ahead *a = claim(f, path, canon, len, &mine);
    if (mine)
    {
        file_make(f, a);
    }
    else
    {
        tear_wait(f->g, &a->read);
    }
    return a;
}

static void *try_ahead(void *ctx, const char *path)
{
    Front *f = ctx;
    char canon[PATH_MAX];
    size_t len = path_normalize(f->ms, path, canon, sizeof(canon));
    Ahead *a = len ? front_take(f, path, canon, len) : NULL;
    return a && a->src ? a : NULL;
}

static void lookup(TearGreen *g, void *ctx)
{
    (void)g;
    const Lookup *l = ctx;
    import_search(l->path, &l->name, try_ahead, l->f);
}

int front_tree(Front *f, Ahead *a)
{
    tear_wait(f->g, &a->parsed);
    f->taken++;
    f->again += !a->root;
    f->cut += a->cut == 1;
    f->ordered += a->ordered;
    f->miscut += a->cut == 2;
    return a->root != NULL;
}

static void in_order(TearGreen *g, void *ctx)
{
    Front *f = ctx;
    f->g = g;
    if (f->path)
    {
        f->first = module_load(f->ms, f->path);
    }
    else
    {
        go_for(f, f->entry);
    }
    if (f->first)
    {
        modules_link(f->ms);
    }
    tear_drop(g); // (what was to be made ahead of it)
}

// Does the file name one of the program's own? What only uses std has nothing to go ahead for.
static int names_files(const Ahead *a)
{
    for (uint32_t i = 0; i < a->imports.len; i++)
    {
        ImportName name = import_name(a->src, tok_at(a->toks.data, a->imports.data[i].import->tok));
        if (name.len > 0 && !name.compiler)
        {
            return 1;
        }
    }
    return 0;
}

// What is left of the program is made by tasks: what `first` leads to (it is loaded, and `entry` is
// what of it the tasks ask for), or all of it, from the file at `path`. Returns its first module.
static Mod *read_ahead(ModuleSet *ms, Mod *first, Ahead *entry, const char *path, Tear *t,
                       uint32_t piece)
{
    Region *trees = &regions[REGION_PARSE];
    uint32_t others = tear_workers(t) - 1;
    Front f = {.t = t,
               .ms = ms,
               .first = first,
               .entry = entry,
               .path = path,
               .piece = piece,
               .part = region_share(trees, others)};
    if (others && !f.part)
    {
        first = first ? first : module_load(ms, path);
        if (first)
        {
            modules_link(ms);
        }
        return first;
    }
    f.trees = trees->base + REGION_RESERVE / 2;
    pthread_mutex_init(&f.lock, NULL);
    if (entry)
    {
        // (a file that names it finds it made)
        *line_of(&f, entry->canon, entry->canon_len) = entry;
    }
    ms->front = &f;
    TearGreenStats st;
    uint32_t left = tear_green(t, in_order, &f, WORTH, &st);
    ms->front = NULL;
    pthread_mutex_destroy(&f.lock);
    if (left)
    {
        fprintf(stderr, "modal: %u tasks reading the program wait for one another\n", left);
        exit(70);
    }
    if (getenv("MODAL3_JOBS_STATS"))
    {
        fprintf(stderr,
                "front: %llu tasks on %u workers, %llu waits, %llu calls that could block, "
                "%u files taken, %u of them made again, %u made in pieces, %u of them declared in "
                "order, %u cut in vain\n",
                (unsigned long long)st.tasks, st.workers, (unsigned long long)st.waits,
                (unsigned long long)st.blocks, f.taken, f.again, f.cut, f.ordered, f.miscut);
    }
    return f.first;
}

Mod *modules_read(ModuleSet *ms, const char *path, Tear *t)
{
    // (TEAR_FREEZE: what is to be frozen is what the caller's regions hold, so it makes it all)
    int alone = getenv("TEAR_FREEZE") || getenv("MODAL3_FROM");
    const char *seed = getenv("TEAR_JITTER");
    uint32_t piece = seed ? (uint32_t)16 << strtoul(seed, NULL, 10) % 6 : PIECE;
    struct stat st;
    if (!alone && tear_workers(t) > 1 && stat(path, &st) == 0 && st.st_size >= 2 * piece)
    {
        Mod *big = read_ahead(ms, NULL, NULL, path, t, piece);
        ptime_mark("load and link");
        return big;
    }
    Mod *m = module_load(ms, path);
    ptime_mark("load");
    if (!m)
    {
        return NULL;
    }
    const Unit *u = &m->unit;
    Ahead *entry = m->ahead = REGION_ZNEW(CHECK, Ahead, 1);
    *entry = (Ahead){.path = u->path,
                     .canon = m->canon,
                     .canon_len = m->canon_len,
                     .read = {.full = 1},
                     .parsed = {.full = 1},
                     .src = u->src,
                     .dev = m->dev,
                     .ino = m->ino,
                     .root = u->root,
                     .toks = {.data = (Token *)u->toks, .len = u->ntoks},
                     .len = strlen(u->src)};
    import_sites(u->root, &entry->imports);
    if (!alone && names_files(entry))
    {
        read_ahead(ms, m, entry, NULL, t, piece);
    }
    else
    {
        modules_link(ms);
    }
    ptime_mark("link");
    return m;
}
