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
#include "v2/compiler/mir/mir.h"
#include "v2/compiler/sema/pack.h"
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define CACHE_MAGIC 0x44454843444f4dull // "MODCHED": packed (pack.c), with one sum for the file

// Node ids are below 2^32: these name the other two kinds of node of the graph of calls.
#define ID_MODULE (1ull << 40) // a file's module-level values and one-line bodies
// A product that is a module-level value (comptime(declaration), F1): its declaration's node with
// this bit. Its key is its file's module node's (what the module level reaches) and the node.
#define ID_COMPTIME (1ull << 43)
#define ID_SPEC (1ull << 63) // a hash: of a specialization, a literal or a made struct (hash_id)
#define ID_WHOLE (1ull << 41)  // all of a file (a function with no stable identity is in it)
#define ID_FACE (1ull << 44)   // what a file declares (a method looked for in one of std's: found there or not)
#define ID_GENERIC (1ull << 42) // with a declaration's node: a generic function (see expand)

typedef struct
{
    uint64_t path; // hash of the canonical path
    uint64_t key;
    uint32_t names, calls; // what checking it added to the counters of the ok line
    uint32_t nedges, nreach;
    uint64_t nout[CACHE_PHASES]; // bytes in each phase, contiguous after the reach rows
    uint64_t ncards;             // and the words of its functions' cards (check.c), after those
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
    size_t out_at[CACHE_PHASES], cards_at;
    uint8_t fresh;            // recorded in this run
} CacheEntry;

// An entry per file a build loads, as many as it has (grown).
static CacheEntry *entries;
static size_t nentries, entries_cap;
static CacheEdge *ld_edges, *fr_edges;
static CacheReach *ld_reach, *fr_reach;
static size_t ld_nedges, ld_nreach, fr_nedges, fr_edges_cap, fr_nreach, fr_reach_cap;
static char *ld_out, *fr_out;
static uint32_t *ld_cards, *fr_cards;
static size_t fr_ncards, fr_cards_cap;
static int need_cards; // a limit of build.modal holds functions to them (cache_need_cards)
static size_t fr_len, fr_cap;
static CachePhase phase;
static CacheEdge *ld_graph; // the calls the last build's checking saw (its graph), as read
static size_t ld_ngraph;
static uint8_t *ld_products; // as read: per product its head, refs and bytes (padded to 8)
static size_t ld_products_len;
static uint64_t ld_graph_sum; // graph_sum() of the build that wrote the graph, as read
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
static void products_parse(void);
static void products_write(void);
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
    if (!opt.cache && !opt.code_cache)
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
// Per unit, per declaration node: the hash of the deferred body of the function it declares (0:
// none), found before any body is parsed. A parsed body has no TOK_BODY left to hash: a product is
// looked up while its function's body is in memory (F2).
static uint64_t **body_hashes;
static size_t body_hashes_cap;
// Per unit, what its declarations import, once asked (unit_imports): how many, and their ids.
static uint32_t **import_rows;
static uint64_t deferred_body_hash(const Unit *u, NodeId id);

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

// What x's declarations import: how many, then their ids. Kept for a unit whose keys are made, as
// its declarations do not change after; good until the next call for any other.
static const uint32_t *unit_imports(uint32_t x)
{
    static uint32_t *row;
    static uint32_t cap;
    if (x < dep_n && import_rows[x])
    {
        return import_rows[x];
    }
    const Unit *u = &cx.units[x];
    uint32_t nn = x < dep_n ? decl_nodes[x] : (uint32_t)u->nodes.size, n = 0;
    for (NodeId id = 1; id < nn && id < u->nodes.size; id++)
    {
        const AstNode *nd = NODE(u, id);
        if (nd->kind == AST_IMPORT && nd->a && nd->a - 1 < cx.nunits)
        {
            if (++n >= cap)
            {
                cap = n * 2 + 16;
                row = (uint32_t *)cache_grow(row, cap * sizeof(uint32_t));
            }
            row[n] = nd->a - 1;
        }
    }
    if (!cap)
    {
        row = (uint32_t *)cache_grow(row, (cap = 16) * sizeof(uint32_t));
    }
    row[0] = n;
    if (x >= dep_n)
    {
        return row;
    }
    import_rows[x] = (uint32_t *)cache_grow(NULL, (n + 1) * sizeof(uint32_t));
    return (const uint32_t *)memcpy(import_rows[x], row, (n + 1) * sizeof(uint32_t));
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
        size_t had = body_hashes_cap;
        body_hashes = (uint64_t **)cache_grow(body_hashes, dep_cap * sizeof(uint64_t *));
        memset(body_hashes + had, 0, (dep_cap - had) * sizeof(uint64_t *));
        import_rows = (uint32_t **)cache_grow(import_rows, dep_cap * sizeof(uint32_t *));
        memset(import_rows + had, 0, (dep_cap - had) * sizeof(uint32_t *));
        body_hashes_cap = dep_cap;
    }
    for (uint32_t i = lo; i < n; i++) // before any body of theirs is parsed
    {
        decl_hash[i] = text_without_bodies(&cx.units[i]);
        decl_nodes[i] = (uint32_t)cx.units[i].nodes.size;
        free(body_hashes[i]); // (a program compiled again: cache_restart)
        body_hashes[i] = NULL;
        free(import_rows[i]);
        import_rows[i] = NULL;
        if (!opt.code_cache) // (only products need them)
        {
            continue;
        }
        body_hashes[i] = (uint64_t *)calloc((size_t)decl_nodes[i] + 1, sizeof(uint64_t));
        for (NodeId id = 1; id < decl_nodes[i]; id++)
        {
            body_hashes[i][id] = deferred_body_hash(&cx.units[i], id);
        }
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
// build.modal and the files it imports, by their text: its settings bound what is computed while
// compiling, and the program's stack, and a function of any of them may compute a setting. It is loaded
// before any lookup, so this is found once. 0: one of them may import more, so it is not known.
static int build_term(uint64_t *term)
{
    static uint8_t looked, known;
    static uint64_t sum;
    if (!looked)
    {
        looked = known = 1;
        uint32_t *todo = (uint32_t *)cache_grow(NULL, ((size_t)cx.nunits + 1) * sizeof(uint32_t)), n = 0;
        uint8_t *seen = (uint8_t *)cache_grow(NULL, (size_t)cx.nunits + 1);
        memset(seen, 0, (size_t)cx.nunits + 1);
        for (uint32_t i = 0; i < cx.nunits && !n; i++)
        {
            if (cx.units[i].is_build)
            {
                seen[i] = 1;
                todo[n++] = i;
            }
        }
        for (uint32_t q = 0; q < n; q++)
        {
            const Unit *u = &cx.units[todo[q]];
            uint64_t file[3] = {u->path_hash, u->src_hash, u->inputs_hash};
            sum += hash_bytes(file, sizeof(file), 0xB17D);
            known &= !dep_taint[todo[q]];
            for (NodeId id = 1; id < decl_nodes[todo[q]] && id < u->nodes.size; id++)
            {
                const AstNode *nd = NODE(u, id);
                if (nd->kind == AST_IMPORT && nd->a && nd->a - 1 < cx.nunits && !seen[nd->a - 1])
                {
                    seen[nd->a - 1] = 1;
                    todo[n++] = nd->a - 1;
                }
            }
        }
        free(todo);
        free(seen);
    }
    *term = sum;
    return known;
}

// This build of the compiler: its version and when it was compiled, and its executable as the
// system has it (two builds in the same second, or an executable copied over another, differ in
// size, date or file). In every key: what a file's checking found, a product and the whole program.
static const char *compiler_path; // argv[0], where there is no /proc/self/exe (cache_compiler)
void cache_compiler(const char *argv0)
{
    compiler_path = argv0;
}

static uint64_t compiler_term(void)
{
    static uint64_t h;
    if (!h)
    {
        static const char stamp[] = MODAL_VERSION " " __DATE__ " " __TIME__;
        h = hash_bytes(stamp, sizeof(stamp) - 1, 0x53543033); // "ST03"
        struct stat st;
        if (stat("/proc/self/exe", &st) == 0 || (compiler_path && stat(compiler_path, &st) == 0))
        {
            uint64_t id[4] = {(uint64_t)st.st_size, (uint64_t)st.st_mtime, (uint64_t)st.st_ino, (uint64_t)st.st_dev};
            h = hash_bytes(id, sizeof(id), h);
        }
        h = h ? h : 1;
    }
    return h;
}

static uint64_t unit_key(const Unit *u)
{
    dep_keys();
    if (dep_taint[u->id])
    {
        return 0;
    }
    uint64_t key = hash_bytes(&u->src_hash, 8, compiler_term()); // its own text, all of it
    key = hash_bytes(&(uint32_t){opt.eager}, 4, key);
    const char *target = target_get()->name; // sizes and layouts: what comptime computes
    key = hash_bytes(target, strlen(target), key);
    key = hash_bytes(&dep_key[u->id], 8, key);
    key = hash_bytes(&u->inputs_hash, 8, key); // the files its embed(...) read, as they were
    uint64_t build;
    if (!build_term(&build))
    {
        return 0;
    }
    key = hash_bytes(&build, 8, key);
    return key ? key : 1;
}

// The file: magic, how many bytes it holds, a sum of those written, and they in blocks, each packed
// (pack.c). The sum covers machine code that will run: a damaged file is not used at all, and its
// program is built as if it had none. Before the blocks, as it is, what the last build read
// (START-03, below): it is read alone.
#define BLOCK (256u << 10)
typedef struct
{
    uint64_t magic, len, sum, manifest;
} FileHead;
typedef struct
{
    uint32_t len, packed; // of one block: every one but the last holds BLOCK bytes
} BlockHead;

static uint8_t *ld_bytes; // what the file holds: the loaded rows point into it
static size_t ld_len, ld_at;
static uint8_t *ld_manifest; // what the last build read (START-03), as read
static size_t ld_manifest_len;
#define MANIFEST_MAX (16u << 20)

static int read_cache(int fd)
{
    struct stat st;
    FileHead h;
    ld_len = ld_at = 0;
    ld_manifest_len = 0;
    if (fstat(fd, &st) != 0 || st.st_size < (off_t)sizeof(h) || read(fd, &h, sizeof(h)) != sizeof(h) ||
        h.magic != CACHE_MAGIC || h.manifest > MANIFEST_MAX || h.manifest > (uint64_t)st.st_size - sizeof(h))
    {
        return 0;
    }
    ld_manifest = (uint8_t *)cache_grow(ld_manifest, (size_t)h.manifest + 1);
    if (read(fd, ld_manifest, (size_t)h.manifest) != (ssize_t)h.manifest)
    {
        return 0;
    }
    ld_manifest_len = (size_t)h.manifest;
    size_t n = (size_t)st.st_size - sizeof(h) - (size_t)h.manifest, at = 0, to = 0;
    uint8_t *packed = (uint8_t *)cache_grow(NULL, n);
    int ok = read(fd, packed, n) == (ssize_t)n && h.len / 256 <= n; // (no packing gives more)
    ld_len = ok ? (size_t)h.len : 0;
    ld_bytes = (uint8_t *)cache_grow(ld_bytes, ld_len);
    uint64_t sum = 0;
    while (ok && at < n)
    {
        BlockHead b;
        ok = n - at >= sizeof(b);
        if (ok)
        {
            memcpy(&b, packed + at, sizeof(b));
            at += sizeof(b);
            ok = b.packed <= n - at && b.len <= ld_len - to && unpack_bytes(packed + at, b.packed, ld_bytes + to, b.len);
        }
        if (ok)
        {
            sum = hash_bytes(packed + at, b.packed, hash_bytes(&b, sizeof(b), sum));
            at += b.packed;
            to += b.len;
        }
    }
    free(packed);
    return ok && to == ld_len && sum == h.sum;
}

// The next n bytes of the file, or NULL when it has fewer.
static void *take(size_t n)
{
    if (n > ld_len - ld_at)
    {
        return NULL;
    }
    ld_at += n;
    return ld_bytes + ld_at - n;
}

// A count, and as many rows of `size` bytes.
static void *take_rows(size_t size, uint64_t *n)
{
    const uint64_t *count = (const uint64_t *)take(8);
    *n = count ? *count : 0;
    return count && *n <= (ld_len - ld_at) / size ? take((size_t)*n * size) : NULL;
}

// Names the file of this program's cache; its folder.
static const char *name_cache(const char *entry)
{
    const char *dir = getenv("MODAL_CACHE") ? getenv("MODAL_CACHE") : ".modal-cache";
    char abs[PATH_MAX];
    const char *name = realpath(entry, abs) ? abs : entry; // once per run, for the file name
    snprintf(cache_dir, sizeof(cache_dir), "%s", dir);
    snprintf(cache_path, sizeof(cache_path), "%s/%016llx.cache", dir,
             (unsigned long long)relative_hash(name, 4));
    return dir;
}

static void open_cache(const char *entry)
{
    if (!opt.cache && !opt.code_cache)
    {
        return;
    }
    dep_n = 0; // (the cache is opened once, before the compilation that uses it)
    mkdir(name_cache(entry), 0777); // fails harmlessly when it exists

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
    int ok = read_cache(fd);
    close(fd);
    // the number of entries, their heads, then every entry's edges, then every reach
    uint64_t n = 0;
    CacheHead *heads = NULL;
    size_t ne = 0, nr = 0, no = 0, nc = 0;
    ok = ok && (heads = (CacheHead *)take_rows(sizeof(CacheHead), &n)) != NULL;
    for (size_t k = 0; ok && k < n; k++)
    {
        ne += heads[k].nedges;
        nr += heads[k].nreach;
        nc += heads[k].ncards;
        for (int j = 0; j < CACHE_PHASES; j++)
        {
            no += heads[k].nout[j];
        }
    }
    ld_edges = ok ? (CacheEdge *)take(ne * sizeof(CacheEdge)) : NULL;
    ld_reach = ld_edges ? (CacheReach *)take(nr * sizeof(CacheReach)) : NULL;
    ld_out = ld_reach ? (char *)take((no + 7) & ~(size_t)7) : NULL;
    ld_cards = ld_out ? (uint32_t *)take((nc * sizeof(uint32_t) + 7) & ~(size_t)7) : NULL;
    // then the products (F2): the last build's graph of calls and, up to the end, its products
    uint64_t ng = 0;
    const uint64_t *sum = ld_cards ? (const uint64_t *)take(8) : NULL;
    ld_graph_sum = sum ? *sum : 0;
    ld_graph = sum ? (CacheEdge *)take_rows(sizeof(CacheEdge), &ng) : NULL;
    ok = ld_graph != NULL;
    size_t plen = ok ? ld_len - ld_at : 0;
    ld_products = ok ? (uint8_t *)take(plen) : NULL;
    ld_ngraph = ok ? (size_t)ng : 0;
    ld_products_len = plen;
    products_parse();
    if (!ok)
    {
        return;
    }
    entries_room(n);
    size_t at_e = 0, at_r = 0, at_o = 0, at_c = 0;
    for (size_t k = 0; k < n; k++)
    {
        entries[k] = (CacheEntry){.h = heads[k], .edge_at = at_e, .reach_at = at_r, .cards_at = at_c};
        for (int j = 0; j < CACHE_PHASES; j++)
        {
            entries[k].out_at[j] = at_o;
            at_o += heads[k].nout[j];
        }
        at_e += heads[k].nedges;
        at_r += heads[k].nreach;
        at_c += heads[k].ncards;
    }
    nentries = n;
    ld_nedges = ne;
    ld_nreach = nr;
}

void cache_open(const char *entry)
{
    Span was = span_enter(SPAN_CACHE);
    open_cache(entry);
    span_leave(was);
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
    if (id == ID_FACE)
    {
        return u->id < dep_n ? hash_bytes(&dep_key[u->id], 8, unit_term(u)) : 0;
    }
    if (id >= u->nodes.size)
    {
        return 2; // (a node that is not there: never the hash recorded)
    }
    if (u->id < dep_n && id < decl_nodes[u->id] && body_hashes[u->id] && body_hashes[u->id][id])
    {
        return body_hashes[u->id][id]; // (found before the body was parsed)
    }
    return deferred_body_hash(u, (NodeId)id);
}

static uint64_t deferred_body_hash(const Unit *u, NodeId id)
{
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
    // A build: a literal never leaves the function whose body holds it, and that body is in the key of what is
    // made for it (literal_keys). As an edge it would tie all that use a generic to each other's literals.
    int held = s && opt.code_cache && (SYM(s)->flags & SYM_F_LITERAL) && sema_literal_owner(s);
    if (s && SYM(s)->kind == SYM_METHOD && !held)
    {
        note(nc->unit, nc->id, s);
    }
    return VISIT_CONTINUE;
}

void cache_note_begin(Unit *u, CachePhase at)
{
    phase = at;
    maker = u ? u->id : UINT32_MAX;
}

void cache_note_body(Unit *u, NodeId body, SymId fn)
{
    if (!(opt.cache || opt.code_cache) || !body || dep_n <= u->id)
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
    if (!(opt.cache || opt.code_cache) || !fn || !to)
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

// The file being checked looked for a method in u, a file of std that checking loads by itself (an
// array's, a []u8's stage): found or not, what u declares is what it depends on.
typedef struct
{
    uint32_t unit, next; // next: the file's one before, plus one
} FaceNote;
static FaceNote *faces;
static size_t nfaces, faces_cap;
static uint32_t *face_last; // per file: its last one, plus one
static size_t face_last_cap;

void cache_note_std(const Unit *u)
{
    if (!opt.cache || maker == UINT32_MAX || u->id == maker)
    {
        return;
    }
    if (maker >= face_last_cap)
    {
        size_t cap = (size_t)cx.nunits * 2;
        face_last = (uint32_t *)cache_grow(face_last, cap * sizeof(uint32_t));
        memset(face_last + face_last_cap, 0, (cap - face_last_cap) * sizeof(uint32_t));
        face_last_cap = cap;
    }
    for (uint32_t k = face_last[maker]; k; k = faces[k - 1].next)
    {
        if (faces[k - 1].unit == u->id)
        {
            return;
        }
    }
    dep_keys(); // (it may have just been loaded: none of its bodies is parsed yet)
    if (nfaces == faces_cap)
    {
        faces_cap = faces_cap ? faces_cap * 2 : 64;
        faces = (FaceNote *)cache_grow(faces, faces_cap * sizeof(FaceNote));
    }
    faces[nfaces++] = (FaceNote){u->id, face_last[maker]};
    face_last[maker] = (uint32_t)nfaces;
}

void cache_note_unit(Unit *u)
{
    if (!(opt.cache || opt.code_cache) || dep_n <= u->id)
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

static int lookup_unit(Unit *u)
{
    if (!opt.cache && !opt.code_cache)
    {
        return 0;
    }
    dep_keys(); // before any body is parsed, for every file: the notes use their declarations
    if (!opt.cache)
    {
        return 0; // generating code: every body is checked (the products are looked up instead)
    }
    // A hit skips the bodies, and with them the facts --sig and --audit report (what a function
    // does, what it reaches), and the warnings --warn prints: those runs check every body.
    if (opt.kinds || opt.audit || opt.show_mir || opt.warn)
    {
        return 0;
    }
    if (u->is_build)
    {
        return 0; // its values are the build's settings and limits: computed in every run
    }
    uint64_t key = unit_key(u);
    const CacheEntry *e = key ? find_entry(path_hash(u)) : NULL;
    if (!e || e->h.key != key || e->fresh || (need_cards && !e->h.ncards))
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
                    dep_keys();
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
    cache_replay(u, CACHE_DECLS);
    return 1;
}

// The hit is undone: u is checked after all (module.c, cached_turn).
void cache_unhit(Unit *u)
{
    const CacheEntry *e = find_entry(path_hash(u));
    cx.names_resolved -= e ? e->h.names : 0;
    cx.calls_resolved -= e ? e->h.calls : 0;
    u->cached = 0;
}

int cache_lookup(Unit *u)
{
    Span was = span_enter(SPAN_CACHE);
    maker = UINT32_MAX; // (a file of std loaded here is asked for by no body)
    int r = lookup_unit(u);
    span_leave(was);
    return r;
}

// A phase runs without interleaving another file's phase. Save offsets, since
// appending another evaluation can move the buffer. A partial entry has no key.
static CacheEntry *fresh_entry(const Unit *u)
{
    uint64_t path = path_hash(u);
    CacheEntry *e = find_entry(path);
    if (e && e->fresh)
    {
        return e;
    }
    if (!e)
    {
        entries_room(nentries + 1);
        e = &entries[nentries++];
    }
    *e = (CacheEntry){.h.path = path, .fresh = 1};
    return e;
}

static uint32_t noutputs;

uint32_t cache_outputs(void)
{
    return noutputs;
}

void cache_output(const char *bytes, size_t n)
{
    noutputs += n != 0;
    if (!opt.cache || !n || maker >= cx.nunits)
    {
        return;
    }
    CacheEntry *e = fresh_entry(&cx.units[maker]);
    if (!e->h.nout[phase])
    {
        e->out_at[phase] = fr_len;
    }
    if (fr_len + n > fr_cap)
    {
        fr_cap = (fr_len + n) * 2;
        fr_out = cache_grow(fr_out, fr_cap);
    }
    memcpy(fr_out + fr_len, bytes, n);
    fr_len += n;
    e->h.nout[phase] += n;
}

void cache_replay(const Unit *u, CachePhase at)
{
    const CacheEntry *e = find_entry(path_hash(u));
    if (e && e->h.nout[at])
    {
        fwrite(ld_out + e->out_at[at], 1, e->h.nout[at], COMPILE_OUT);
    }
}

void cache_need_cards(void)
{
    need_cards = 1;
}

uint32_t cache_maker(void)
{
    return maker;
}

int cache_unit_of(uint64_t path, uint32_t *unit)
{
    return unit_by_path(path, unit);
}

int cache_cards_wanted(const Unit *u)
{
    const CacheEntry *e = find_entry(path_hash(u));
    return e && e->fresh && e->h.key;
}

static void cards_add(const void *words, size_t n)
{
    size_t count = n / sizeof(uint32_t);
    if (fr_ncards + count > fr_cards_cap)
    {
        fr_cards_cap = (fr_ncards + count) * 2;
        fr_cards = (uint32_t *)cache_grow(fr_cards, fr_cards_cap * sizeof(uint32_t));
    }
    if (n)
    {
        memcpy(fr_cards + fr_ncards, words, n);
    }
    fr_ncards += count;
}

void cache_cards_put(const Unit *u, const void *head, size_t nhead, const void *refs, size_t nrefs,
                     const void *body, size_t nbody)
{
    CacheEntry *e = fresh_entry(u);
    e->cards_at = fr_ncards;
    cards_add(head, nhead);
    cards_add(refs, nrefs);
    cards_add(body, nbody);
    e->h.ncards = fr_ncards - e->cards_at;
}

int cache_cards_replay(const Unit *u)
{
    const CacheEntry *e = find_entry(path_hash(u));
    return e && !e->fresh && e->h.ncards && sema_cards_put(ld_cards + e->cards_at, (size_t)e->h.ncards);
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
    CacheEntry *e = fresh_entry(u);
    e->h.key = key;
    e->h.names = names;
    e->h.calls = calls;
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
        const uint32_t *row = unit_imports(x);
        for (uint32_t i = 1; i <= row[0]; i++)
        {
            if (mark[row[i]] != stamp)
            {
                mark[row[i]] = stamp;
                todo[n++] = row[i];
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
    for (uint32_t i = x < face_last_cap ? face_last[x] : 0; i; i = faces[i - 1].next)
    {
        const Unit *f = &cx.units[faces[i - 1].unit];
        fresh_reach(f->path_hash, ID_FACE, body_hash(f, ID_FACE));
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

// ---- products: a function's machine code (study §5.3, F2) ---------------------------------------
//
// A function's product is what generating it left (registry.c makes the bytes): its key is a
// Merkle hash over the graph of calls, so it changes when the function's own body, declarations or
// place change, or those of any function it reaches. The graph is the one this run's checking saw
// (the notes); the next run, before it has checked anything, has the one written here: the edges of
// a node are fixed by its body and declarations, which its key covers, so an edge that no longer
// holds sits under a node whose key changed already.
//
//   key(node)   = hash(ctx(node), the keys of the nodes it reaches; a cycle hashed as one)
//   ctx(fn)     = hash(its file's path and declarations and what they import, its body, its place)
//   ctx(module) = hash(its file's path and declarations and what they import)
//
// A function reaches its file's module-level values, and those reach the module-level values of
// the files it imports: a constant's value is computed by the bodies its initializer calls.


typedef struct
{
    uint64_t path, id, key, node;
    uint32_t nrefs, len, ncard, pad;
} ProductHead; // as written: then the references, the bytes and the card, each to 8

typedef struct
{
    ProductHead h;
    const CacheRef *refs;
    const uint8_t *blob;
    const uint32_t *card; // what its check found and asked for (check.c, CACHE-03)
    uint8_t used;
} LoadedProduct;
static LoadedProduct *lprod;
static size_t nlprod;
static uint32_t *lprod_index; // 1 + an index in lprod, by (path, id)
static size_t lprod_index_cap;

typedef struct
{
    SymId fn;      // a function's machine code; 0: a module-level value, at (unit, id)
    uint32_t unit;
    uint64_t id;
    uint64_t values; // value_closure when it was made: the point of the checking it was asked at
    CacheRef *refs; // its symbols, named when it was kept: the routines are gone at the save
    uint32_t nsyms;
    uint8_t *blob;
    size_t len;
    uint32_t *card;
    size_t ncard;
} FreshProduct;
static FreshProduct *fprod;
static size_t nfprod, fprod_cap;

static uint64_t pair_mix(uint64_t a, uint64_t b)
{
    return mix(a * 0x9E3779B97F4A7C15ull ^ mix(b + 0x632BE59BD9B4E019ull));
}

static void products_parse(void)
{
    nlprod = 0;
    size_t at = 0, cap = 0;
    while (ld_products_len - at >= sizeof(ProductHead))
    {
        ProductHead h;
        memcpy(&h, ld_products + at, sizeof(h));
        size_t refs = (size_t)h.nrefs * sizeof(CacheRef), bytes = ((size_t)h.len + 7) & ~(size_t)7;
        size_t card = ((size_t)h.ncard * sizeof(uint32_t) + 7) & ~(size_t)7, left = ld_products_len - at - sizeof(h);
        if (refs > left || bytes > left - refs || card > left - refs - bytes)
        {
            nlprod = 0; // a damaged file: none of them
            break;
        }
        if (nlprod == cap)
        {
            cap = cap ? cap * 2 : 1024;
            lprod = (LoadedProduct *)cache_grow(lprod, cap * sizeof(LoadedProduct));
        }
        const uint8_t *b = ld_products + at + sizeof(h);
        lprod[nlprod++] = (LoadedProduct){h, (const CacheRef *)b, b + refs, (const uint32_t *)(const void *)(b + refs + bytes), 0};
        at += sizeof(h) + refs + bytes + card;
    }
    lprod_index_cap = 1024;
    while (lprod_index_cap < 2 * nlprod + 2)
    {
        lprod_index_cap *= 2;
    }
    free(lprod_index);
    lprod_index = (uint32_t *)calloc(lprod_index_cap, sizeof(uint32_t));
    for (size_t k = 0; k < nlprod; k++)
    {
        size_t h = pair_mix(lprod[k].h.path, lprod[k].h.id) & (lprod_index_cap - 1);
        while (lprod_index[h])
        {
            h = (h + 1) & (lprod_index_cap - 1);
        }
        lprod_index[h] = (uint32_t)(k + 1);
    }
}

static LoadedProduct *loaded_product(uint64_t path, uint64_t id)
{
    if (!lprod_index_cap)
    {
        return NULL;
    }
    for (size_t h = pair_mix(path, id) & (lprod_index_cap - 1); lprod_index[h]; h = (h + 1) & (lprod_index_cap - 1))
    {
        LoadedProduct *p = &lprod[lprod_index[h] - 1];
        if (p->h.path == path && p->h.id == id)
        {
            return p;
        }
    }
    return NULL;
}

// ---- symbols as declarations

// (file, node, kind) -> the symbol declared there; SYM_AMBIGUOUS when two are (none is named so).
#define SYM_AMBIGUOUS UINT32_MAX
static uint64_t *dmap_keys;
static SymId *dmap_vals;
static size_t dmap_cap, dmap_n;
static SymId dmap_upto = 1;

static uint64_t decl_word(uint32_t unit, uint32_t kind, NodeId decl)
{
    return ((uint64_t)unit << 36) | ((uint64_t)kind << 32) | decl; // (decl >= 1: never 0)
}

// A symbol a declaration of its file makes, the same in every run with the same declarations.
static int stable_decl(SymId s)
{
    const Symbol *y = SYM(s);
    return y->decl && y->unit < dep_n && y->decl < decl_nodes[y->unit] && !(y->flags & SYM_F_SPEC) &&
           !cx.units[y->unit].generated;
}

static void dmap_put(uint64_t k, SymId s)
{
    if (2 * (dmap_n + 1) > dmap_cap)
    {
        size_t cap = dmap_cap ? dmap_cap * 2 : 4096;
        uint64_t *keys = (uint64_t *)calloc(cap, sizeof(uint64_t));
        SymId *vals = (SymId *)calloc(cap, sizeof(SymId));
        for (size_t i = 0; i < dmap_cap; i++)
        {
            if (dmap_keys[i])
            {
                size_t h = mix(dmap_keys[i]) & (cap - 1);
                while (keys[h])
                {
                    h = (h + 1) & (cap - 1);
                }
                keys[h] = dmap_keys[i];
                vals[h] = dmap_vals[i];
            }
        }
        free(dmap_keys);
        free(dmap_vals);
        dmap_keys = keys;
        dmap_vals = vals;
        dmap_cap = cap;
    }
    size_t h = mix(k) & (dmap_cap - 1);
    for (; dmap_keys[h]; h = (h + 1) & (dmap_cap - 1))
    {
        if (dmap_keys[h] == k)
        {
            dmap_vals[h] = dmap_vals[h] == s ? s : SYM_AMBIGUOUS;
            return;
        }
    }
    dmap_keys[h] = k;
    dmap_vals[h] = s;
    dmap_n++;
}

static int hash_decl(SymId s, uint64_t *h);
static int hash_binding_type(TypeId t, uint64_t *h);

// What the struct of `vec([]u8)`, or a result's union, declares: by the type function and the types
// given (the order it was made in, which its unit is numbered by, is this run's), and the node in its
// text. Not a method: its body is in no file.
static int making; // inside hash_made: a struct made for a literal has no name (its key would not see the literal)
static int hash_made_from(SymId s, uint64_t *h);
static int hash_made(SymId s, uint64_t *h)
{
    making++;
    int ok = hash_made_from(s, h);
    making--;
    return ok;
}

static int hash_made_from(SymId s, uint64_t *h)
{
    const Symbol *y = SYM(s);
    MadeFrom from;
    if (!y->decl || y->kind == SYM_METHOD || !module_made_from(&cx.units[y->unit], &from))
    {
        return 0;
    }
    uint32_t what[] = {0x3ADE, from.fn != 0, from.n, y->decl, y->kind};
    *h = hash_bytes(what, sizeof(what), *h);
    if (from.fn && !hash_decl(from.fn, h))
    {
        return 0;
    }
    for (uint32_t i = 0; i < from.n; i++)
    {
        if (!hash_binding_type(from.types[i], h))
        {
            return 0;
        }
    }
    return 1;
}

// Interned type and symbol numbers are local to a run. Peel type constructors and
// name nominal types and callbacks by declaration, and a literal by the function that holds it and its
// turn there (what is kept for one has that function's body in its key: literal_keys).
static uint64_t hash_id(SymId s);
static int hash_decl(SymId s, uint64_t *h)
{
    SymId owner;
    uint32_t turn;
    if (s && (SYM(s)->flags & SYM_F_LITERAL))
    {
        if (making || !sema_literal_place(s, &owner, &turn))
        {
            return 0;
        }
        uint64_t of = SYM(owner)->flags & SYM_F_SPEC ? hash_id(owner) : 0;
        uint64_t what[] = {0x117, turn, of};
        *h = hash_bytes(what, sizeof(what), *h);
        return of || (!(SYM(owner)->flags & SYM_F_SPEC) && hash_decl(owner, h));
    }
    if (s && cx.units[SYM(s)->unit].made)
    {
        return hash_made(s, h);
    }
    if (!s || !stable_decl(s))
    {
        return 0;
    }
    const Symbol *y = SYM(s);
    // The caller may supply a type from outside the generic's import closure.
    if (dep_taint[y->unit])
    {
        return 0;
    }
    uint64_t name[] = {unit_term(&cx.units[y->unit]), dep_key[y->unit], y->decl, y->kind};
    *h = hash_bytes(name, sizeof(name), *h);
    return 1;
}

static int hash_binding_type(TypeId t, uint64_t *h)
{
    while (t >= T__PRIM_COUNT)
    {
        TypeKind kind = type_kind(t);
        uint32_t part[] = {kind, kind == T_ARRAY ? type_len(t) : 0};
        *h = hash_bytes(part, sizeof(part), *h);
        if (kind == T_STRUCT || kind == T_TYPE || kind == T_FUNC)
        {
            return hash_decl(type_ref(t), h);
        }
        t = type_ref(t);
    }
    *h = hash_bytes(&t, sizeof(t), *h);
    return t != T_NONE;
}

// Is s named by a hash (hash_id), and not by its file and node?
static int hashed(SymId s)
{
    return (SYM(s)->flags & (SYM_F_SPEC | SYM_F_LITERAL)) || cx.units[SYM(s)->unit].made;
}

// The file a reference to s says: none for what a made struct declares (its hash says it all).
static uint64_t ref_path(SymId s)
{
    const Unit *u = &cx.units[SYM(s)->unit];
    return u->made ? 0 : path_hash(u);
}

// The hash that names a specialization, a literal, or what a made struct declares. 0: none outlives the run.
static uint64_t hash_id(SymId s)
{
    if (cx.units[SYM(s)->unit].made)
    {
        uint64_t made = 0xF3;
        return hash_made(s, &made) ? (made | ID_SPEC) & ~ID_COMPTIME : 0;
    }
    if (SYM(s)->flags & SYM_F_LITERAL)
    {
        uint64_t literal = 0xF4;
        return hash_decl(s, &literal) ? (literal | ID_SPEC) & ~ID_COMPTIME : 0;
    }
    const TypeId *types;
    const uint8_t *kinds;
    const uint64_t *values;
    uint32_t n = sema_spec_bindings(s, &types, &kinds, &values);
    uint64_t h = 0xF2;
    if (!n || !hash_decl(sema_fn_origin(s), &h))
    {
        return 0;
    }
    for (uint32_t i = 0; i < n; i++)
    {
        h = hash_bytes(&kinds[i], 1, h);
        if (kinds[i] == 1)
        {
            h = hash_bytes(&values[i], sizeof(values[i]), h);
        }
        else if (!(kinds[i] == 2 ? hash_decl((SymId)values[i], &h) : hash_binding_type(types[i], &h)))
        {
            return 0;
        }
    }
    return (h | ID_SPEC) & ~ID_COMPTIME;
}

static SymId dmap_get(uint64_t k)
{
    for (; dmap_upto < cx.syms.size; dmap_upto++) // the symbols made since the last question
    {
        if (hashed(dmap_upto))
        {
            uint64_t id = hash_id(dmap_upto);
            if (id)
            {
                dmap_put(id, dmap_upto);
            }
        }
        else if (stable_decl(dmap_upto))
        {
            const Symbol *y = SYM(dmap_upto);
            dmap_put(decl_word(y->unit, y->kind, y->decl), dmap_upto);
        }
    }
    if (!dmap_cap)
    {
        return 0;
    }
    for (size_t h = mix(k) & (dmap_cap - 1); dmap_keys[h]; h = (h + 1) & (dmap_cap - 1))
    {
        if (dmap_keys[h] == k)
        {
            return dmap_vals[h] == SYM_AMBIGUOUS ? 0 : dmap_vals[h];
        }
    }
    return 0;
}

int cache_ref_of(SymId s, CacheRef *out)
{
    SymId put;
    int kind;
    *out = (CacheRef){0, 0, CREF_NONE, 0};
    if (!s)
    {
        return 0;
    }
    if (mir_routine_info(s, &put, &kind))
    {
        CacheRef p;
        if (put && !cache_ref_of(put, &p))
        {
            return 0;
        }
        *out = (CacheRef){put ? p.path : 0, put ? p.id : 0, CREF_ROUTINE, (uint32_t)kind};
        return 1;
    }
    const Symbol *y = SYM(s);
    if (hashed(s))
    {
        uint64_t id = hash_id(s);
        if (!id || dmap_get(id) != s)
        {
            return 0;
        }
        *out = (CacheRef){ref_path(s), id, CREF_DECL, y->kind};
        return 1;
    }
    if (!stable_decl(s) || dmap_get(decl_word(y->unit, y->kind, y->decl)) != s)
    {
        return 0;
    }
    *out = (CacheRef){path_hash(&cx.units[y->unit]), y->decl, CREF_DECL, y->kind};
    return 1;
}

SymId cache_ref_sym(const CacheRef *r)
{
    uint32_t u;
    if (r->kind == CREF_DECL && (r->id & ID_SPEC))
    {
        SymId s = dmap_get(r->id);
        return s && SYM(s)->kind == r->aux && ref_path(s) == r->path ? s : 0;
    }
    if (r->kind != CREF_DECL || r->id >= (1ull << 32) || r->aux > 15 || !unit_by_path(r->path, &u) ||
        u >= dep_n)
    {
        return 0;
    }
    return dmap_get(decl_word(u, r->aux, (NodeId)r->id));
}

// ---- the keys

// Where a declaration starts: its line and column (what a guard's message says moves with them).
static uint32_t **line_starts; // per unit: the offsets where its lines start, found when first asked
static uint32_t *nline_starts;
static uint32_t line_units;

static void place_of(const Unit *u, uint32_t off, uint32_t *line, uint32_t *col)
{
    if (u->id >= line_units)
    {
        uint32_t n = line_units ? line_units : 64;
        while (n <= u->id)
        {
            n *= 2;
        }
        line_starts = (uint32_t **)cache_grow(line_starts, n * sizeof(uint32_t *));
        nline_starts = (uint32_t *)cache_grow(nline_starts, n * sizeof(uint32_t));
        memset(line_starts + line_units, 0, (n - line_units) * sizeof(uint32_t *));
        memset(nline_starts + line_units, 0, (n - line_units) * sizeof(uint32_t));
        line_units = n;
    }
    if (!line_starts[u->id])
    {
        size_t cap = 256, k = 0;
        uint32_t *starts = (uint32_t *)cache_grow(NULL, cap * sizeof(uint32_t));
        starts[k++] = 0;
        for (const char *p = u->src, *end = u->src + u->len; (p = memchr(p, '\n', (size_t)(end - p))); p++)
        {
            if (k == cap)
            {
                cap *= 2;
                starts = (uint32_t *)cache_grow(starts, cap * sizeof(uint32_t));
            }
            starts[k++] = (uint32_t)(p + 1 - u->src);
        }
        line_starts[u->id] = starts;
        nline_starts[u->id] = (uint32_t)k;
    }
    const uint32_t *st = line_starts[u->id];
    uint32_t lo = 0, hi = nline_starts[u->id];
    while (hi - lo > 1)
    {
        uint32_t mid = (lo + hi) / 2;
        if (st[mid] <= off)
        {
            lo = mid;
        }
        else
        {
            hi = mid;
        }
    }
    *line = lo + 1;
    *col = off - st[lo] + 1;
}

// What every product depends on: the compiler (this build of it), the target, the options that
// change the code, the profile in use (MODAL_PROFILE_USE) and build.modal.
static uint64_t global_ctx(void)
{
    uint64_t h = hash_bytes(&(uint64_t){compiler_term()}, 8, 0xF2);
    const char *target = target_get()->name;
    h = hash_bytes(target, strlen(target), h);
    const char *regs = getenv("MODAL_REGS");
    const char *lay = getenv("MODAL_LAYOUT"); // (mir/layout.c)
    uint32_t flags[4] = {opt.eager, opt.trap_codes,
                         regs && !strcmp(regs, "leaf") ? 2 : regs && regs[0] == '0',
                         lay && lay[0] == '0'};
    h = hash_bytes(flags, sizeof(flags), h);
    uint64_t profile = mir_profile_hash(); // the profile decides what is inlined (lower.c)
    if (profile)
    {
        h = hash_bytes(&profile, 8, h);
    }
    uint64_t build;
    if (!build_term(&build))
    {
        build = clock_ns(); // (never found again)
    }
    h = hash_bytes(&build, 8, h);
    return h;
}

// A file's declarations, those of what it imports, and what its embed(...) read. A file that may
// import in a body: all of its text (what its bodies import is not in the declarations).
static uint64_t decl_ctx(uint32_t x)
{
    const Unit *u = &cx.units[x];
    uint64_t h = hash_bytes(&dep_key[x], 8, unit_term(u));
    h = hash_bytes(&u->inputs_hash, 8, h);
    h = hash_bytes(u->path, strlen(u->path), h); // as a message shows it
    if (dep_taint[x])
    {
        h = hash_bytes(&u->src_hash, 8, h);
    }
    return h;
}

#define NO_UNIT UINT32_MAX // a node of a file this run did not load

static uint64_t node_ctx(uint32_t x, uint64_t id)
{
    if (x == NO_UNIT || x >= dep_n)
    {
        return 0xBADull ^ id; // never the ctx it had when its file was there
    }
    const Unit *u = &cx.units[x];
    if (id == ID_MODULE)
    {
        return hash_bytes("M", 1, decl_ctx(x));
    }
    if (id == ID_WHOLE)
    {
        return hash_bytes(&u->src_hash, 8, hash_bytes("W", 1, decl_ctx(x)));
    }
    uint64_t w[4] = {id, body_hash(u, id), 0, 0};
    NodeId decl = (NodeId)(id & ~ID_GENERIC);
    if (decl < u->nodes.size)
    {
        place_of(u, (uint32_t)(TSTART(TOK(u, NODE(u, decl)->tok)) - u->src), (uint32_t *)&w[2],
                 (uint32_t *)&w[3]);
    }
    return hash_bytes(w, sizeof(w), hash_bytes("F", 1, decl_ctx(x)));
}

// A graph of nodes (unit, id) and the keys over it.
typedef struct
{
    uint64_t *slots; // (unit + 1, id) pairs; 0: empty
    uint32_t *at;    // the node's index
    size_t cap;
    GNode *nodes;
    uint32_t n, ncap;
    uint32_t *from, *to;
    size_t ne, ecap;
    uint64_t *key;
} Graph;

static uint32_t graph_node(Graph *g, uint32_t unit, uint64_t id)
{
    if (2 * (g->n + 1) > g->cap)
    {
        size_t cap = g->cap ? g->cap * 2 : 1024;
        uint64_t *slots = (uint64_t *)calloc(cap * 2, sizeof(uint64_t));
        uint32_t *at = (uint32_t *)calloc(cap, sizeof(uint32_t));
        for (uint32_t k = 0; k < g->n; k++)
        {
            size_t h = node_mix(g->nodes[k].unit, g->nodes[k].id) & (cap - 1);
            while (slots[2 * h])
            {
                h = (h + 1) & (cap - 1);
            }
            slots[2 * h] = (uint64_t)g->nodes[k].unit + 1;
            slots[2 * h + 1] = g->nodes[k].id;
            at[h] = k;
        }
        free(g->slots);
        free(g->at);
        g->slots = slots;
        g->at = at;
        g->cap = cap;
    }
    size_t h = node_mix(unit, id) & (g->cap - 1);
    for (; g->slots[2 * h]; h = (h + 1) & (g->cap - 1))
    {
        if (g->slots[2 * h] == (uint64_t)unit + 1 && g->slots[2 * h + 1] == id)
        {
            return g->at[h];
        }
    }
    if (g->n == g->ncap)
    {
        g->ncap = g->ncap ? g->ncap * 2 : 1024;
        g->nodes = (GNode *)cache_grow(g->nodes, g->ncap * sizeof(GNode));
    }
    g->slots[2 * h] = (uint64_t)unit + 1;
    g->slots[2 * h + 1] = id;
    g->at[h] = g->n;
    g->nodes[g->n] = (GNode){unit, id};
    return g->n++;
}

static void graph_edge(Graph *g, uint32_t a, uint32_t b)
{
    if (g->ne == g->ecap)
    {
        g->ecap = g->ecap ? g->ecap * 2 : 1024;
        g->from = (uint32_t *)cache_grow(g->from, g->ecap * sizeof(uint32_t));
        g->to = (uint32_t *)cache_grow(g->to, g->ecap * sizeof(uint32_t));
    }
    g->from[g->ne] = a;
    g->to[g->ne++] = b;
}

static void graph_free(Graph *g)
{
    free(g->slots);
    free(g->at);
    free(g->nodes);
    free(g->from);
    free(g->to);
    free(g->key);
    *g = (Graph){0};
}

// The edges no note records: a function to its file's module-level values, and those to the
// module-level values of the files the file imports (and of its domain's mod.modal).
static void graph_implied(Graph *g)
{
    for (uint32_t k = 0; k < g->n; k++) // (the nodes added here are walked too)
    {
        GNode v = g->nodes[k];
        if (v.unit == NO_UNIT)
        {
            continue;
        }
        const Unit *u = &cx.units[v.unit];
        uint32_t manifest = cx.manifest_unit[u->domain];
        if (v.id != ID_MODULE)
        {
            // A function does not reach its file's module level: what it reads there is a value,
            // in its product's key by the value itself (value_closure: the early cutoff of §5.3).
            // Its domain's settings it does reach.
            if (manifest && manifest - 1 != v.unit && manifest - 1 < cx.nunits)
            {
                graph_edge(g, k, graph_node(g, manifest - 1, ID_MODULE));
            }
            continue;
        }
        if (manifest && manifest - 1 != v.unit && manifest - 1 < cx.nunits)
        {
            uint32_t m = graph_node(g, manifest - 1, ID_MODULE);
            graph_edge(g, k, m);
        }
        uint32_t nn = v.unit < dep_n ? decl_nodes[v.unit] : (uint32_t)u->nodes.size;
        for (NodeId id = 1; id < nn && id < u->nodes.size; id++)
        {
            const AstNode *nd = NODE(u, id);
            if (nd->kind == AST_IMPORT && nd->a && nd->a - 1 < cx.nunits && nd->a - 1 != v.unit)
            {
                uint32_t m = graph_node(g, nd->a - 1, ID_MODULE);
                graph_edge(g, k, m);
            }
        }
    }
}

static int edge_cmp(const void *a, const void *b)
{
    const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

// The keys of every node: Tarjan's components, iterative (as dep_keys), each hashed after those
// it reaches. Edges are made unique first: the same call noted twice is one edge.
static void graph_keys(Graph *g)
{
    uint32_t n = g->n;
    uint64_t *pairs = (uint64_t *)cache_grow(NULL, (g->ne + 1) * sizeof(uint64_t));
    for (size_t e = 0; e < g->ne; e++)
    {
        pairs[e] = (uint64_t)g->from[e] << 32 | g->to[e];
    }
    qsort(pairs, g->ne, sizeof(uint64_t), edge_cmp);
    size_t ne = 0;
    for (size_t e = 0; e < g->ne; e++)
    {
        if (!ne || pairs[e] != pairs[ne - 1])
        {
            pairs[ne++] = pairs[e];
        }
    }
    uint32_t *at = (uint32_t *)calloc((size_t)n + 1, sizeof(uint32_t));
    uint32_t *to = (uint32_t *)cache_grow(NULL, (ne + 1) * sizeof(uint32_t));
    for (size_t e = 0; e < ne; e++)
    {
        at[(pairs[e] >> 32) + 1]++;
        to[e] = (uint32_t)pairs[e];
    }
    for (uint32_t v = 0; v < n; v++)
    {
        at[v + 1] += at[v];
    }
    free(pairs);
    uint64_t *ctx = (uint64_t *)cache_grow(NULL, ((size_t)n + 1) * sizeof(uint64_t));
    for (uint32_t v = 0; v < n; v++)
    {
        ctx[v] = node_ctx(g->nodes[v].unit, g->nodes[v].id);
    }
    g->key = (uint64_t *)cache_grow(NULL, ((size_t)n + 1) * sizeof(uint64_t));
    uint32_t *index = (uint32_t *)calloc((size_t)n + 1, sizeof(uint32_t));
    uint32_t *low = (uint32_t *)cache_grow(NULL, ((size_t)n + 1) * sizeof(uint32_t));
    uint32_t *edge = (uint32_t *)cache_grow(NULL, ((size_t)n + 1) * sizeof(uint32_t));
    uint32_t *calls = (uint32_t *)cache_grow(NULL, ((size_t)n + 1) * sizeof(uint32_t));
    uint32_t *stack = (uint32_t *)cache_grow(NULL, ((size_t)n + 1) * sizeof(uint32_t));
    uint8_t *on = (uint8_t *)calloc((size_t)n + 1, 1);
    uint32_t next = 1, sp = 0;
    for (uint32_t root = 0; root < n; root++)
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
                uint32_t w = to[edge[v]++];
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
            uint32_t first = sp;
            do
            {
                first--;
            } while (stack[first] != v);
            uint64_t terms = 0, outs = 0, counts[2] = {0, 0};
            for (uint32_t s = first; s < sp; s++)
            {
                uint32_t x = stack[s];
                terms += mix(ctx[x]);
                counts[0]++;
                for (uint32_t e = at[x]; e < at[x + 1]; e++)
                {
                    uint32_t w = to[e];
                    if (on[w] && index[w] >= index[v])
                    {
                        continue; // inside the component
                    }
                    outs += mix(g->key[w]);
                    counts[1]++;
                }
            }
            uint64_t key = hash_bytes(counts, sizeof(counts), 0xF2F2);
            key = hash_bytes(&terms, 8, key);
            key = hash_bytes(&outs, 8, key);
            for (uint32_t s = first; s < sp; s++)
            {
                on[stack[s]] = 0;
                g->key[stack[s]] = hash_bytes(&ctx[stack[s]], 8, key);
            }
            sp = first;
        }
    }
    free(at);
    free(to);
    free(ctx);
    free(index);
    free(low);
    free(edge);
    free(calls);
    free(stack);
    free(on);
}

static int unit_of_path(uint64_t path, uint32_t *out)
{
    if (unit_by_path(path, out))
    {
        return 1;
    }
    // a std file checking loads when it meets an array's method, a []u8's stage or a `[n]T`
    // local: loaded now, before checking meets it (as cache_lookup does for a reach)
    static const char *const on_demand[] = {"array", "bytes", "local"};
    for (int k = 0; k < 3; k++)
    {
        char rel[32];
        int n = snprintf(rel, sizeof(rel), "/%s.modal", on_demand[k]);
        if (path == hash_bytes(rel, (size_t)n, 3 ^ 0x5354))
        {
            module_std_file(on_demand[k]);
            dep_keys();
            return unit_by_path(path, out);
        }
    }
    return 0;
}

// The graph the last build wrote, with a node for every product it kept: their keys now.
static Graph ld_keys;
static int ld_keys_ready;

static uint32_t loaded_node(Graph *g, uint64_t path, uint64_t id)
{
    uint32_t x;
    return unit_of_path(path, &x) ? graph_node(g, x, id) : graph_node(g, NO_UNIT, mix(path) ^ id);
}

static void loaded_keys(void)
{
    if (ld_keys_ready)
    {
        return;
    }
    ld_keys_ready = 1;
    dep_keys();
    for (size_t r = 0; r < ld_ngraph; r++)
    {
        const CacheEdge *e = &ld_graph[r];
        uint32_t a = loaded_node(&ld_keys, e->from_path, e->from_id);
        uint32_t b = loaded_node(&ld_keys, e->to_path, e->to_id);
        graph_edge(&ld_keys, a, b);
    }
    for (size_t k = 0; k < nlprod; k++)
    {
        loaded_node(&ld_keys, lprod[k].h.path, lprod[k].h.node);
    }
    graph_implied(&ld_keys);
    graph_keys(&ld_keys);
}

static uint64_t product_key(uint64_t node_key)
{
    static uint64_t g;
    static int ready;
    if (!ready)
    {
        g = global_ctx();
        ready = 1;
    }
    return hash_bytes(&node_key, 8, g);
}

// fn as a node of the graph, when it is one a product can be kept for: its own declaration.
static int product_node(SymId fn, uint32_t *unit, uint64_t *id)
{
    CacheRef r;
    if (!cache_ref_of(fn, &r) || r.kind != CREF_DECL || SYM(fn)->kind != SYM_METHOD ||
        dep_taint[SYM(fn)->unit])
    {
        return 0;
    }
    *unit = SYM(fn)->unit;
    *id = r.id;
    return 1;
}

// The values the module levels a function can read computed (its file's, and those of every file
// it imports, directly or not, and its domain's mod.modal), as one hash: in a function's product
// key in place of what computed them. Kept per file once all of them are computed (their values
// do not change after).
static uint64_t *closure_memo;
static uint32_t *closure_stamp; // the comptime_units_done() it was found at
static uint32_t closure_cap;

static void closure_add(uint32_t x, uint32_t **list, uint32_t *n, uint32_t *cap, uint8_t *seen)
{
    if (x >= cx.nunits || seen[x])
    {
        return;
    }
    seen[x] = 1;
    if (*n == *cap)
    {
        *cap = *cap ? *cap * 2 : 32;
        *list = (uint32_t *)cache_grow(*list, *cap * sizeof(uint32_t));
    }
    (*list)[(*n)++] = x;
}

static uint64_t value_closure(uint32_t unit)
{
    if (unit >= cx.nunits)
    {
        return 0;
    }
    if (closure_cap < cx.nunits)
    {
        uint32_t cap = cx.nunits * 2;
        closure_memo = (uint64_t *)cache_grow(closure_memo, cap * sizeof(uint64_t));
        closure_stamp = (uint32_t *)cache_grow(closure_stamp, cap * sizeof(uint32_t));
        memset(closure_memo + closure_cap, 0, (cap - closure_cap) * sizeof(uint64_t));
        closure_cap = cap;
    }
    uint32_t done = comptime_units_done(); // no module level computed since: the same hash
    if (closure_memo[unit] && closure_stamp[unit] == done)
    {
        return closure_memo[unit];
    }
    uint8_t *seen = (uint8_t *)calloc(cx.nunits, 1);
    uint32_t *list = NULL, n = 0, cap = 0;
    closure_add(unit, &list, &n, &cap, seen);
    for (uint32_t i = 0; i < n; i++)
    {
        const Unit *u = &cx.units[list[i]];
        uint32_t manifest = cx.manifest_unit[u->domain];
        if (manifest)
        {
            closure_add(manifest - 1, &list, &n, &cap, seen);
        }
        const uint32_t *row = unit_imports(list[i]);
        for (uint32_t k = 1; k <= row[0]; k++)
        {
            closure_add(row[k], &list, &n, &cap, seen);
        }
    }
    uint64_t h = 0xC105Eu; // (a sum: the same whatever order the files were found in)
    for (uint32_t i = 0; i < n; i++) // (0 for one not computed yet: as at the same point before)
    {
        uint64_t w[2] = {cx.units[list[i]].path_hash, comptime_unit_hash(list[i])};
        h += hash_bytes(w, sizeof(w), 0xC105Eu);
    }
    free(seen);
    free(list);
    h = h ? h : 1;
    closure_memo[unit] = h;
    closure_stamp[unit] = done;
    return h;
}

// All bindings share the generic's dependency graph, each has its own product.
static uint64_t key_node(SymId fn, uint64_t id)
{
    if (id & ID_SPEC)
    {
        return ID_GENERIC | SYM(fn)->decl;
    }
    return id & ID_COMPTIME ? ID_MODULE : id;
}

static uint64_t head_key(uint64_t node_key, uint64_t values, uint64_t id)
{
    uint64_t k = product_key(node_key);
    if (id & ID_SPEC)
    {
        k = hash_bytes(&id, 8, k);
    }
    return id & ID_COMPTIME ? hash_bytes(&id, 8, k) : hash_bytes(&values, 8, k);
}

// A specialization made for a literal holds its code, or calls it: what the literal says and reaches is
// in the body that holds it. The key of that body's function, and of what it is itself made for, goes in
// the specialization's. 0: one has no key in g.
static int literal_keys(Graph *g, uint32_t keyed, SymId fn, uint64_t *key)
{
    SymId lit;
    int spec = fn && (SYM(fn)->flags & SYM_F_SPEC); // (asked for every function put back: most are none)
    for (uint32_t at = 0; spec && (lit = sema_spec_literal(fn, &at));)
    {
        SymId owner = sema_literal_owner(lit);
        uint32_t unit;
        uint64_t id;
        if (!owner || !product_node(owner, &unit, &id))
        {
            return 0;
        }
        uint32_t v = graph_node(g, unit, key_node(owner, id));
        if (key && (v >= keyed || !g->key))
        {
            return 0;
        }
        if (key)
        {
            *key = hash_bytes(&g->key[v], 8, *key);
        }
        if (!literal_keys(g, keyed, owner, key))
        {
            return 0;
        }
    }
    return 1;
}

// What the module levels fn can read computed (value_closure), those of its literals' functions too.
static uint64_t product_values(SymId fn, uint32_t unit)
{
    uint64_t h = value_closure(unit);
    SymId lit;
    int spec = fn && (SYM(fn)->flags & SYM_F_SPEC);
    for (uint32_t at = 0; spec && (lit = sema_spec_literal(fn, &at));)
    {
        SymId owner = sema_literal_owner(lit);
        uint64_t of = owner ? product_values(owner, SYM(owner)->unit) : 0;
        h = hash_bytes(&of, 8, h);
    }
    return h;
}

// The product of (unit, id) kept under the key it has now. NULL: none.
static LoadedProduct *product_held(SymId fn, uint32_t unit, uint64_t id)
{
    LoadedProduct *p = loaded_product(path_hash(&cx.units[unit]), id);
    if (!p || p->h.node != key_node(fn, id))
    {
        return NULL;
    }
    loaded_keys();
    // Every product has its node, unless its file was loaded after the keys were found (a stage's
    // unit): then it gets a node now, and no key: a miss.
    uint32_t keyed = ld_keys.n;
    uint32_t v = graph_node(&ld_keys, unit, p->h.node);
    if (v >= keyed || !ld_keys.key)
    {
        return NULL;
    }
    uint64_t key = ld_keys.key[v];
    if (!literal_keys(&ld_keys, keyed, fn, &key) ||
        head_key(key, id & ID_COMPTIME ? 0 : product_values(fn, unit), id) != p->h.key)
    {
        return NULL;
    }
    return p;
}

static int product_find_at(SymId fn, uint32_t unit, uint64_t id, const CacheRef **refs, uint32_t *nrefs,
                           const uint8_t **blob, size_t *len)
{
    const LoadedProduct *p = product_held(fn, unit, id);
    if (!p)
    {
        return 0;
    }
    *refs = p->refs;
    *nrefs = p->h.nrefs;
    *blob = p->blob;
    *len = p->h.len;
    return 1;
}

static void product_used_at(uint32_t unit, uint64_t id)
{
    LoadedProduct *p = loaded_product(path_hash(&cx.units[unit]), id);
    if (p)
    {
        p->used = 1; // (is the graph to be written again? graph_now, at the save)
    }
}

static void product_keep_at(SymId fn, uint32_t unit, uint64_t id, const SymId *syms, uint32_t nsyms,
                            const uint8_t *blob, size_t len)
{
    if (nfprod == fprod_cap)
    {
        fprod_cap = fprod_cap ? fprod_cap * 2 : 1024;
        fprod = (FreshProduct *)cache_grow(fprod, fprod_cap * sizeof(FreshProduct));
    }
    FreshProduct *f = &fprod[nfprod++];
    f->fn = fn;
    f->blob = NULL;
    f->card = NULL;
    f->ncard = 0;
    f->unit = unit;
    f->id = id;
    f->values = id & ID_COMPTIME ? 0 : product_values(fn, unit);
    f->nsyms = nsyms;
    f->refs = (CacheRef *)cache_grow(NULL, (nsyms + 1) * sizeof(CacheRef));
    for (uint32_t i = 0; i < nsyms; i++)
    {
        if (!cache_ref_of(syms[i], &f->refs[i]))
        {
            free(f->refs);
            nfprod--; // a symbol with no name across runs: nothing to keep
            return;
        }
    }
    f->blob = (uint8_t *)cache_grow(NULL, len + 1);
    if (len)
    {
        memcpy(f->blob, blob, len);
    }
    f->len = len;
    changed = 1;
}

int cache_product_find(SymId fn, const CacheRef **refs, uint32_t *nrefs, const uint8_t **blob, size_t *len)
{
    uint32_t unit;
    uint64_t id;
    return opt.code_cache && nlprod && product_node(fn, &unit, &id) &&
           product_find_at(fn, unit, id, refs, nrefs, blob, len);
}

void cache_product_used(SymId fn)
{
    uint32_t unit;
    uint64_t id;
    if (product_node(fn, &unit, &id))
    {
        product_used_at(unit, id);
    }
}

void cache_product_keep(SymId fn, const SymId *syms, uint32_t nsyms, const uint8_t *blob, size_t len)
{
    uint32_t unit;
    uint64_t id;
    if (opt.code_cache && product_node(fn, &unit, &id))
    {
        product_keep_at(fn, unit, id, syms, nsyms, blob, len);
    }
}

size_t cache_card_find(SymId fn, const uint32_t **words, int *code)
{
    uint32_t unit;
    uint64_t id;
    const LoadedProduct *p = nlprod && product_node(fn, &unit, &id) ? product_held(fn, unit, id) : NULL;
    if (!p)
    {
        return 0;
    }
    *words = p->card;
    *code = p->h.len != 0;
    return p->h.ncard;
}

void cache_card_keep(SymId fn, const uint32_t *words, size_t n)
{
    FreshProduct *f = nfprod ? &fprod[nfprod - 1] : NULL; // (kept as its check ended: the last one)
    if (!f || f->fn != fn || f->card)
    {
        return; // its code was not kept: its body is read again anyway
    }
    f->card = (uint32_t *)cache_grow(NULL, n * sizeof(uint32_t));
    memcpy(f->card, words, n * sizeof(uint32_t));
    f->ncard = n;
}

// Can fn's body be put back by the next build, as far as this one knows?
int cache_card_kept(SymId fn)
{
    for (size_t k = nfprod; k-- > 0;) // (asked as its check ends: among the last)
    {
        if (fprod[k].fn == fn)
        {
            return fprod[k].ncard != 0;
        }
    }
    uint32_t unit;
    uint64_t id;
    const LoadedProduct *p = nlprod && product_node(fn, &unit, &id) ? loaded_product(path_hash(&cx.units[unit]), id) : NULL;
    return p && p->used && p->h.ncard;
}

// fn's body must be read by the next build: its code stays, its card goes.
void cache_card_drop(SymId fn)
{
    for (size_t k = nfprod; k-- > 0;)
    {
        if (fprod[k].fn == fn)
        {
            fprod[k].ncard = 0;
            return;
        }
    }
    uint32_t unit;
    uint64_t id;
    LoadedProduct *p = nlprod && product_node(fn, &unit, &id) ? loaded_product(path_hash(&cx.units[unit]), id) : NULL;
    if (p && p->h.ncard)
    {
        p->h.ncard = 0;
        changed = 1;
    }
}

// The functions whose bodies were put back, as nodes of the graph.
static GNode *back;
static size_t nback, back_cap;

void cache_body_kept(SymId fn)
{
    if (nback == back_cap)
    {
        back_cap = back_cap ? back_cap * 2 : 1024;
        back = (GNode *)cache_grow(back, back_cap * sizeof(GNode));
    }
    fn_ident(fn, &back[nback].unit, &back[nback].id);
    nback++;
}

// A module-level value of u, at its declaration d (or a module-level statement), as a product
// comptime(declaration) (study §5.3, F1): only a declaration of its file's own text, in a file whose
// key covers what it reads (not tainted by a body import).
static int comptime_node(const Unit *u, NodeId d, uint64_t *id)
{
    if (!opt.code_cache || u->id >= dep_n || !d || d >= decl_nodes[u->id] || u->generated || dep_taint[u->id])
    {
        return 0;
    }
    *id = (uint64_t)d | ID_COMPTIME;
    return 1;
}

int cache_comptime_find(const Unit *u, NodeId d, const CacheRef **refs, uint32_t *nrefs, const uint8_t **blob,
                        size_t *len)
{
    uint64_t id;
    return nlprod && comptime_node(u, d, &id) && product_find_at(0, u->id, id, refs, nrefs, blob, len);
}

void cache_comptime_used(const Unit *u, NodeId d)
{
    uint64_t id;
    if (comptime_node(u, d, &id))
    {
        product_used_at(u->id, id);
    }
}

void cache_comptime_keep(const Unit *u, NodeId d, const SymId *syms, uint32_t nsyms, const uint8_t *blob,
                         size_t len)
{
    uint64_t id;
    if (comptime_node(u, d, &id))
    {
        product_keep_at(0, u->id, id, syms, nsyms, blob, len);
    }
}

// A new compilation of the same program in this process (main.c: a field `==` reads): what the
// first one noted and made named its symbols.
void cache_restart(void)
{
    nnotes = nfaces = nback = 0;
    if (face_last)
    {
        memset(face_last, 0, face_last_cap * sizeof(uint32_t));
    }
    fr_len = fr_ncards = 0;
    for (size_t k = 0; k < nentries; k++)
    {
        if (entries[k].fresh)
        {
            entries[k].h = (CacheHead){.path = entries[k].h.path};
        }
    }
    if (unit_checked)
    {
        memset(unit_checked, 0, unit_checked_cap);
    }
    for (size_t k = 0; k < nfprod; k++)
    {
        free(fprod[k].refs);
        free(fprod[k].blob);
        free(fprod[k].card);
    }
    nfprod = 0;
    for (size_t k = 0; k < nlprod; k++)
    {
        lprod[k].used = 0;
    }
    dep_n = 0;
    dmap_upto = 1;
    dmap_n = 0;
    if (dmap_cap)
    {
        memset(dmap_keys, 0, dmap_cap * sizeof(uint64_t));
    }
    graph_free(&ld_keys);
    ld_keys_ready = 0;
    if (closure_cap)
    {
        memset(closure_memo, 0, closure_cap * sizeof(uint64_t));
    }
    for (uint32_t i = 0; i < line_units; i++)
    {
        free(line_starts[i]);
        line_starts[i] = NULL;
    }
    unit_indexed = 0;
    if (unit_index)
    {
        memset(unit_index, 0, unit_index_cap * sizeof(uint32_t));
    }
}

// The graph this build writes: the calls its checking saw, and, for what the bodies put back reach
// (they were not read), the calls of the graph it loaded: their keys held, so nothing they reach
// changed. Each edge once.
static Graph now;
static uint64_t *edge_set; // the edges' hashes (0: free)
static size_t edge_set_cap, edge_set_n;

static int edge_once(uint64_t h)
{
    if (2 * (edge_set_n + 1) > edge_set_cap)
    {
        uint64_t *old = edge_set;
        size_t cap = edge_set_cap;
        edge_set_cap = cap ? cap * 2 : 4096;
        edge_set = (uint64_t *)calloc(edge_set_cap, sizeof(uint64_t));
        if (!edge_set)
        {
            fprintf(stderr, "fatal: out of memory\n");
            exit(2);
        }
        edge_set_n = 0;
        for (size_t k = 0; k < cap; k++)
        {
            if (old[k])
            {
                edge_once(old[k]);
            }
        }
        free(old);
    }
    h += !h;
    size_t k = h & (edge_set_cap - 1);
    for (; edge_set[k]; k = (k + 1) & (edge_set_cap - 1))
    {
        if (edge_set[k] == h)
        {
            return 0;
        }
    }
    edge_set[k] = h;
    edge_set_n++;
    return 1;
}

// Adds an edge to `now`, if it is not there; returns what it adds to the graph's sum.
static uint64_t now_edge(uint32_t from, uint64_t from_id, uint32_t to, uint64_t to_id)
{
    uint64_t edge[4] = {cx.units[from].path_hash, from_id, cx.units[to].path_hash, to_id};
    uint64_t h = hash_bytes(edge, sizeof(edge), 0);
    if (!edge_once(h))
    {
        return 0;
    }
    uint32_t a = graph_node(&now, from, from_id);
    graph_edge(&now, a, graph_node(&now, to, to_id));
    return h;
}

// Makes `now`, and returns it as one number, whatever the order of its edges: equal sums are an equal
// graph.
static uint64_t graph_now(void)
{
    uint64_t sum = 0;
    for (size_t k = 0; k < nnotes; k++)
    {
        if (notes[k].to)
        {
            uint32_t w;
            uint64_t to;
            fn_ident(notes[k].to, &w, &to);
            sum += now_edge(notes[k].unit, notes[k].id, w, to);
        }
    }
    if (!nback)
    {
        return sum;
    }
    const Graph *g = &ld_keys; // (its first ld_ngraph edges are those loaded)
    uint32_t *at = (uint32_t *)calloc((size_t)g->n + 2, sizeof(uint32_t));
    uint32_t *to = (uint32_t *)cache_grow(NULL, (ld_ngraph + 1) * sizeof(uint32_t));
    uint32_t *todo = (uint32_t *)cache_grow(NULL, ((size_t)g->n + nback + 1) * sizeof(uint32_t));
    uint8_t *seen = (uint8_t *)calloc((size_t)g->n + 1, 1);
    if (!at || !seen)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    for (size_t e = 0; e < ld_ngraph; e++)
    {
        at[g->from[e] + 2]++;
    }
    for (uint32_t v = 0; v < g->n; v++)
    {
        at[v + 2] += at[v + 1];
    }
    for (size_t e = 0; e < ld_ngraph; e++)
    {
        to[at[g->from[e] + 1]++] = g->to[e];
    }
    size_t n = 0;
    uint32_t known = g->n;
    for (size_t k = 0; k < nback; k++)
    {
        uint32_t v = graph_node(&ld_keys, back[k].unit, back[k].id); // (there: its key was found by it)
        if (v < known && !seen[v])
        {
            seen[v] = 1;
            todo[n++] = v;
        }
    }
    for (size_t q = 0; q < n; q++)
    {
        GNode v = g->nodes[todo[q]];
        for (uint32_t e = at[todo[q]]; e < at[todo[q] + 1]; e++)
        {
            GNode w = g->nodes[to[e]];
            if (v.unit == NO_UNIT || w.unit == NO_UNIT)
            {
                continue;
            }
            sum += now_edge(v.unit, v.id, w.unit, w.id);
            if (!seen[to[e]])
            {
                seen[to[e]] = 1;
                todo[n++] = to[e];
            }
        }
    }
    free(at);
    free(to);
    free(todo);
    free(seen);
    return sum;
}

// The save: this build's graph and products. A product it used and did not make again is
// written as it was read; one it neither used nor made is left out (its function changed, or the
// program no longer has it).
static FILE *wr; // the file being written, a block at a time
static FileHead wr_head;
static size_t wr_n; // bytes waiting in its block
static int wr_ok;

static uint8_t wr_block[BLOCK];

static void put_block(void)
{
    static uint8_t packed[BLOCK + BLOCK / 255 + 16]; // (pack_bound)
    BlockHead b = {(uint32_t)wr_n, (uint32_t)pack_bytes(wr_block, wr_n, packed)};
    wr_head.sum = hash_bytes(packed, b.packed, hash_bytes(&b, sizeof(b), wr_head.sum));
    wr_head.len += wr_n;
    wr_ok = wr_ok && fwrite(&b, sizeof(b), 1, wr) == 1 && fwrite(packed, 1, b.packed, wr) == b.packed;
    wr_n = 0;
}

static void put(const void *p, size_t n)
{
    while (n)
    {
        size_t k = n < BLOCK - wr_n ? n : BLOCK - wr_n;
        memcpy(wr_block + wr_n, p, k);
        p = (const uint8_t *)p + k;
        n -= k;
        wr_n += k;
        if (wr_n == BLOCK)
        {
            put_block();
        }
    }
}

static void put_rows(const void *rows, size_t size, uint64_t n)
{
    put(&n, 8);
    put(rows, (size_t)n * size);
}

static void products_write(void)
{
    if (!opt.code_cache) // a run that only checks: the products go back as they came
    {
        put_rows(ld_graph, sizeof(CacheEdge), ld_ngraph);
        put(ld_products, ld_products_len);
        return;
    }
    Graph g = now; // (graph_now, at the start of the save)
    now = (Graph){0};
    size_t explicit_edges = g.ne;
    uint32_t *fresh_node = (uint32_t *)cache_grow(NULL, (nfprod + 1) * sizeof(uint32_t));
    for (size_t k = 0; k < nfprod; k++)
    {
        uint32_t unit;
        uint64_t id;
        unit = fprod[k].unit;
        id = fprod[k].id;
        fresh_node[k] = graph_node(&g, unit, key_node(fprod[k].fn, id));
        literal_keys(&g, 0, fprod[k].fn, NULL); // (its literals' functions are nodes too)
    }
    graph_implied(&g);
    graph_keys(&g);
    // the graph: the explicit edges (the implied ones are found again from the declarations)
    uint64_t n = explicit_edges;
    put(&n, 8);
    for (size_t e = 0; e < explicit_edges; e++)
    {
        const GNode *a = &g.nodes[g.from[e]], *b = &g.nodes[g.to[e]];
        CacheEdge row = {cx.units[a->unit].path_hash, a->id, cx.units[b->unit].path_hash, b->id};
        put(&row, sizeof(row));
    }
    // the products
    static const uint8_t zero[8] = {0};
    uint8_t *written = (uint8_t *)calloc(cx.syms.size, 1); // per function, including distinct specializations
    for (size_t k = nfprod; k-- > 0;) // the last made of a function is the one kept
    {
        if (fresh_node[k] == UINT32_MAX)
        {
            continue;
        }
        int dup = fprod[k].fn && written[fprod[k].fn]; // (a value is made once)
        uint64_t key = g.key[fresh_node[k]];
        if (!literal_keys(&g, g.n, fprod[k].fn, &key))
        {
            continue;
        }
        const CacheRef *refs = fprod[k].refs;
        if (!dup)
        {
            const GNode *v = &g.nodes[fresh_node[k]];
            ProductHead h = {cx.units[v->unit].path_hash, fprod[k].id,
                             head_key(key, fprod[k].values, fprod[k].id), v->id,
                             fprod[k].nsyms, (uint32_t)fprod[k].len, (uint32_t)fprod[k].ncard, 0};
            size_t pad = (size_t)(-(int64_t)fprod[k].len & 7);
            put(&h, sizeof(h));
            put(refs, (size_t)h.nrefs * sizeof(CacheRef));
            put(fprod[k].blob, h.len);
            put(zero, pad);
            put(fprod[k].card, fprod[k].ncard * sizeof(uint32_t));
            put(zero, fprod[k].ncard % 2 * sizeof(uint32_t));
            written[fprod[k].fn] = 1;
            LoadedProduct *old = loaded_product(h.path, h.id);
            if (old)
            {
                old->used = 0; // made again: this one replaces it
            }
        }
    }
    for (size_t k = 0; k < nlprod; k++)
    {
        const LoadedProduct *p = &lprod[k];
        if (p->used)
        {
            put(&p->h, sizeof(ProductHead));
            put(p->refs, (size_t)p->h.nrefs * sizeof(CacheRef));
            put(p->blob, ((size_t)p->h.len + 7) & ~(size_t)7);
            put(p->card, ((size_t)p->h.ncard * sizeof(uint32_t) + 7) & ~(size_t)7);
        }
    }
    free(written);
    free(fresh_node);
    graph_free(&g);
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

// A file a build stopped while writing left (`<name>.<pid>`, renamed into place when complete):
// its process is gone, and it is a minute old (a folder shared by two machines sees no process).
static int stopped_write(const char *name, const struct stat *st)
{
    const char *dot = strrchr(name, '.');
    char *end;
    long pid = dot && dot[1] >= '0' && dot[1] <= '9' ? strtol(dot + 1, &end, 10) : 0;
    return pid > 0 && !*end && kill((pid_t)pid, 0) != 0 && errno == ESRCH && time(NULL) - st->st_mtime >= 60;
}

// An entry of a cache folder, by its file name, or 0. The program cache: `<hash>.cache`. modal-run:
// a built program, `<hash>`, and its C, `<hash>.c`, one entry (*base_len is the hash's length).
static int trim_entry(const char *name, size_t len, int run, size_t *base_len)
{
    if (!run)
    {
        *base_len = len;
        return len >= 7 && len < 64 && strcmp(name + len - 6, ".cache") == 0;
    }
    *base_len = 16;
    if (len != 16 && (len != 18 || strcmp(name + 16, ".c") != 0))
    {
        return 0;
    }
    for (size_t i = 0; i < 16; i++)
    {
        if (!((name[i] >= '0' && name[i] <= '9') || (name[i] >= 'a' && name[i] <= 'f')))
        {
            return 0;
        }
    }
    return 1;
}

static int by_name(const void *a, const void *b)
{
    return strcmp(((const CacheFile *)a)->name, ((const CacheFile *)b)->name);
}

// A cache folder over CACHE_MAX_BYTES (F4): the entries used longest ago go, never `keep`, this
// program's. Each folder has its own limit: the program cache ($MODAL_CACHE) and the programs
// --run built ($TMPDIR/modal-run). What a stopped build left goes too.
void cache_trim(const char *dir, const char *keep, int run)
{
    DIR *d = opendir(dir);
    if (!d)
    {
        return;
    }
    CacheFile *files = NULL;
    size_t n = 0, cap = 0;
    unsigned long long total = 0;
    struct dirent *de;
    while ((de = readdir(d)))
    {
        size_t len = strlen(de->d_name), base;
        char path[PATH_MAX + 80];
        struct stat st;
        snprintf(path, sizeof(path), "%s/%s", dir, de->d_name);
        if (de->d_name[0] == '.' || stat(path, &st) != 0 || !S_ISREG(st.st_mode))
        {
            continue;
        }
        if (!trim_entry(de->d_name, len, run, &base))
        {
            if (stopped_write(de->d_name, &st))
            {
                remove(path);
            }
            continue;
        }
        total += (unsigned long long)st.st_size;
        if (n == cap)
        {
            cap = cap ? cap * 2 : 64;
            files = (CacheFile *)cache_grow(files, cap * sizeof(CacheFile));
        }
        snprintf(files[n].name, sizeof(files[n].name), "%.*s", (int)base, de->d_name);
        files[n].size = st.st_size;
        files[n].used = st.st_mtim;
        n++;
    }
    closedir(d);
    if (total > CACHE_MAX_BYTES && n)
    {
        // one entry per name: its sizes summed, used when its newest file was
        qsort(files, n, sizeof(CacheFile), by_name);
        size_t m = 0;
        for (size_t k = 0; k < n; k++)
        {
            if (m && strcmp(files[m - 1].name, files[k].name) == 0)
            {
                files[m - 1].size += files[k].size;
                if (older_first(&files[m - 1], &files[k]) < 0)
                {
                    files[m - 1].used = files[k].used;
                }
            }
            else if (!keep || strcmp(files[k].name, keep) != 0)
            {
                files[m++] = files[k];
            }
        }
        qsort(files, m, sizeof(CacheFile), older_first);
        for (size_t k = 0; k < m && total > CACHE_MAX_BYTES; k++)
        {
            char path[PATH_MAX + 80];
            snprintf(path, sizeof(path), "%s/%s", dir, files[k].name);
            int gone = remove(path) == 0;
            if (run)
            {
                snprintf(path, sizeof(path), "%s/%s.c", dir, files[k].name);
                gone |= remove(path) == 0;
            }
            if (gone)
            {
                total -= (unsigned long long)files[k].size;
            }
        }
    }
    free(files);
}

static void cache_evict(void)
{
    cache_trim(cache_dir, strrchr(cache_path, '/') ? strrchr(cache_path, '/') + 1 : cache_path, 0);
}

// The whole program (START-03). A build with the same command line, compiler and environment
// that reads the same files, finds the same paths missing, and finds the executable it wrote as it
// left it, would write it again byte for byte: it has nothing to do. The last build left, in the
// cache, what it read (a manifest): every path it opened with the sum of what it held, every path
// it looked for and did not find (an import is looked for in several places), and what it wrote.
// Only a build that printed nothing but its last line leaves one: any report, warning or output of
// an evaluation, and the next build is done in full, as it is when anything differs.
//
//   sum of the rest, key (command line, compiler, environment), files read, files written
//   per file: sum, length (MISSING: not there), its mode (written files), path length, path
#define MISSING UINT64_MAX
#ifndef MAP_POPULATE
#define MAP_POPULATE 0 // (not Linux: the pages come as they are read)
#endif
typedef struct
{
    uint64_t sum, len;
    uint32_t mode, path_len;
} SeenFile;

// A file's sum, taken in pieces of any size: the same however it was cut (an executable is summed as
// it is written, and checked whole).
typedef struct
{
    uint64_t h, total;
    uint8_t tail[8];
    uint32_t ntail;
} FileSum;

static void sum_word(FileSum *s, const uint8_t *p)
{
    uint64_t w;
    memcpy(&w, p, 8);
    s->h = (s->h ^ (w * 0xBF58476D1CE4E5B9ull)) * 0x94D049BB133111EBull;
    s->h ^= s->h >> 31;
}

static void sum_add(FileSum *s, const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    s->total += n;
    while (n && s->ntail) // first the word the last piece left open
    {
        s->tail[s->ntail++] = *p++;
        n--;
        if (s->ntail == 8)
        {
            sum_word(s, s->tail);
            s->ntail = 0;
        }
    }
    for (; n >= 8; p += 8, n -= 8)
    {
        sum_word(s, p);
    }
    memcpy(s->tail + s->ntail, p, n);
    s->ntail += (uint32_t)n;
}

static uint64_t sum_end(const FileSum *s)
{
    return hash_bytes(s->tail, s->ntail, s->h ^ s->total);
}

static uint64_t sum_of(const void *p, size_t n)
{
    FileSum s = {0x46, 0, {0}, 0};
    sum_add(&s, p, n);
    return sum_end(&s);
}

static FileSum out_sum = {0x46, 0, {0}, 0}; // the executable this run writes, as it writes it
static int out_summed;

static uint8_t *mf; // the manifest this run makes: its files as they were read
static size_t mf_len, mf_cap, mf_files;
static uint64_t *mf_seen; // the paths it holds, by hash (0: free)
static size_t mf_seen_cap;
static int probing, made_manifest;

static void mf_put(const void *p, size_t n)
{
    if (mf_len + n > mf_cap)
    {
        mf_cap = (mf_len + n) * 2 + 4096;
        mf = (uint8_t *)cache_grow(mf, mf_cap);
    }
    memcpy(mf + mf_len, p, n);
    mf_len += n;
}

static void mf_file(const char *path, const void *bytes, uint64_t len, uint32_t mode)
{
    size_t n = strlen(path);
    uint64_t h = hash_bytes(path, n, 0x4D46) | 1;
    if (mf_files * 2 >= mf_seen_cap) // (a path looked for twice is written once)
    {
        uint64_t *old = mf_seen;
        size_t cap = mf_seen_cap;
        mf_seen_cap = cap ? cap * 2 : 256;
        mf_seen = (uint64_t *)calloc(mf_seen_cap, 8);
        for (size_t k = 0; k < cap; k++)
        {
            for (size_t j = old[k] & (mf_seen_cap - 1); old[k]; j = (j + 1) & (mf_seen_cap - 1))
            {
                if (!mf_seen[j])
                {
                    mf_seen[j] = old[k];
                    break;
                }
            }
        }
        free(old);
    }
    size_t j = h & (mf_seen_cap - 1);
    for (; mf_seen[j]; j = (j + 1) & (mf_seen_cap - 1))
    {
        if (mf_seen[j] == h)
        {
            return;
        }
    }
    mf_seen[j] = h;
    mf_files++;
    SeenFile f = {len == MISSING ? 0 : bytes ? sum_of(bytes, (size_t)len) : sum_end(&out_sum), len, mode, (uint32_t)n};
    mf_put(&f, sizeof(f));
    mf_put(path, n);
    mf_put("\0\0\0\0\0\0\0", (8 - n % 8) % 8);
}

void cache_read_seen(const char *path, const char *bytes, size_t len)
{
    if (probing)
    {
        mf_file(path, bytes, bytes ? len : MISSING, 0);
    }
}

// The command line, the compiler and the environment it reads.
static uint64_t program_key(int argc, char **argv)
{
    uint64_t h = compiler_term();
    char cwd[PATH_MAX];
    const char *at = getcwd(cwd, sizeof(cwd)) ? cwd : "";
    h = hash_bytes(at, strlen(at) + 1, h);
    for (int i = 1; i < argc; i++)
    {
        h = hash_bytes(argv[i], strlen(argv[i]) + 1, h);
    }
    const char *std = opt.std_dir ? opt.std_dir : "";
    h = hash_bytes(std, strlen(std) + 1, h);
    const char *target = target_get()->name;
    h = hash_bytes(target, strlen(target) + 1, h);
    static const char *const vars[] = {"MODAL_REGS", "MODAL_STD", "MODAL_ORDER", "MODAL_TREE", "CC"};
    for (size_t i = 0; i < sizeof(vars) / sizeof(vars[0]); i++)
    {
        const char *v = getenv(vars[i]);
        h = v ? hash_bytes(v, strlen(v) + 1, h ^ (i + 1)) : hash_bytes(&i, sizeof(i), h);
    }
    return h;
}

static uint64_t run_key;

// A file is as the manifest says: there, of the length and sum, or not there.
static int file_as_seen(const SeenFile *f, const char *path)
{
    int fd = open(path, O_RDONLY);
    struct stat st;
    int there = fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode); // (as read_source finds it)
    int ok = there == (f->len != MISSING);
    if (ok && there)
    {
        ok = (uint64_t)st.st_size == f->len && (!f->mode || ((uint32_t)(st.st_mode & 07777) | 0x10000) == f->mode);
        // Mapped, not copied: the pages the system holds are read where they are.
        void *at = ok && f->len ? mmap(NULL, (size_t)f->len, PROT_READ, MAP_PRIVATE | MAP_POPULATE, fd, 0) : NULL;
        ok = ok && at != MAP_FAILED && sum_of(at ? at : "", (size_t)f->len) == f->sum;
        if (at && at != MAP_FAILED)
        {
            munmap(at, (size_t)f->len);
        }
    }
    if (fd >= 0)
    {
        close(fd);
    }
    return ok;
}

int cache_program_reuse(int argc, char **argv, const char *entry)
{
    probing = 1;
    run_key = program_key(argc, argv);
    name_cache(entry);
    int fd = open(cache_path, O_RDONLY);
    FileHead h;
    if (fd < 0)
    {
        return 0;
    }
    int ok = read(fd, &h, sizeof(h)) == sizeof(h) && h.magic == CACHE_MAGIC && h.manifest >= 24 &&
             h.manifest <= MANIFEST_MAX;
    uint8_t *m = ok ? (uint8_t *)cache_grow(NULL, (size_t)h.manifest) : NULL;
    ok = ok && read(fd, m, (size_t)h.manifest) == (ssize_t)h.manifest;
    uint64_t sum, key;
    if (ok)
    {
        memcpy(&sum, m, 8);
        memcpy(&key, m + 8, 8);
        ok = sum == hash_bytes(m + 8, (size_t)h.manifest - 8, 0x4D) && key == run_key;
    }
    for (size_t at = 16; ok && at < h.manifest;)
    {
        SeenFile f;
        ok = h.manifest - at >= sizeof(f);
        if (ok)
        {
            memcpy(&f, m + at, sizeof(f));
            at += sizeof(f);
            size_t room = ((size_t)f.path_len + 7) & ~(size_t)7;
            ok = f.path_len < PATH_MAX && room <= h.manifest - at;
            char path[PATH_MAX];
            if (ok)
            {
                memcpy(path, m + at, f.path_len);
                path[f.path_len] = 0;
                ok = file_as_seen(&f, path);
            }
            at += room;
        }
    }
    if (ok)
    {
        futimens(fd, NULL); // used now (F4)
    }
    close(fd);
    free(m);
    return ok;
}

void cache_output_add(const void *p, size_t n)
{
    if (probing)
    {
        out_summed = 1;
        sum_add(&out_sum, p, n);
    }
}

void cache_program_made(const char *exe, const char *map)
{
    struct stat st;
    if (!probing || !opt.code_cache || !out_summed || stat(exe, &st) != 0 || !S_ISREG(st.st_mode) ||
        (uint64_t)st.st_size != out_sum.total)
    {
        return; // (not as this run wrote it: no manifest, the next build is done in full)
    }
    // the executable by what this run wrote: another build writing the same file meanwhile leaves
    // it different, and the next build does it again
    mf_file(exe, NULL, out_sum.total, (uint32_t)(st.st_mode & 07777) | 0x10000);
    // the map of its traps, as read back (or that there is none)
    int fd = open(map, O_RDONLY);
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
    {
        mf_file(map, NULL, MISSING, 0);
    }
    else
    {
        uint8_t *buf = (uint8_t *)cache_grow(NULL, (size_t)st.st_size + 1);
        int whole = read(fd, buf, (size_t)st.st_size) == (ssize_t)st.st_size;
        if (whole)
        {
            mf_file(map, buf, (uint64_t)st.st_size, (uint32_t)(st.st_mode & 07777) | 0x10000);
        }
        free(buf);
        if (!whole)
        {
            close(fd);
            return;
        }
    }
    if (fd >= 0)
    {
        close(fd);
    }
    // its head, in front of the files: they were put at 16
    uint8_t *files = mf;
    size_t n = mf_len;
    mf = NULL;
    mf_len = mf_cap = 0;
    mf_put(&(uint64_t){0}, 8);
    mf_put(&run_key, 8);
    mf_put(files, n);
    free(files);
    uint64_t sum = hash_bytes(mf + 8, mf_len - 8, 0x4D);
    memcpy(mf, &sum, 8);
    made_manifest = 1;
}

void cache_program_none(void)
{
    if (probing)
    {
        made_manifest = 1; // an empty one: this build leaves none
        mf_len = 0;
    }
}

static void save_cache(void)
{
    if (!(opt.cache || opt.code_cache) || !cache_path[0] || (opt.code_cache && cx.errors))
    {
        // A build with errors made part of its products, and a card says that its body is clean to the
        // end (an `if e`, a fork and a view are held to what they ask for after the last body): the
        // file stays as the last good build left it.
        return;
    }
    for (size_t k = 0; opt.code_cache && k < nlprod && !changed; k++)
    {
        changed = !lprod[k].used; // one to leave out
    }
    // Every product was used and none was made: what is left that may differ is the graph. When it does
    // not either, the file already holds what would be written (START-02): nothing is sorted, hashed
    // or written. (open_cache marked it as used now, for cache_evict.)
    uint64_t sum = opt.code_cache ? graph_now() : ld_graph_sum;
    if (!changed && opt.code_cache && nlprod)
    {
        changed = sum != ld_graph_sum;
    }
    if (!changed && made_manifest) // what the build read changed, and nothing it made
    {
        changed = mf_len != ld_manifest_len || (mf_len && memcmp(mf, ld_manifest, mf_len) != 0);
    }
    if (!changed)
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
    wr = fopen(tmp, "wb");
    if (!wr)
    {
        return;
    }
    const uint8_t *manifest = made_manifest ? mf : ld_manifest;
    size_t manifest_len = made_manifest ? mf_len : ld_manifest_len;
    wr_head = (FileHead){CACHE_MAGIC, 0, 0, manifest_len};
    wr_n = 0;
    wr_ok = fwrite(&wr_head, sizeof(wr_head), 1, wr) == 1 && // (written again at the end)
            (!manifest_len || fwrite(manifest, 1, manifest_len, wr) == manifest_len);
    uint64_t n = nentries;
    put(&n, 8);
    for (size_t k = 0; k < nentries; k++)
    {
        put(&entries[k].h, sizeof(CacheHead));
    }
    for (size_t k = 0; k < nentries; k++)
    {
        const CacheEntry *e = &entries[k];
        if (e->h.nedges)
        {
            put((e->fresh ? fr_edges : ld_edges) + e->edge_at, e->h.nedges * sizeof(CacheEdge));
        }
    }
    for (size_t k = 0; k < nentries; k++)
    {
        const CacheEntry *e = &entries[k];
        if (e->h.nreach)
        {
            put((e->fresh ? fr_reach : ld_reach) + e->reach_at, e->h.nreach * sizeof(CacheReach));
        }
    }
    size_t nout = 0;
    for (size_t k = 0; k < nentries; k++)
    {
        const CacheEntry *e = &entries[k];
        for (int j = 0; j < CACHE_PHASES; j++)
        {
            if (e->h.nout[j])
            {
                put((e->fresh ? fr_out : ld_out) + e->out_at[j], (size_t)e->h.nout[j]);
                nout += (size_t)e->h.nout[j];
            }
        }
    }
    put(&(uint64_t){0}, (size_t)(-(int64_t)nout & 7));
    size_t ncards = 0;
    for (size_t k = 0; k < nentries; k++)
    {
        const CacheEntry *e = &entries[k];
        if (e->h.ncards)
        {
            put((e->fresh ? fr_cards : ld_cards) + e->cards_at, (size_t)e->h.ncards * sizeof(uint32_t));
            ncards += (size_t)e->h.ncards;
        }
    }
    put(&(uint64_t){0}, ncards % 2 * sizeof(uint32_t));
    put(&sum, 8);
    products_write();
    put_block();
    int ok = wr_ok && fseek(wr, 0, SEEK_SET) == 0 && fwrite(&wr_head, sizeof(wr_head), 1, wr) == 1;
    ok = fclose(wr) == 0 && ok;
    if (!ok || rename(tmp, cache_path) != 0)
    {
        remove(tmp);
        return;
    }
    cache_evict();
}

void cache_save(void)
{
    Span was = span_enter(SPAN_PUBLISH);
    save_cache();
    span_leave(was);
}
