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
    s->region = r;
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

// Twice the buckets, each chain read from its newest and kept in that order: a name's symbols stay
// in the order a lookup finds them.
static void scope_grow(Scope *s)
{
    uint32_t old_n = s->mask + 1, n = old_n * 2;
    Region *r = s->region;
    Sym **buckets = REGION_ZNEW(r, Sym *, n);
    Sym **tails = REGION_ZNEW(r, Sym *, n);
    for (uint32_t i = 0; i < old_n; i++)
    {
        for (Sym *x = s->buckets[i], *next; x; x = next)
        {
            next = x->next;
            uint32_t b = x->hash & (n - 1);
            x->next = NULL;
            if (tails[b])
            {
                tails[b]->next = x;
            }
            else
            {
                buckets[b] = x;
            }
            tails[b] = x;
        }
    }
    s->buckets = buckets;
    s->mask = n - 1;
}

void scope_insert(Scope *s, Sym *sym)
{
    if (++s->count > 2 * (s->mask + 1))
    {
        scope_grow(s);
    }
    Sym **b = &s->buckets[sym->hash & s->mask];
    sym->next = *b;
    *b = sym;
}
