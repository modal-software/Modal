// scope.c (v3): see scope.h.
#include "v3/sema/scope.h"

#include <string.h>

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

Scope *scope_new(Region *r, Sym *owner, uint32_t nbuckets)
{
    uint32_t n = 1;
    while (n < nbuckets)
    {
        n <<= 1;
    }
    Scope *s = REGION_NEW(r, Scope, 1);
    s->owner = owner;
    s->mask = n - 1;
    s->buckets = REGION_ZNEW(r, Sym *, n);
    return s;
}

Sym *scope_find(const Scope *s, const char *name, uint32_t len)
{
    uint32_t hash = (uint32_t)sym_hash(name, len, 0);
    for (Sym *x = s->buckets[hash & s->mask]; x; x = x->next)
    {
        if (x->hash == hash && x->len == len && memcmp(x->name, name, len) == 0)
        {
            return x;
        }
    }
    return NULL;
}

void scope_insert(Scope *s, Sym *sym)
{
    Sym **b = &s->buckets[sym->hash & s->mask];
    sym->next = *b;
    *b = sym;
}
