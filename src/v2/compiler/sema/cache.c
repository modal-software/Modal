// cache.c (v2): skipping files that have not changed (Go's build cache, per file).
//
// Checking a file's bodies reads its own text and what it depends on: the files its declarations
// import, its domain's mod.modal, and what those depend on in turn. Their bodies too: checking
// may run them while compiling, inline or specialize them (study §2.1: with declarations only, a
// body edit hid a division by zero). So when none of them changed, checking again gives the same
// answer, and a check-only run can skip it: no body is scanned, parsed or checked.
//
//   key(file) = hash(version, flags, target, the file, key(each file it depends on))
//
// computed bottom-up as a Merkle tree (files that import one another in a cycle: one node, every
// text of the cycle in it), so an edit reaches exactly the files that depend on the edited one
// (study §3.3: the key covered every other file, and any edit missed them all). A file whose text
// says `import` in a body, or that depends on one, may depend on files no declaration names: it
// is never cached. Only clean results are kept (a file with errors is always checked, so they
// are printed). The cache of a program is one small file: one open and read per run.
#define _XOPEN_SOURCE 700
#include "v2/compiler/cx.h"
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CACHE_MAGIC 0x33454843444f4dull // "MODCHE3": keys cover what a file depends on

typedef struct
{
    uint64_t path; // hash of the canonical path
    uint64_t key;
    uint32_t names, calls; // what checking it added to the counters of the ok line
} CacheEntry;

// An entry per file a build loads, as many as it has (grown).
static CacheEntry *entries;
static size_t nentries, entries_cap;
// The entries by path hash: open addressing, 1 + an index in entries (0: empty), a power of two at
// least twice their count. A search per file walked them all: a warm build of U files did U²
// compares (study §3.3).
static uint32_t *entry_index;
static size_t entry_index_cap;
static size_t indexed; // entries[0 .. indexed) are in it; find_entry adds the rest (cache_record)
static int changed;
static char cache_path[PATH_MAX];
static void entries_room(size_t n);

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

void cache_unit_loaded(Unit *u)
{
    if (!cx.cache)
    {
        return;
    }
    u->src_hash = hash_bytes(u->src, u->len, 1);
    u->path_hash = hash_bytes(u->canon, strlen(u->canon), 3);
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
static uint32_t dep_n, dep_cap;

static uint64_t unit_term(const Unit *v)
{
    return hash_bytes(&v->src_hash, 8, path_hash(v));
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
    uint64_t key = hash_bytes(MODAL_VERSION, sizeof(MODAL_VERSION) - 1, u->src_hash);
    key = hash_bytes(&(uint32_t){cx.eager}, 4, key);
    const char *target = target_get()->name; // sizes and layouts: what comptime computes
    key = hash_bytes(target, strlen(target), key);
    key = hash_bytes(&dep_key[u->id], 8, key);
    return key ? key : 1;
}

void cache_open(const char *entry)
{
    if (!cx.cache)
    {
        return;
    }
    const char *dir = getenv("MODAL_CACHE") ? getenv("MODAL_CACHE") : ".modal-cache";
    dep_n = 0; // (the cache is opened once, before the compilation that uses it)
    mkdir(dir, 0777); // fails harmlessly when it exists
    char abs[PATH_MAX];
    const char *name = realpath(entry, abs) ? abs : entry; // once per run, for the file name
    snprintf(cache_path, sizeof(cache_path), "%s/%016llx.cache", dir,
             (unsigned long long)hash_bytes(name, strlen(name), 4));

    nentries = indexed = 0;
    if (entry_index)
    {
        memset(entry_index, 0, entry_index_cap * sizeof(uint32_t));
    }
    int fd = open(cache_path, O_RDONLY);
    if (fd < 0)
    {
        return;
    }
    uint64_t magic = 0;
    struct stat st;
    if (fstat(fd, &st) == 0 && st.st_size > 8 && read(fd, &magic, 8) == 8 && magic == CACHE_MAGIC)
    {
        size_t n = (size_t)(st.st_size - 8) / sizeof(CacheEntry);
        entries_room(n);
        ssize_t got = read(fd, entries, n * sizeof(CacheEntry));
        nentries = got > 0 ? (size_t)got / sizeof(CacheEntry) : 0;
    }
    close(fd);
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
        uint32_t h = entry_slot(entries[indexed].path);
        while (entry_index[h])
        {
            h = (h + 1) & (uint32_t)(entry_index_cap - 1);
        }
        entry_index[h] = (uint32_t)(indexed + 1);
    }
    uint32_t h = entry_slot(path);
    for (; entry_index[h]; h = (h + 1) & (uint32_t)(entry_index_cap - 1))
    {
        if (entries[entry_index[h] - 1].path == path)
        {
            return &entries[entry_index[h] - 1];
        }
    }
    return NULL;
}

int cache_lookup(Unit *u)
{
    // A hit skips the bodies, and with them the facts --sig and --audit report (what a function
    // does, what it reaches): those runs check every body until the facts are kept in the cache.
    if (!cx.cache || cx.kinds || cx.audit)
    {
        return 0;
    }
    uint64_t key = unit_key(u);
    const CacheEntry *e = key ? find_entry(path_hash(u)) : NULL;
    if (!e || e->key != key)
    {
        return 0;
    }
    cx.names_resolved += e->names;
    cx.calls_resolved += e->calls;
    u->cached = 1;
    return 1;
}

void cache_record(Unit *u, uint32_t names, uint32_t calls)
{
    if (!cx.cache)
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
    *e = (CacheEntry){path, key, names, calls};
    changed = 1;
}

void cache_save(void)
{
    if (!cx.cache || !changed || !cache_path[0])
    {
        return;
    }
    // Written aside and renamed over: a run that stops halfway never leaves a torn cache.
    char tmp[PATH_MAX + 16];
    snprintf(tmp, sizeof(tmp), "%s.%ld", cache_path, (long)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
    {
        return;
    }
    uint64_t magic = CACHE_MAGIC;
    size_t bytes = nentries * sizeof(CacheEntry);
    int ok = write(fd, &magic, 8) == 8 && write(fd, entries, bytes) == (ssize_t)bytes;
    close(fd);
    if (!ok || rename(tmp, cache_path) != 0)
    {
        remove(tmp);
    }
}
