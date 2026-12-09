// cache.c (v2): skipping files that have not changed (Go's build cache, per file), keyed by the
// products a file consults (study §6, stage F: F1).
//
// Checking a file's bodies reads its own text and products of the files it depends on: their
// declarations (the files its declarations import, its domain's mod.modal, and theirs in turn),
// and the bodies of the functions it reaches. A body is read when checking may run it while
// compiling, specialize it, or infer from it what it can raise or stop with (study §2.1: with
// declarations only, a body edit hid a division by zero). So a file's entry holds
//
//   key(file)  = hash(version, flags, target, the file, decls(each file it depends on))
//   reach(file) = (file, function, hash of its body) for every function of another file that its
//                bodies, or the module-level values of a file it depends on, reach by calls
//
// decls() is a Merkle tree over the imports, with the text of the deferred bodies left out (files
// that import one another in a cycle: one node). The calls are what the checker saw each body
// name (cache_note_body, cache_note_unit); a file skipped in a run keeps the calls written in its
// entry, so the walk goes on through it. A file is skipped when its key is the same and every body
// of its reach is: editing a body that no client reaches leaves the clients in the cache (study
// §3.3). A function's identity is its declaration's node in its file: the declarations of a file
// parse to the same nodes while their text is the same, which the key checks first.
//
// A file whose text says `import` in a body, or that depends on one, may depend on files no
// declaration names: it is never cached. Only clean results are kept (a file with errors is
// always checked, so they are printed). The cache of a program is one file: one open and read.
#define _XOPEN_SOURCE 700
#include "v2/compiler/cx.h"
#include "v2/compiler/ast/visitor.h"
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#define CACHE_MAGIC 0x35454843444f4dull // "MODCHE5": reach by function bodies (F1)

// Node ids are below 2^32: these name the other two kinds of node of the graph of calls.
#define ID_MODULE (1ull << 40) // a file's module-level values and one-line bodies
#define ID_WHOLE (1ull << 41)  // all of a file (a function with no stable identity is in it)
#define ID_GENERIC (1ull << 42) // with a declaration's node: a generic function (see expand)

typedef struct
{
    uint64_t path; // hash of the canonical path
    uint64_t key;
    uint32_t names, calls; // what checking it added to the counters of the ok line
    uint32_t nedges, nreach;
} CacheHead; // as written

typedef struct
{
    uint64_t from_path, from_id; // a node of the entry's file, or a generic function its checking
                                 // specialized (whose calls depend on the types it was given)
    uint64_t to_path, to_id;     // a node of any file
} CacheEdge;

typedef struct
{
    uint64_t path, id, hash;
} CacheReach;

typedef struct
{
    CacheHead h;
    size_t edge_at, reach_at; // in the loaded rows, or in the fresh ones when fresh
    uint8_t fresh;            // recorded in this run
} CacheEntry;

// An entry per file a build loads, as many as it has (grown).
static CacheEntry *entries;
static size_t nentries, entries_cap;
static CacheEdge *ld_edges, *fr_edges;
static CacheReach *ld_reach, *fr_reach;
static size_t ld_nedges, ld_nreach, fr_nedges, fr_edges_cap, fr_nreach, fr_reach_cap;
// The entries by path hash: open addressing, 1 + an index in entries (0: empty), a power of two at
// least twice their count. A search per file walked them all: a warm build of U files did U²
// compares (study §3.3).
static uint32_t *entry_index;
static size_t entry_index_cap;
static size_t indexed; // entries[0 .. indexed) are in it; find_entry adds the rest (cache_record)
static int changed;
static char cache_path[PATH_MAX], cache_dir[PATH_MAX];
// The cache's size: when its files are over it, those used longest ago go (F4).
#define CACHE_MAX_BYTES (50ull << 20)
static void entries_room(size_t n);
static CacheEntry *find_entry(uint64_t path);

// What this run's checking named: (file, node) -> function, in the order seen.
typedef struct
{
    uint32_t unit;  // the node that names
    uint64_t id;
    SymId to;       // the function named
    uint32_t maker; // the file being checked when it was seen
} NotePair;
static uint32_t maker = UINT32_MAX; // (cache_note_begin)
static NotePair *notes;
static size_t nnotes, notes_cap;
static uint8_t *unit_checked; // per unit: checked in this run (its calls are the notes)
static size_t unit_checked_cap;

// 8 bytes at a time with multiply-mix steps; enough for detecting changes (not cryptographic).
uint64_t hash_bytes(const void *data, size_t len, uint64_t seed)
{
    const unsigned char *p = (const unsigned char *)data;
    uint64_t h = seed ^ (len * 0x9E3779B97F4A7C15ull);
    while (len >= 8)
    {
        uint64_t w;
        memcpy(&w, p, 8);
        h = (h ^ (w * 0xBF58476D1CE4E5B9ull)) * 0x94D049BB133111EBull;
        h ^= h >> 31;
        p += 8;
        len -= 8;
    }
    uint64_t w = 0;
    memcpy(&w, p, len);
    h = (h ^ (w * 0xBF58476D1CE4E5B9ull)) * 0x94D049BB133111EBull;
    h ^= h >> 29;
    h *= 0xFF51AFD7ED558CCDull;
    return h ^ (h >> 32);
}

// A path as the cache names it, without where the project or the std is (F3: a project moved
// with its cache keeps it): under the working directory, from there; under the std, from there;
// anything else as it is.
static uint64_t relative_hash(const char *canon, uint64_t seed)
{
    static char cwd[PATH_MAX], std[PATH_MAX];
    static size_t cwd_len, std_len;
    static int ready;
    if (!ready)
    {
        ready = 1;
        cwd_len = getcwd(cwd, sizeof(cwd)) ? strlen(cwd) : 0;
        std_len = opt.std_dir && realpath(opt.std_dir, std) ? strlen(std) : 0;
    }
    size_t n = strlen(canon);
    if (std_len && n > std_len && memcmp(canon, std, std_len) == 0 && canon[std_len] == '/')
    {
        return hash_bytes(canon + std_len, n - std_len, seed ^ 0x5354); // "ST"
    }
    if (cwd_len > 1 && n > cwd_len && memcmp(canon, cwd, cwd_len) == 0 && canon[cwd_len] == '/')
    {
        return hash_bytes(canon + cwd_len, n - cwd_len, seed ^ 0x5052); // "PR"
    }
    return hash_bytes(canon, n, seed);
}

void cache_unit_loaded(Unit *u)
{
    if (!opt.cache)
    {
        return;
    }
    u->src_hash = hash_bytes(u->src, u->len, 1);
    u->path_hash = relative_hash(u->canon, 3);
}

static uint64_t path_hash(const Unit *u)
{
    return u->path_hash; // (cache_unit_loaded)
}

// Per unit: the key of what it depends on (its own text included), and whether a body of it or
// of a file it depends on may import more (then it is not cached). Found for every unit loaded
// when a lookup first needs them, before any body is parsed (a parsed body brings its nodes, and
// the edges of a file must be those of its declarations); a unit a body brings in later gets its
// own when it is looked up, from the keys already found.
static uint64_t *dep_key;
static uint8_t *dep_taint;
static uint64_t *decl_hash; // the text without its deferred bodies
static uint32_t *decl_nodes; // the nodes of its declarations: ids below are functions' identities
static uint32_t dep_n, dep_cap;

// A file's text with its deferred bodies left out (each a TOK_BODY token): what its declarations
// say. Hashed piece by piece between the bodies.
static uint64_t text_without_bodies(const Unit *u)
{
    uint64_t h = 11;
    const char *from = u->src, *end = u->src + u->len;
    for (size_t i = 0; i < u->tokens.size; i++)
    {
        const Token *t = &u->tokens.data[i];
        if (t->kind != TOK_BODY)
        {
            continue;
        }
        const char *at = TSTART(t);
        if (at >= from && at <= end)
        {
            h = hash_bytes(from, (size_t)(at - from), h);
            from = at + t->len;
        }
    }
    return hash_bytes(from, from <= end ? (size_t)(end - from) : 0, h);
}

static uint64_t unit_term(const Unit *v)
{
    return hash_bytes(&decl_hash[v->id], 8, path_hash(v));
}

// A set of keys hashed in any order: the sum of each one mixed (a sum keeps a key that comes
// twice, where a XOR would cancel it; sorting them cost more than the rest of the walk).
static uint64_t mix(uint64_t x)
{
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

static void *cache_grow(void *p, size_t bytes)
{
    p = realloc(p, bytes ? bytes : 1);
    if (!p)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    return p;
}

// The units [lo, n) depend on: each one's imports (an AST_IMPORT node holds 1 + its target) and
// its domain's mod.modal. As compressed rows: deps[at[i - lo] .. at[i - lo + 1]).
static uint32_t *dep_edges(uint32_t lo, uint32_t n, uint32_t **at_out)
{
    uint32_t *at = (uint32_t *)cache_grow(NULL, (size_t)(n - lo + 1) * sizeof(uint32_t));
    size_t cap = 1024, k = 0;
    uint32_t *deps = (uint32_t *)cache_grow(NULL, cap * sizeof(uint32_t));
    for (uint32_t i = lo; i < n; i++)
    {
        const Unit *u = &cx.units[i];
        at[i - lo] = (uint32_t)k;
        uint32_t manifest = cx.manifest_unit[u->domain];
        for (NodeId id = 1; id <= u->nodes.size; id++)
        {
            uint32_t to;
            if (id < u->nodes.size)
            {
                const AstNode *nd = NODE(u, id);
                if (nd->kind != AST_IMPORT || !nd->a)
                {
                    continue;
                }
                to = nd->a - 1;
            }
            else if (manifest)
            {
                to = manifest - 1;
            }
            else
            {
                break;
            }
            if (to == i || to >= n)
            {
                continue;
            }
            if (k == cap)
            {
                cap *= 2;
                deps = (uint32_t *)cache_grow(deps, cap * sizeof(uint32_t));
            }
            deps[k++] = to;
        }
    }
    at[n - lo] = (uint32_t)k;
    *at_out = at;
    return deps;
}

// Keys for units [dep_n, cx.nunits): Tarjan's components, iterative, each finished after those it
// depends on. A unit below dep_n has its key already.
static void dep_keys(void)
{
    uint32_t lo = dep_n, n = cx.nunits;
    if (lo >= n)
    {
        return;
    }
    if (n > dep_cap)
    {
        dep_cap = n * 2;
        dep_key = (uint64_t *)cache_grow(dep_key, dep_cap * sizeof(uint64_t));
        dep_taint = (uint8_t *)cache_grow(dep_taint, dep_cap);
        decl_hash = (uint64_t *)cache_grow(decl_hash, dep_cap * sizeof(uint64_t));
        decl_nodes = (uint32_t *)cache_grow(decl_nodes, dep_cap * sizeof(uint32_t));
    }
    for (uint32_t i = lo; i < n; i++) // before any body of theirs is parsed
    {
        decl_hash[i] = text_without_bodies(&cx.units[i]);
        decl_nodes[i] = (uint32_t)cx.units[i].nodes.size;
    }
    uint32_t *at;
    uint32_t *deps = dep_edges(lo, n, &at);
    uint32_t m = n - lo;
    uint32_t *index = (uint32_t *)cache_grow(NULL, (size_t)m * sizeof(uint32_t)); // 0: not seen
    uint32_t *low = (uint32_t *)cache_grow(NULL, (size_t)m * sizeof(uint32_t));
    uint32_t *edge = (uint32_t *)cache_grow(NULL, (size_t)m * sizeof(uint32_t)); // next edge to walk
    uint32_t *calls = (uint32_t *)cache_grow(NULL, (size_t)m * sizeof(uint32_t)); // the walk
    uint32_t *stack = (uint32_t *)cache_grow(NULL, (size_t)m * sizeof(uint32_t)); // Tarjan's stack
    uint8_t *on = (uint8_t *)cache_grow(NULL, m);
    memset(index, 0, (size_t)m * sizeof(uint32_t));
    memset(on, 0, m);
    uint32_t next = 1, sp = 0;
    for (uint32_t root = 0; root < m; root++)
    {
        if (index[root])
        {
            continue;
        }
        uint32_t depth = 0;
        calls[depth++] = root;
        index[root] = low[root] = next++;
        edge[root] = at[root];
        stack[sp++] = root;
        on[root] = 1;
        while (depth)
        {
            uint32_t v = calls[depth - 1];
            if (edge[v] < at[v + 1])
            {
                uint32_t w = deps[edge[v]++];
                if (w < lo)
                {
                    continue; // a key already found
                }
                w -= lo;
                if (!index[w])
                {
                    index[w] = low[w] = next++;
                    edge[w] = at[w];
                    stack[sp++] = w;
                    on[w] = 1;
                    calls[depth++] = w;
                }
                else if (on[w] && index[w] < low[v])
                {
                    low[v] = index[w];
                }
                continue;
            }
            depth--;
            if (depth && low[v] < low[calls[depth - 1]])
            {
                low[calls[depth - 1]] = low[v];
            }
            if (low[v] != index[v])
            {
                continue;
            }
            // v heads a component: its members are on the stack down to v
            uint32_t first = sp;
            do
            {
                first--;
            } while (stack[first] != v);
            uint64_t terms = 0, outs = 0, counts[2] = {0, 0};
            uint8_t taint = 0;
            for (uint32_t s = first; s < sp; s++)
            {
                uint32_t x = stack[s];
                const Unit *u = &cx.units[x + lo];
                terms += mix(unit_term(u));
                counts[0]++;
                taint |= (uint8_t)module_body_imports(u);
                for (uint32_t e = at[x]; e < at[x + 1]; e++)
                {
                    uint32_t w = deps[e];
                    int inside = w >= lo && on[w - lo] && index[w - lo] >= index[v];
                    if (inside)
                    {
                        continue;
                    }
                    outs += mix(dep_key[w]); // finished: a component it depends on
                    counts[1]++;
                    taint |= dep_taint[w];
                }
            }
            uint64_t key = hash_bytes(counts, sizeof(counts), 5);
            key = hash_bytes(&terms, 8, key);
            key = hash_bytes(&outs, 8, key);
            for (uint32_t s = first; s < sp; s++)
            {
                on[stack[s]] = 0;
                dep_key[stack[s] + lo] = key;
                dep_taint[stack[s] + lo] = taint;
            }
            sp = first;
        }
    }
    free(deps);
    free(at);
    free(index);
    free(low);
    free(edge);
    free(calls);
    free(stack);
    free(on);
    dep_n = n;
}

// A file's key, or 0 when it is not cached (it or what it depends on imports in a body).
static uint64_t unit_key(const Unit *u)
{
    dep_keys();
    if (dep_taint[u->id])
    {
        return 0;
    }
    uint64_t key = hash_bytes(MODAL_VERSION, sizeof(MODAL_VERSION) - 1, u->src_hash); // its own text, all of it
    key = hash_bytes(&(uint32_t){opt.eager}, 4, key);
    const char *target = target_get()->name; // sizes and layouts: what comptime computes
    key = hash_bytes(target, strlen(target), key);
    key = hash_bytes(&dep_key[u->id], 8, key);
    key = hash_bytes(&u->inputs_hash, 8, key); // the files its embed(...) read, as they were
    // build.modal's settings bound what comptime computes. It is loaded before any lookup, so
    // it is looked for once.
    static uint8_t looked;
    static uint32_t build_unit; // + 1; 0: none
    for (uint32_t i = 0; !looked && i < cx.nunits; i++)
    {
        build_unit = cx.units[i].is_build && !build_unit ? i + 1 : build_unit;
    }
    looked = 1;
    if (build_unit)
    {
        key = hash_bytes(&cx.units[build_unit - 1].src_hash, 8, key);
    }
    return key ? key : 1;
}

// The cache's file of this program for one kind of product ("" for the checked files, ".code" for
// the machine code, F2): <dir>/<hash of the entry's path><kind>.cache. Creates the directory.
int cache_program_file(const char *entry, const char *kind, char *out, size_t n)
{
    const char *dir = getenv("MODAL_CACHE") ? getenv("MODAL_CACHE") : ".modal-cache";
    mkdir(dir, 0777); // fails harmlessly when it exists
    char abs[PATH_MAX];
    const char *name = realpath(entry, abs) ? abs : entry; // once per run, for the file name
    snprintf(cache_dir, sizeof(cache_dir), "%s", dir);
    int len = snprintf(out, n, "%s/%016llx%s.cache", dir,
                       (unsigned long long)relative_hash(name, 4), kind);
    return len > 0 && (size_t)len < n;
}

void cache_open(const char *entry)
{
    if (!opt.cache)
    {
        return;
    }
    dep_n = 0; // (the cache is opened once, before the compilation that uses it)
    if (!cache_program_file(entry, "", cache_path, sizeof(cache_path)))
    {
        cache_path[0] = 0;
        return;
    }

    nentries = indexed = 0;
    ld_nedges = ld_nreach = 0;
    if (entry_index)
    {
        memset(entry_index, 0, entry_index_cap * sizeof(uint32_t));
    }
    int fd = open(cache_path, O_RDONLY);
    if (fd < 0)
    {
        return;
    }
    futimens(fd, NULL); // used now: the last to go when the cache is over its size (F4)
    // magic, the number of entries, their heads, then every entry's edges, then every reach
    uint64_t head[2] = {0, 0};
    struct stat st;
    if (fstat(fd, &st) != 0 || read(fd, head, 16) != 16 || head[0] != CACHE_MAGIC ||
        head[1] > (uint64_t)st.st_size / sizeof(CacheHead))
    {
        close(fd);
        return;
    }
    size_t n = (size_t)head[1];
    CacheHead *heads = (CacheHead *)cache_grow(NULL, n * sizeof(CacheHead));
    size_t ne = 0, nr = 0;
    int ok = read(fd, heads, n * sizeof(CacheHead)) == (ssize_t)(n * sizeof(CacheHead));
    for (size_t k = 0; ok && k < n; k++)
    {
        ne += heads[k].nedges;
        nr += heads[k].nreach;
    }
    ok = ok && ne * sizeof(CacheEdge) + nr * sizeof(CacheReach) <= (size_t)st.st_size;
    if (ok)
    {
        ld_edges = (CacheEdge *)cache_grow(ld_edges, ne * sizeof(CacheEdge));
        ld_reach = (CacheReach *)cache_grow(ld_reach, nr * sizeof(CacheReach));
        ok = read(fd, ld_edges, ne * sizeof(CacheEdge)) == (ssize_t)(ne * sizeof(CacheEdge)) &&
             read(fd, ld_reach, nr * sizeof(CacheReach)) == (ssize_t)(nr * sizeof(CacheReach));
    }
    close(fd);
    if (!ok)
    {
        free(heads);
        return;
    }
    entries_room(n);
    size_t at_e = 0, at_r = 0;
    for (size_t k = 0; k < n; k++)
    {
        entries[k] = (CacheEntry){heads[k], at_e, at_r, 0};
        at_e += heads[k].nedges;
        at_r += heads[k].nreach;
    }
    nentries = n;
    ld_nedges = ne;
    ld_nreach = nr;
    free(heads);
}

static void entries_room(size_t n)
{
    if (n <= entries_cap)
    {
        return;
    }
    size_t cap = entries_cap ? entries_cap : 256;
    while (cap < n)
    {
        cap *= 2;
    }
    entries = (CacheEntry *)realloc(entries, cap * sizeof(CacheEntry));
    if (!entries)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    entries_cap = cap;
}

static uint32_t entry_slot(uint64_t path)
{
    return (uint32_t)(path * 0x9E3779B97F4A7C15ull >> 32) & (uint32_t)(entry_index_cap - 1);
}

static CacheEntry *find_entry(uint64_t path)
{
    if (2 * nentries >= entry_index_cap) // grown: every entry indexed again
    {
        size_t cap = entry_index_cap ? entry_index_cap : 1024;
        while (2 * nentries >= cap)
        {
            cap *= 2;
        }
        free(entry_index);
        entry_index = (uint32_t *)calloc(cap, sizeof(uint32_t));
        if (!entry_index)
        {
            fprintf(stderr, "fatal: out of memory\n");
            exit(2);
        }
        entry_index_cap = cap;
        indexed = 0;
    }
    for (; indexed < nentries; indexed++)
    {
        uint32_t h = entry_slot(entries[indexed].h.path);
        while (entry_index[h])
        {
            h = (h + 1) & (uint32_t)(entry_index_cap - 1);
        }
        entry_index[h] = (uint32_t)(indexed + 1);
    }
    uint32_t h = entry_slot(path);
    for (; entry_index[h]; h = (h + 1) & (uint32_t)(entry_index_cap - 1))
    {
        if (entries[entry_index[h] - 1].h.path == path)
        {
            return &entries[entry_index[h] - 1];
        }
    }
    return NULL;
}

// ---- the loaded files by path ------------------------------------------------------------------

static uint32_t *unit_index; // 1 + a unit, by path hash (open addressing)
static size_t unit_index_cap, unit_indexed;

static int unit_by_path(uint64_t path, uint32_t *out)
{
    if (2 * cx.nunits >= unit_index_cap)
    {
        size_t cap = unit_index_cap ? unit_index_cap : 256;
        while (2 * cx.nunits >= cap)
        {
            cap *= 2;
        }
        free(unit_index);
        unit_index = (uint32_t *)calloc(cap, sizeof(uint32_t));
        if (!unit_index)
        {
            fprintf(stderr, "fatal: out of memory\n");
            exit(2);
        }
        unit_index_cap = cap;
        unit_indexed = 0;
    }
    for (; unit_indexed < cx.nunits; unit_indexed++)
    {
        uint32_t h = (uint32_t)(cx.units[unit_indexed].path_hash * 0x9E3779B97F4A7C15ull >> 32) &
                     (uint32_t)(unit_index_cap - 1);
        while (unit_index[h])
        {
            h = (h + 1) & (uint32_t)(unit_index_cap - 1);
        }
        unit_index[h] = (uint32_t)(unit_indexed + 1);
    }
    uint32_t h = (uint32_t)(path * 0x9E3779B97F4A7C15ull >> 32) & (uint32_t)(unit_index_cap - 1);
    for (; unit_index[h]; h = (h + 1) & (uint32_t)(unit_index_cap - 1))
    {
        if (cx.units[unit_index[h] - 1].path_hash == path)
        {
            *out = unit_index[h] - 1;
            return 1;
        }
    }
    return 0;
}

// ---- functions: identity and body --------------------------------------------------------------

// A function as a node of the graph: its file, and its declaration's node there (ID_WHOLE when the
// declaration is not among the file's declarations: a literal inside a body).
static void fn_ident(SymId s, uint32_t *unit, uint64_t *id)
{
    s = sema_fn_origin(s);
    *unit = SYM(s)->unit;
    NodeId decl = SYM(s)->decl;
    *id = *unit < dep_n && decl && decl < decl_nodes[*unit] ? (uint64_t)decl : ID_WHOLE;
    if (*id != ID_WHOLE && SYM(s)->kind == SYM_METHOD && sema_is_generic(s))
    {
        *id |= ID_GENERIC;
    }
}

// The hash of a node's body as the file is now: a function's deferred body (TOK_BODY); 1 when its
// body is in its declaration (decls() covers it); the whole text for ID_WHOLE.
static uint64_t body_hash(const Unit *u, uint64_t id)
{
    id &= ~ID_GENERIC;
    if (id == ID_WHOLE)
    {
        return u->src_hash;
    }
    if (id == ID_MODULE)
    {
        return 1;
    }
    if (id >= u->nodes.size)
    {
        return 2; // (a node that is not there: never the hash recorded)
    }
    const AstNode *d = NODE(u, (NodeId)id);
    NodeId callable = d->kind == AST_DEFINE ? d->a : (NodeId)id;
    if (!callable || (NODE(u, callable)->kind != AST_METHOD_DECL && NODE(u, callable)->kind != AST_FN_LIT))
    {
        return 3;
    }
    NodeId sig = NODE(u, callable)->b;
    if (!sig || !(NODE(u, sig)->flags & AST_F_LAZY) || NODE(u, sig)->b >= u->tokens.size)
    {
        return 1;
    }
    const Token *t = TOK(u, NODE(u, sig)->b);
    return t->kind == TOK_BODY ? hash_bytes(TSTART(t), t->len, 9) : 4;
}

// ---- what checking names -----------------------------------------------------------------------

static void note(uint32_t unit, uint64_t id, SymId to)
{
    if (nnotes == notes_cap)
    {
        notes_cap = notes_cap ? notes_cap * 2 : 1024;
        notes = (NotePair *)cache_grow(notes, notes_cap * sizeof(NotePair));
    }
    notes[nnotes++] = (NotePair){unit, id, to, maker == UINT32_MAX ? unit : maker};
}

typedef struct
{
    uint32_t unit;
    uint64_t id;
} NoteCtx;

static int note_refs(Unit *u, NodeId id, uint32_t depth, void *ctx)
{
    (void)depth;
    const NoteCtx *nc = (const NoteCtx *)ctx;
    SymId s = u->refs ? u->refs[id] : 0;
    if (s && SYM(s)->kind == SYM_METHOD)
    {
        note(nc->unit, nc->id, s);
    }
    return VISIT_CONTINUE;
}

void cache_note_begin(Unit *u)
{
    maker = u ? u->id : UINT32_MAX;
}

void cache_note_body(Unit *u, NodeId body, SymId fn)
{
    if (!opt.cache || !body || dep_n <= u->id)
    {
        return;
    }
    NoteCtx nc;
    fn_ident(fn, &nc.unit, &nc.id);
    note(nc.unit, nc.id, 0); // seen: a body that names nothing is known too (to 0 goes nowhere)
    walk_ast_iterative(u, body, note_refs, &nc);
}

// fn calls `to` with no name in its text: a `[n]T` local's local_take and local_give (R58).
void cache_note_call(SymId fn, SymId to)
{
    if (!opt.cache || !fn || !to)
    {
        return;
    }
    uint32_t unit;
    uint64_t id;
    fn_ident(fn, &unit, &id);
    if (dep_n <= unit)
    {
        return;
    }
    note(unit, id, to);
}

void cache_note_unit(Unit *u)
{
    if (!opt.cache || dep_n <= u->id)
    {
        return;
    }
    if (u->generated && !strncmp(u->canon, "/(compiler)/typefn/", sizeof("/(compiler)/typefn/") - 1))
    {
        // `pair(u8)`'s struct: no bodies, and its text is the declaration `pair(T: type): struct
        // {...}`, in the key of every file that names it. Made when a body names it, so a warm
        // run, which skips that body, has not made it: a reach into it would never match.
        return;
    }
    if (u->id >= unit_checked_cap)
    {
        size_t cap = unit_checked_cap ? unit_checked_cap : 256;
        while (cap <= u->id)
        {
            cap *= 2;
        }
        unit_checked = (uint8_t *)cache_grow(unit_checked, cap);
        memset(unit_checked + unit_checked_cap, 0, cap - unit_checked_cap);
        unit_checked_cap = cap;
    }
    unit_checked[u->id] = 1;
    // its declarations as they are now (the bodies were given back): what module-level values
    // and one-line bodies name. A name bound to a function (`map := import(array).map`, `f :=
    // double`) runs nothing: only the values that compute do.
    NoteCtx nc = {u->id, ID_MODULE};
    if (!u->root || u->root >= u->nodes.size)
    {
        return;
    }
    for (NodeId d = NODE(u, u->root)->a; d; d = NEXT(u, d))
    {
        const AstNode *n = NODE(u, d);
        if (n->kind == AST_DEFINE && n->a &&
            (NODE(u, n->a)->kind == AST_IDENT || NODE(u, n->a)->kind == AST_SELECTOR))
        {
            continue;
        }
        walk_ast_iterative(u, d, note_refs, &nc);
    }
}

// ---- lookup and record -------------------------------------------------------------------------

int cache_lookup(Unit *u)
{
    if (!opt.cache)
    {
        return 0;
    }
    dep_keys(); // before any body is parsed, for every file: the notes use their declarations
    // A hit skips the bodies, and with them the facts --sig and --audit report (what a function
    // does, what it reaches): those runs check every body until the facts are kept in the cache.
    if (opt.kinds || opt.audit)
    {
        return 0;
    }
    uint64_t key = unit_key(u);
    const CacheEntry *e = key ? find_entry(path_hash(u)) : NULL;
    if (!e || e->h.key != key || e->fresh)
    {
        return 0;
    }
    for (size_t r = 0; r < e->h.nreach; r++) // every body it reached, as it was
    {
        const CacheReach *row = &ld_reach[e->reach_at + r];
        uint32_t w;
        // std/array.modal and std/bytes.modal are loaded when checking meets an array's method
        // or a []u8's stage, and std/local.modal a `[n]T` local (R58), which a skipped file does
        // not (study, I1): a reach into one of them loads that one here (a std file's path hash
        // is of its path inside std: relative_hash)
        if (!unit_by_path(row->path, &w))
        {
            static const char *const on_demand[] = {"array", "bytes", "local"};
            for (int k = 0; k < 3; k++)
            {
                char rel[32];
                int n = snprintf(rel, sizeof(rel), "/%s.modal", on_demand[k]);
                if (row->path == hash_bytes(rel, (size_t)n, 3 ^ 0x5354))
                {
                    module_std_file(on_demand[k]);
                }
            }
        }
        if (!unit_by_path(row->path, &w) || body_hash(&cx.units[w], row->id) != row->hash)
        {
            return 0;
        }
    }
    cx.names_resolved += e->h.names;
    cx.calls_resolved += e->h.calls;
    u->cached = 1;
    return 1;
}

void cache_record(Unit *u, uint32_t names, uint32_t calls)
{
    if (!opt.cache)
    {
        return;
    }
    uint64_t key = unit_key(u);
    if (!key)
    {
        return; // never looked up as unchanged: it may depend on files no declaration names
    }
    uint64_t path = path_hash(u);
    CacheEntry *e = find_entry(path);
    if (!e)
    {
        entries_room(nentries + 1);
        e = &entries[nentries++];
    }
    *e = (CacheEntry){{path, key, names, calls, 0, 0}, 0, 0, 1}; // its rows: at the save
    changed = 1;
}

// A file recorded as clean whose errors came at the end (a fork, an `if e` checked once every body
// was): its entry can never match, so it is checked, and its errors shown, again.
void cache_forget(const Unit *u)
{
    if (!opt.cache)
    {
        return;
    }
    CacheEntry *e = find_entry(path_hash(u));
    if (e && e->fresh)
    {
        e->h.key = 0; // (no key is 0: unit_key gives 0 for a file never looked up)
    }
}

// ---- the save: each recorded file's calls and reach --------------------------------------------

static int note_cmp(const void *a, const void *b)
{
    const NotePair *x = (const NotePair *)a, *y = (const NotePair *)b;
    if (x->unit != y->unit)
    {
        return x->unit < y->unit ? -1 : 1;
    }
    if (x->id != y->id)
    {
        return x->id < y->id ? -1 : 1;
    }
    if (x->to != y->to)
    {
        return x->to < y->to ? -1 : 1;
    }
    return x->maker < y->maker ? -1 : x->maker > y->maker;
}

// The notes by the file that made them: by_maker[maker_at[m] .. maker_at[m + 1]) (counting sort).
static uint32_t *by_maker, *maker_at;

// The graph's nodes reached so far, in a set: (unit, id) packed in two words.
typedef struct
{
    uint64_t *keys; // unit + 1 in the high bits of [0], id in [1]; 0: empty
    size_t cap, n;
} NodeSet;

static uint64_t node_mix(uint32_t unit, uint64_t id)
{
    return mix(((uint64_t)unit << 42) ^ id ^ 0x51ED27);
}

static int set_add(NodeSet *set, uint32_t unit, uint64_t id)
{
    if (2 * (set->n + 1) > set->cap)
    {
        NodeSet bigger = {NULL, set->cap ? set->cap * 2 : 256, 0};
        bigger.keys = (uint64_t *)calloc(bigger.cap * 2, sizeof(uint64_t));
        if (!bigger.keys)
        {
            fprintf(stderr, "fatal: out of memory\n");
            exit(2);
        }
        for (size_t i = 0; i < set->cap; i++)
        {
            if (set->keys[2 * i])
            {
                set_add(&bigger, (uint32_t)(set->keys[2 * i] - 1), set->keys[2 * i + 1]);
            }
        }
        free(set->keys);
        *set = bigger;
    }
    size_t h = node_mix(unit, id) & (set->cap - 1);
    for (; set->keys[2 * h]; h = (h + 1) & (set->cap - 1))
    {
        if (set->keys[2 * h] == (uint64_t)unit + 1 && set->keys[2 * h + 1] == id)
        {
            return 0;
        }
    }
    set->keys[2 * h] = (uint64_t)unit + 1;
    set->keys[2 * h + 1] = id;
    set->n++;
    return 1;
}

typedef struct
{
    uint32_t unit;
    uint64_t id;
} GNode;

static GNode *queue;
static size_t queue_cap;

static void push(NodeSet *seen, size_t *nq, uint32_t unit, uint64_t id)
{
    if (!set_add(seen, unit, id))
    {
        return;
    }
    if (*nq == queue_cap)
    {
        queue_cap = queue_cap ? queue_cap * 2 : 256;
        queue = (GNode *)cache_grow(queue, queue_cap * sizeof(GNode));
    }
    queue[(*nq)++] = (GNode){unit, id};
}

// The notes of `unit` from node `id`: their range in the sorted notes.
static size_t notes_from(uint32_t unit, uint64_t id, size_t *end)
{
    size_t lo = 0, hi = nnotes;
    while (lo < hi)
    {
        size_t mid = (lo + hi) / 2;
        if (notes[mid].unit < unit || (notes[mid].unit == unit && notes[mid].id < id))
        {
            lo = mid + 1;
        }
        else
        {
            hi = mid;
        }
    }
    size_t e = lo;
    while (e < nnotes && notes[e].unit == unit && notes[e].id == id)
    {
        e++;
    }
    *end = e;
    return lo;
}

static void fresh_reach(uint64_t path, uint64_t id, uint64_t hash)
{
    if (fr_nreach == fr_reach_cap)
    {
        fr_reach_cap = fr_reach_cap ? fr_reach_cap * 2 : 1024;
        fr_reach = (CacheReach *)cache_grow(fr_reach, fr_reach_cap * sizeof(CacheReach));
    }
    fr_reach[fr_nreach++] = (CacheReach){path, id, hash};
}

static void fresh_edge(uint64_t from_path, uint64_t from, uint64_t to_path, uint64_t to_id)
{
    if (fr_nedges == fr_edges_cap)
    {
        fr_edges_cap = fr_edges_cap ? fr_edges_cap * 2 : 1024;
        fr_edges = (CacheEdge *)cache_grow(fr_edges, fr_edges_cap * sizeof(CacheEdge));
    }
    fr_edges[fr_nedges++] = (CacheEdge){from_path, from, to_path, to_id};
}

// The loaded edges by the node they leave: indices into ld_edges, sorted by (from_path, from_id).
static uint32_t *ld_from;
static size_t ld_from_n;

static int from_cmp(const void *a, const void *b)
{
    const CacheEdge *x = &ld_edges[*(const uint32_t *)a], *y = &ld_edges[*(const uint32_t *)b];
    if (x->from_path != y->from_path)
    {
        return x->from_path < y->from_path ? -1 : 1;
    }
    return x->from_id < y->from_id ? -1 : x->from_id > y->from_id ? 1 : 0;
}

// The loaded edges that leave (path, id) (id ID_WHOLE: any node of the file): [*lo, *hi) in ld_from.
static void loaded_from(uint64_t path, uint64_t id, size_t *lo_out, size_t *hi_out)
{
    if (ld_from_n != ld_nedges)
    {
        ld_from = (uint32_t *)cache_grow(ld_from, (ld_nedges + 1) * sizeof(uint32_t));
        for (size_t k = 0; k < ld_nedges; k++)
        {
            ld_from[k] = (uint32_t)k;
        }
        if (ld_nedges)
        {
            qsort(ld_from, ld_nedges, sizeof(uint32_t), from_cmp);
        }
        ld_from_n = ld_nedges;
    }
    int whole = id == ID_WHOLE;
    size_t lo = 0, hi = ld_nedges;
    while (lo < hi) // the first at or after (path, id) (or (path, anything))
    {
        size_t mid = (lo + hi) / 2;
        const CacheEdge *e = &ld_edges[ld_from[mid]];
        if (e->from_path < path || (e->from_path == path && !whole && e->from_id < id))
        {
            lo = mid + 1;
        }
        else
        {
            hi = mid;
        }
    }
    size_t end = lo;
    while (end < ld_nedges && ld_edges[ld_from[end]].from_path == path &&
           (whole || ld_edges[ld_from[end]].from_id == id))
    {
        end++;
    }
    *lo_out = lo;
    *hi_out = end;
}

static void import_closure(uint32_t from, NodeSet *seen, size_t *nq, uint64_t as);

// Where the walk goes from node (unit, id): what this run's checking saw it name, and what the
// loaded entries kept. A file checked in this run was seen whole: its notes are all. A file
// skipped keeps its calls in its entry (with no entry: reached whole). A generic function is
// checked only as its specializations, where they are made: its calls are those this run's
// specializations saw and those the entries of the files that made earlier ones kept (a file
// whose checking made one keeps the calls it saw; it is checked again when the generic's body
// changes, as it reaches it). Known nowhere, a generic brings its file and its imports whole.
static void expand(NodeSet *seen, size_t *nq, uint32_t unit, uint64_t id)
{
    size_t end, k = id == ID_WHOLE ? notes_from(unit, 0, &end) : notes_from(unit, id, &end);
    int known = 0;
    for (; k < nnotes && notes[k].unit == unit && (id == ID_WHOLE || k < end); k++)
    {
        known = 1;
        if (!notes[k].to)
        {
            continue;
        }
        uint32_t w;
        uint64_t to;
        fn_ident(notes[k].to, &w, &to);
        push(seen, nq, w, to);
    }
    int generic = id != ID_WHOLE && (id & ID_GENERIC);
    int checked = unit < unit_checked_cap && unit_checked[unit];
    if (checked && !generic)
    {
        return;
    }
    size_t lo, hi;
    loaded_from(cx.units[unit].path_hash, id, &lo, &hi);
    for (size_t r = lo; r < hi; r++)
    {
        const CacheEdge *edge = &ld_edges[ld_from[r]];
        uint32_t w;
        known = 1;
        if (edge->to_id && unit_by_path(edge->to_path, &w))
        {
            push(seen, nq, w, edge->to_id);
        }
    }
    if (generic && !known)
    {
        import_closure(unit, seen, nq, ID_WHOLE);
        return;
    }
    const CacheEntry *e = checked ? NULL : find_entry(cx.units[unit].path_hash);
    if (!checked && (!e || e->fresh))
    {
        push(seen, nq, unit, ID_WHOLE);
    }
}

// The files a file depends on through its declarations, itself included: imports, mod.modal.
static void import_closure(uint32_t from, NodeSet *seen, size_t *nq, uint64_t as)
{
    // its own walk over files (the nodes may be in `seen` already, from another way in)
    static uint32_t *todo, *mark, stamp;
    static size_t cap;
    if (cx.nunits > cap)
    {
        cap = cx.nunits * 2;
        todo = (uint32_t *)cache_grow(todo, cap * sizeof(uint32_t));
        mark = (uint32_t *)cache_grow(mark, cap * sizeof(uint32_t));
        memset(mark, 0, cap * sizeof(uint32_t));
        stamp = 0;
    }
    stamp++;
    size_t n = 0;
    todo[n++] = from;
    mark[from] = stamp;
    for (size_t q = 0; q < n; q++)
    {
        uint32_t x = todo[q];
        const Unit *u = &cx.units[x];
        push(seen, nq, x, as);
        uint32_t manifest = cx.manifest_unit[u->domain];
        if (manifest && manifest - 1 < cx.nunits && mark[manifest - 1] != stamp)
        {
            mark[manifest - 1] = stamp;
            todo[n++] = manifest - 1;
        }
        uint32_t nn = x < dep_n ? decl_nodes[x] : (uint32_t)u->nodes.size;
        for (NodeId id = 1; id < nn && id < u->nodes.size; id++)
        {
            const AstNode *nd = NODE(u, id);
            if (nd->kind == AST_IMPORT && nd->a && nd->a - 1 < cx.nunits && mark[nd->a - 1] != stamp)
            {
                mark[nd->a - 1] = stamp;
                todo[n++] = nd->a - 1;
            }
        }
    }
}

static void reach_of(uint32_t x, CacheEntry *e)
{
    static NodeSet seen;
    if (seen.keys)
    {
        memset(seen.keys, 0, seen.cap * 2 * sizeof(uint64_t));
        seen.n = 0;
    }
    size_t nq = 0;
    import_closure(x, &seen, &nq, ID_MODULE); // the module-level values of what it depends on
    size_t k0, end;
    for (k0 = notes_from(x, 0, &end); k0 < nnotes && notes[k0].unit == x; k0++)
    {
        push(&seen, &nq, x, notes[k0].id); // each body of its own that named something
    }
    e->reach_at = fr_nreach;
    for (size_t q = 0; q < nq; q++)
    {
        GNode g = queue[q];
        expand(&seen, &nq, g.unit, g.id);
        if (g.unit != x && g.id != ID_MODULE)
        {
            fresh_reach(cx.units[g.unit].path_hash, g.id, body_hash(&cx.units[g.unit], g.id));
        }
    }
    e->h.nreach = (uint32_t)(fr_nreach - e->reach_at);
    // the calls its checking saw (its own bodies', and those of the generics it specialized), for
    // the files that reach them while it is skipped
    e->edge_at = fr_nedges;
    for (size_t m = maker_at[x]; m < maker_at[x + 1]; m++)
    {
        size_t k = by_maker[m];
        if (!notes[k].to)
        {
            fresh_edge(cx.units[notes[k].unit].path_hash, notes[k].id, 0, 0); // seen, names nothing
            continue;
        }
        uint32_t w;
        uint64_t to;
        fn_ident(notes[k].to, &w, &to);
        fresh_edge(cx.units[notes[k].unit].path_hash, notes[k].id, cx.units[w].path_hash, to);
    }
    e->h.nedges = (uint32_t)(fr_nedges - e->edge_at);
}

typedef struct
{
    char name[64];
    off_t size;
    struct timespec used;
} CacheFile;

static int older_first(const void *a, const void *b)
{
    const CacheFile *x = (const CacheFile *)a, *y = (const CacheFile *)b;
    if (x->used.tv_sec != y->used.tv_sec)
    {
        return x->used.tv_sec < y->used.tv_sec ? -1 : 1;
    }
    return x->used.tv_nsec < y->used.tv_nsec ? -1 : x->used.tv_nsec > y->used.tv_nsec;
}

// The cache's files over CACHE_MAX_BYTES: the ones used longest ago go, never this program's
// (`mine`: the name of one of its files; they share the hash that starts it).
void cache_evict(const char *mine_path)
{
    DIR *d = opendir(cache_dir);
    if (!d)
    {
        return;
    }
    CacheFile *files = NULL;
    size_t n = 0, cap = 0;
    unsigned long long total = 0;
    const char *mine = strrchr(mine_path, '/') ? strrchr(mine_path, '/') + 1 : mine_path;
    struct dirent *de;
    while ((de = readdir(d)))
    {
        size_t len = strlen(de->d_name);
        if (len < 7 || len >= 64 || strcmp(de->d_name + len - 6, ".cache") != 0)
        {
            continue;
        }
        char path[PATH_MAX + 80];
        struct stat st;
        snprintf(path, sizeof(path), "%s/%s", cache_dir, de->d_name);
        if (stat(path, &st) != 0)
        {
            continue;
        }
        total += (unsigned long long)st.st_size;
        if (strncmp(de->d_name, mine, 16) == 0)
        {
            continue;
        }
        if (n == cap)
        {
            cap = cap ? cap * 2 : 64;
            files = (CacheFile *)cache_grow(files, cap * sizeof(CacheFile));
        }
        snprintf(files[n].name, sizeof(files[n].name), "%s", de->d_name);
        files[n].size = st.st_size;
        files[n].used = st.st_mtim;
        n++;
    }
    closedir(d);
    if (total > CACHE_MAX_BYTES && n)
    {
        qsort(files, n, sizeof(CacheFile), older_first);
        for (size_t k = 0; k < n && total > CACHE_MAX_BYTES; k++)
        {
            char path[PATH_MAX + 80];
            snprintf(path, sizeof(path), "%s/%s", cache_dir, files[k].name);
            if (remove(path) == 0)
            {
                total -= (unsigned long long)files[k].size;
            }
        }
    }
    free(files);
}

void cache_save(void)
{
    if (!opt.cache || !changed || !cache_path[0])
    {
        return;
    }
    if (nnotes)
    {
        qsort(notes, nnotes, sizeof(NotePair), note_cmp);
        size_t kept = 1; // each (node, function, maker) once: a body names print many times
        for (size_t k = 1; k < nnotes; k++)
        {
            if (note_cmp(&notes[k], &notes[kept - 1]) != 0)
            {
                notes[kept++] = notes[k];
            }
        }
        nnotes = kept;
    }
    by_maker = (uint32_t *)cache_grow(by_maker, (nnotes + 1) * sizeof(uint32_t));
    maker_at = (uint32_t *)cache_grow(maker_at, ((size_t)cx.nunits + 2) * sizeof(uint32_t));
    memset(maker_at, 0, ((size_t)cx.nunits + 2) * sizeof(uint32_t));
    for (size_t k = 0; k < nnotes; k++)
    {
        maker_at[notes[k].maker + 1]++;
    }
    for (uint32_t m = 0; m < cx.nunits; m++)
    {
        maker_at[m + 1] += maker_at[m];
    }
    for (size_t k = 0; k < nnotes; k++)
    {
        by_maker[maker_at[notes[k].maker]++] = (uint32_t)k;
    }
    for (uint32_t m = cx.nunits; m > 0; m--) // the cursors ran to the next start: back by one
    {
        maker_at[m] = maker_at[m - 1];
    }
    maker_at[0] = 0;
    fr_nedges = fr_nreach = 0;
    for (size_t k = 0; k < nentries; k++)
    {
        uint32_t x;
        if (entries[k].fresh && unit_by_path(entries[k].h.path, &x))
        {
            reach_of(x, &entries[k]);
        }
    }
    size_t kept = 0; // then, without the files this program no longer loads
    for (size_t k = 0; k < nentries; k++)
    {
        uint32_t x;
        if (unit_by_path(entries[k].h.path, &x))
        {
            entries[kept++] = entries[k];
        }
    }
    nentries = kept;
    indexed = 0;
    if (entry_index)
    {
        memset(entry_index, 0, entry_index_cap * sizeof(uint32_t));
    }
    // Written aside and renamed over: a run that stops halfway never leaves a torn cache.
    char tmp[PATH_MAX + 16];
    snprintf(tmp, sizeof(tmp), "%s.%ld", cache_path, (long)getpid());
    FILE *f = fopen(tmp, "wb");
    if (!f)
    {
        return;
    }
    uint64_t head[2] = {CACHE_MAGIC, nentries};
    int ok = fwrite(head, 16, 1, f) == 1;
    for (size_t k = 0; ok && k < nentries; k++)
    {
        ok = fwrite(&entries[k].h, sizeof(CacheHead), 1, f) == 1;
    }
    for (size_t k = 0; ok && k < nentries; k++)
    {
        const CacheEntry *e = &entries[k];
        const CacheEdge *rows = e->fresh ? fr_edges : ld_edges;
        ok = !e->h.nedges || fwrite(rows + e->edge_at, sizeof(CacheEdge), e->h.nedges, f) == e->h.nedges;
    }
    for (size_t k = 0; ok && k < nentries; k++)
    {
        const CacheEntry *e = &entries[k];
        const CacheReach *rows = e->fresh ? fr_reach : ld_reach;
        ok = !e->h.nreach || fwrite(rows + e->reach_at, sizeof(CacheReach), e->h.nreach, f) == e->h.nreach;
    }
    ok = fclose(f) == 0 && ok;
    if (!ok || rename(tmp, cache_path) != 0)
    {
        remove(tmp);
        return;
    }
    cache_evict(cache_path);
}
