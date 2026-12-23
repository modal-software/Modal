// scope.c (v3): see scope.h.
#include "v3/sema/scope.h"

#include <string.h>

#define CHECK (&regions[REGION_CHECK])

// 8 bytes at a time with multiply-mix steps; enough to spread names (not cryptographic).
uint64_t sym_hash(const void *data, size_t len, uint64_t seed)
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

int sym_order(const void *a, const void *b)
{
    uint32_t x = (*(Sym *const *)a)->id, y = (*(Sym *const *)b)->id;
    return (x > y) - (x < y);
}

Scope *scope_new(Sym *owner, uint32_t nbuckets)
{
    uint32_t shift = 32;
    while (1ull << (32 - shift) < nbuckets)
    {
        shift--;
    }
    Scope *s = REGION_ZNEW(CHECK, Scope, 1);
    s->owner = owner;
    s->shift = shift;
    s->buckets = REGION_ZNEW(CHECK, Sym *, 1ull << (32 - shift));
    return s;
}

static Sym **bucket_of(const Scope *s, uint32_t hash)
{
    return &s->buckets[(uint64_t)hash >> s->shift];
}

static Sym *find_hashed(const Scope *s, uint32_t hash, const char *name, uint32_t len)
{
    for (Sym *x = *bucket_of(s, hash); x; x = x->next)
    {
        if (x->hash == hash && x->len == len && memcmp(x->name, name, len) == 0)
        {
            return x;
        }
    }
    return NULL;
}

_Thread_local struct Reads *scope_asked;

Sym *scope_find(const Scope *s, const char *name, uint32_t len)
{
    Sym *found = find_hashed(s, (uint32_t)sym_hash(name, len, 0), name, len);
    if (scope_asked)
    {
        scope_told(scope_asked, s, name, len, found);
    }
    return found;
}

Sym *scope_same(const Scope *s, const Sym *sym)
{
    return find_hashed(s, sym->hash, sym->name, sym->len);
}

// Twice the buckets, each chain read from its newest and kept in that order: a name's symbols stay
// in the order a lookup finds them.
static void scope_grow(Scope *s)
{
    uint32_t old_n = 1u << (32 - s->shift);
    Sym **old = s->buckets;
    s->buckets = REGION_ZNEW(CHECK, Sym *, 2 * (size_t)old_n);
    s->shift--;
    for (uint32_t i = 0; i < old_n; i++)
    {
        Sym **tail[2] = {&s->buckets[2 * i], &s->buckets[2 * i + 1]};
        for (Sym *x = old[i], *next; x; x = next)
        {
            next = x->next;
            Sym ***t = &tail[bucket_of(s, x->hash) - &s->buckets[2 * i]];
            x->next = NULL;
            **t = x;
            *t = &x->next;
        }
    }
}

void scope_insert(Scope *s, Sym *sym)
{
    if (++s->count > 2ull << (32 - s->shift))
    {
        scope_grow(s);
    }
    Sym **b = bucket_of(s, sym->hash);
    sym->next = *b;
    *b = sym;
}
