// code_cache.c (v2): the store behind the machine-code cache (study §6, F2). One file per
// program, <dir>/<hash of its path>.code.cache, beside the one of the checked files:
//
//   magic, count, then per blob: key, length, check (a hash of the blob), the blob padded to 8
//
// Read whole in one go and indexed by key (open addressing); the blobs are used where they lie.
// A blob that does not match its check is a miss, so a damaged file costs a rebuild and nothing
// else. Written aside and renamed over, as the other cache file is.
#define _XOPEN_SOURCE 700
#include "v2/compiler/backend/native/code_cache.h"
#include "v2/compiler/cx.h"
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CODE_MAGIC 0x31454443444f4dull // "MODCDE1"

typedef struct
{
    uint64_t key;
    uint64_t len; // of the blob, not counting its padding
    uint64_t check;
} BlobHead;

typedef struct
{
    uint64_t key;
    const uint8_t *blob;
    size_t len;
    uint64_t check;
    uint8_t used;  // found by a get, or made in this run
    uint8_t owned; // made in this run: blob is malloc'd
} Blob;

static Blob *blobs;
static size_t nblobs, blobs_cap;
static uint32_t *index_of; // 1 + an index in blobs (0: empty); a power of two, twice the blobs
static size_t index_cap;
static uint8_t *file_data; // what the file held: loaded blobs point into it
static char path[PATH_MAX];
static int active, dirty;
static uint32_t n_hits, n_misses;

static size_t slot_of(uint64_t key)
{
    return (size_t)((key * 0x9E3779B97F4A7C15ull) >> 20) & (index_cap - 1);
}

static void index_rebuild(size_t want)
{
    size_t cap = 1024;
    while (cap < want * 2)
    {
        cap *= 2;
    }
    free(index_of);
    index_of = (uint32_t *)calloc(cap, sizeof(uint32_t));
    index_cap = cap;
    for (size_t k = 0; k < nblobs; k++)
    {
        size_t s = slot_of(blobs[k].key);
        while (index_of[s])
        {
            s = (s + 1) & (index_cap - 1);
        }
        index_of[s] = (uint32_t)(k + 1);
    }
}

static Blob *find(uint64_t key)
{
    if (!index_cap)
    {
        return NULL;
    }
    for (size_t s = slot_of(key); index_of[s]; s = (s + 1) & (index_cap - 1))
    {
        if (blobs[index_of[s] - 1].key == key)
        {
            return &blobs[index_of[s] - 1];
        }
    }
    return NULL;
}

static void add(Blob b)
{
    if (nblobs == blobs_cap)
    {
        blobs_cap = blobs_cap ? blobs_cap * 2 : 1024;
        blobs = (Blob *)realloc(blobs, blobs_cap * sizeof(Blob));
    }
    blobs[nblobs++] = b;
    if (nblobs * 2 > index_cap)
    {
        index_rebuild(nblobs);
        return;
    }
    size_t s = slot_of(b.key);
    while (index_of[s])
    {
        s = (s + 1) & (index_cap - 1);
    }
    index_of[s] = (uint32_t)nblobs;
}

void code_cache_open(const char *entry)
{
    if (!opt.code_cache)
    {
        return;
    }
    active = cache_program_file(entry, ".code", path, sizeof(path));
    if (!active)
    {
        return;
    }
    // (a compilation done again keeps what it made: the blobs are the same by their keys)
    if (nblobs || file_data)
    {
        return;
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0)
    {
        return;
    }
    futimens(fd, NULL); // used now: the last to go when the cache is over its size
    struct stat st;
    uint64_t head[2];
    if (fstat(fd, &st) != 0 || st.st_size < 16 || read(fd, head, 16) != 16 || head[0] != CODE_MAGIC ||
        head[1] > (uint64_t)st.st_size / sizeof(BlobHead))
    {
        close(fd);
        return;
    }
    size_t size = (size_t)st.st_size - 16;
    uint8_t *data = (uint8_t *)malloc(size ? size : 1);
    int ok = data && read(fd, data, size) == (ssize_t)size;
    close(fd);
    size_t n = (size_t)head[1], at = 0;
    for (size_t k = 0; ok && k < n; k++)
    {
        BlobHead h;
        if (size - at < sizeof(h))
        {
            ok = 0;
            break;
        }
        memcpy(&h, data + at, sizeof(h));
        at += sizeof(h);
        size_t padded = (size_t)((h.len + 7) & ~7ull);
        if (h.len > size || padded > size - at)
        {
            ok = 0;
            break;
        }
        add((Blob){h.key, data + at, (size_t)h.len, h.check, 0, 0});
        at += padded;
    }
    if (!ok)
    {
        nblobs = 0; // a damaged file: none of it
        index_cap = 0;
        free(data);
        return;
    }
    file_data = data;
}

const uint8_t *code_cache_get(uint64_t key, size_t *len)
{
    Blob *b = active ? find(key) : NULL;
    if (b && hash_bytes(b->blob, b->len, 7) != b->check)
    {
        b = NULL;
    }
    if (!b)
    {
        n_misses++;
        return NULL;
    }
    n_hits++;
    b->used = 1;
    *len = b->len;
    return b->blob;
}

void code_cache_put(uint64_t key, const void *blob, size_t len)
{
    if (!active)
    {
        return;
    }
    Blob *old = find(key);
    if (old) // present and not usable (damaged): replaced
    {
        if (old->owned)
        {
            free((void *)old->blob);
        }
        uint8_t *copy = (uint8_t *)malloc(len ? len : 1);
        memcpy(copy, blob, len);
        *old = (Blob){key, copy, len, hash_bytes(copy, len, 7), 1, 1};
        dirty = 1;
        return;
    }
    uint8_t *copy = (uint8_t *)malloc(len ? len : 1);
    memcpy(copy, blob, len);
    add((Blob){key, copy, len, hash_bytes(copy, len, 7), 1, 1});
    dirty = 1;
}

void code_cache_counts(uint32_t *hits, uint32_t *misses)
{
    *hits = n_hits;
    *misses = n_misses;
}

void code_cache_save(void)
{
    if (!active)
    {
        return;
    }
    size_t kept = 0;
    for (size_t k = 0; k < nblobs; k++)
    {
        kept += blobs[k].used;
    }
    if (!dirty && kept == nblobs)
    {
        return; // what was read, all of it used
    }
    char tmp[PATH_MAX + 16];
    snprintf(tmp, sizeof(tmp), "%s.%ld", path, (long)getpid());
    FILE *f = fopen(tmp, "wb");
    if (!f)
    {
        return;
    }
    uint64_t head[2] = {CODE_MAGIC, kept};
    int ok = fwrite(head, 16, 1, f) == 1;
    static const uint8_t zero[8] = {0};
    for (size_t k = 0; ok && k < nblobs; k++)
    {
        const Blob *b = &blobs[k];
        if (!b->used)
        {
            continue;
        }
        BlobHead h = {b->key, b->len, b->check};
        size_t pad = (size_t)(-(int64_t)b->len & 7);
        ok = fwrite(&h, sizeof(h), 1, f) == 1 && (!b->len || fwrite(b->blob, b->len, 1, f) == 1) &&
             (!pad || fwrite(zero, pad, 1, f) == 1);
    }
    ok = fclose(f) == 0 && ok;
    if (!ok || rename(tmp, path) != 0)
    {
        remove(tmp);
        return;
    }
    cache_evict(path);
}
