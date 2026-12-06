// cache.c (v2): skipping files that have not changed (Go's build cache, per file).
//
// A file's bodies are checked against its own text and against the declarations of the other
// files of the program; never against their bodies, which the one-function pipeline does not
// even keep. So when neither changed, checking the bodies again gives the same answer, and a
// check-only run can skip it: no body is scanned, parsed or checked.
//
//   key(file) = hash(version, flags, the whole file, every other file's path and declarations)
//
// Only clean results are kept (a file with errors is always checked, so they are printed),
// and a file whose bodies import other files is never cached (the import changes which files
// are loaded). The cache of a program is one small file: one open and read per run.
#define _XOPEN_SOURCE 700
#include "v2/compiler/cx.h"
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CACHE_MAGIC 0x32454843444f4dull // "MODCHE2": keys cover the other files whole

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
}

static uint64_t path_hash(const Unit *u)
{
    return hash_bytes(u->canon, strlen(u->canon), 3);
}

// A file's key: its own text, the compiler, and every other loaded file, order-free (XOR of each
// file's term). Each other file counts whole, bodies too: checking this one may run their bodies
// while compiling, inline them or specialize them, so an edit to a body there can change a result
// here (study §2.1: with declarations only, a body edit hid a division by zero). The XOR of all
// terms is kept as files load, and a key takes its own term back out instead of walking all the
// others (U files made a warm build walk U² of them; study §6, B).
static uint64_t all_terms;
static uint32_t all_terms_n;

static uint64_t unit_term(const Unit *v)
{
    return hash_bytes(&v->src_hash, 8, path_hash(v));
}

static uint64_t unit_key(const Unit *u)
{
    uint64_t key = hash_bytes(MODAL_VERSION, sizeof(MODAL_VERSION) - 1, u->src_hash);
    key = hash_bytes(&(uint32_t){cx.eager}, 4, key);
    for (; all_terms_n < cx.nunits; all_terms_n++)
    {
        all_terms ^= unit_term(&cx.units[all_terms_n]);
    }
    return hash_bytes(&(uint64_t){all_terms ^ unit_term(u)}, 8, key);
}


void cache_open(const char *entry)
{
    if (!cx.cache)
    {
        return;
    }
    const char *dir = getenv("MODAL_CACHE") ? getenv("MODAL_CACHE") : ".modal-cache";
    all_terms = 0; // (the cache is opened once, before the compilation that uses it)
    all_terms_n = 0;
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
    const CacheEntry *e = find_entry(path_hash(u));
    if (!e || e->key != unit_key(u))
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
    uint64_t path = path_hash(u);
    CacheEntry *e = find_entry(path);
    if (!e)
    {
        entries_room(nentries + 1);
        e = &entries[nentries++];
    }
    *e = (CacheEntry){path, unit_key(u), names, calls};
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
