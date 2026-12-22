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

struct Front
{
    TearGreen *g;
    ModuleSet *ms;
    const Ahead *entry;
    // Each worker's trees are in its part of the caller's region: a node has a place in it.
    char *trees;
    size_t part;
    uint8_t sliced[TEAR_MAX_WORKERS];
    uint32_t taken, again; // files the first task asked for, and those it has to make again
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
            tear_spawn(f->g, lookup, l, a->len);
        }
    }
}

static int room_for(Front *f, const Ahead *a)
{
    uint32_t w = tear_worker(f->g);
    Region *trees = &regions[REGION_PARSE];
    if (w && !f->sliced[w]) // (the caller, worker 0, goes on in its own)
    {
        f->sliced[w] = 1; // (only this worker looks at it)
        region_part(trees, f->trees, f->part, w - 1);
        node_chunk_at = node_chunk_end = NULL;
    }
    return a->len < (trees->reserved - trees->used) / TREE_BYTES;
}

static void declare(Ahead *a, Node *root)
{
    Unit u = {.path = a->path, .src = a->src, .toks = a->toks.data, .root = root};
    const char *domain;
    uint32_t domain_len;
    unit_name_of(a->canon, &u.name, &u.name_len);
    domain_name_of(a->canon, &domain, &domain_len);
    resolve_unit(&a->r, &u, 0, NULL, 0, domain, domain_len); // (its file and number: resolve_place)
}

static void file_make(Front *f, Ahead *a)
{
    file_read(f, a);
    tear_fill(f->g, &a->read);
    if (a->src && room_for(f, a))
    {
        diag_hush(1);
        TokenList toks;
        scan(0, a->src, a->len, &toks);
        Node *root = parse(0, a->src, &toks);
        int errors = diag_hush(1);
        if (!errors)
        {
            a->toks = toks;
            import_sites(root, &a->imports);
            go_for(f, a);
            declare(a, root);
        }
        a->root = errors + diag_hush(0) ? NULL : root;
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
    return a->root != NULL;
}

static void in_order(TearGreen *g, void *ctx)
{
    Front *f = ctx;
    f->g = g;
    go_for(f, f->entry);
    modules_link(f->ms);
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

static void link_ahead(ModuleSet *ms, Ahead *entry, Tear *t)
{
    Region *trees = &regions[REGION_PARSE];
    uint32_t others = tear_workers(t) - 1;
    Front f = {.ms = ms, .entry = entry, .part = region_share(trees, others)};
    if (others && !f.part)
    {
        modules_link(ms);
        return;
    }
    f.trees = trees->base + REGION_RESERVE / 2;
    pthread_mutex_init(&f.lock, NULL);
    *line_of(&f, entry->canon, entry->canon_len) = entry; // (a file that names it finds it made)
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
                "%u files taken, %u of them made again\n",
                (unsigned long long)st.tasks, st.workers, (unsigned long long)st.waits,
                (unsigned long long)st.blocks, f.taken, f.again);
    }
}

Mod *modules_read(ModuleSet *ms, const char *path, Tear *t)
{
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
                     .toks = {.data = (Token *)u->toks},
                     .len = strlen(u->src)};
    import_sites(u->root, &entry->imports);
    // (TEAR_FREEZE: what is to be frozen is what the caller's regions hold, so it makes it all)
    if (names_files(entry) && !getenv("TEAR_FREEZE"))
    {
        link_ahead(ms, entry, t);
    }
    else
    {
        modules_link(ms);
    }
    ptime_mark("link");
    return m;
}
