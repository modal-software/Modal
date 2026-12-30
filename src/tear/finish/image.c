// image.c: where each piece goes, the holes, and the file (ELF, x86-64). In the file and in memory:
//   the headers, the data that nobody writes, the code         read and run
//   the data that is written; after it, what is zero           read and written, from a new page
#include "tear/finish/finish.h"
#include "tear/work/arena.h"

#include <elf.h>
#include <stdlib.h>
#include <string.h>

#define BASE 0x400000
#define PAGE 4096ull

typedef struct
{
    const TearParts *p;
    const TearReach *r;
    uint32_t *order;  // of each place, which function
    uint64_t *fn;     // where each function's piece goes, from the base
    uint64_t *data;   // ... and each piece of data
    uint64_t written; // from here on, `shift` more bytes in memory than in the file
    uint64_t shift;
    uint32_t *stop;  // of each place in the order: how many stops are before it
    uint32_t *table; // the pieces of data that are made here, `ntable` of them
    uint32_t ntable;
    TearImage *image;
} Lay;

static void *all_zero(size_t n, size_t size)
{
    void *at = calloc(n + 1, size);
    if (!at)
    {
        tear_no_memory();
    }
    return at;
}

static uint64_t up_to(uint64_t at, uint64_t align)
{
    return (at + align - 1) & ~(align - 1);
}

static uint32_t index_of(const Lay *l, uint64_t who)
{
    const TearReach *r = l->r;
    if (who < l->p->numbered)
    {
        return r->of[who] - 1;
    }
    uint32_t i = (uint32_t)(who * 0x9e3779b97f4a7c15u >> 32) & r->mask;
    while (r->fn[r->named[i] - 1].who != who)
    {
        i = (i + 1) & r->mask;
    }
    return r->named[i] - 1;
}

static void put_in_order(Lay *l)
{
    const TearParts *p = l->p;
    const TearReach *r = l->r;
    uint32_t n = 0;
    for (uint32_t i = 0; i < p->numbered; i++)
    {
        if (r->of[i])
        {
            l->order[n++] = r->of[i] - 1;
        }
    }
    uint32_t first = n;
    for (uint32_t i = 0; i < r->n; i++)
    {
        if (r->fn[i].who >= p->numbered)
        {
            l->order[n++] = i;
        }
    }
    uint32_t *a = l->order + first, m = n - first; // (a heap: no memory, and no bad case)
    for (uint32_t end = m, start = m / 2; end > 1;)
    {
        if (start)
        {
            start--;
        }
        else
        {
            uint32_t t = a[--end];
            a[end] = a[0];
            a[0] = t;
        }
        for (uint32_t i = start, c; (c = 2 * i + 1) < end; i = c)
        {
            c += c + 1 < end && p->before(p->ctx, r->fn[a[c]].who, r->fn[a[c + 1]].who);
            if (!p->before(p->ctx, r->fn[a[i]].who, r->fn[a[c]].who))
            {
                break;
            }
            uint32_t t = a[i];
            a[i] = a[c];
            a[c] = t;
        }
    }
}

static uint64_t data_size(const Lay *l, const TearData *d)
{
    return d->kind == DATA_STOPS       ? l->r->stops * sizeof(TearPlace)
           : d->kind == DATA_FUNCTIONS ? (l->r->n + 1ull) * sizeof(TearPlace)
                                       : d->size;
}

static uint64_t put_data(Lay *l, uint64_t at, uint32_t kinds)
{
    for (uint32_t i = 0; i < l->p->ndata; i++)
    {
        const TearData *d = &l->p->data[i];
        if (l->r->data[i] && kinds >> d->kind & 1)
        {
            at = up_to(at, d->align ? d->align : 1);
            l->data[i] = at;
            at += data_size(l, d);
        }
    }
    return at;
}

static void put32(uint8_t *to, uint64_t v)
{
    uint32_t x = (uint32_t)v;
    memcpy(to, &x, 4);
}

#define JOB 64
static void fill(void *ctx, uint32_t job, uint32_t worker) // JOB functions of the order
{
    (void)worker;
    Lay *l = ctx;
    TearImage *m = l->image;
    uint32_t to = l->r->n - job * JOB > JOB ? (job + 1) * JOB : l->r->n;
    for (uint32_t k = job * JOB; k < to; k++)
    {
        const TearReached *f = &l->r->fn[l->order[k]];
        const TearPiece *p = f->piece;
        uint64_t at = l->fn[l->order[k]];
        memcpy(m->file + at, p->code, p->size);
        for (uint32_t i = 0; i < p->nhole; i++)
        {
            const TearHole *h = &p->hole[i];
            uint64_t field = at + h->at, goes;
            if (h->kind == HOLE_DATA || h->kind == HOLE_DATA_LOW)
            {
                goes = l->data[h->who] + (uint64_t)h->add;
            }
            else
            {
                uint32_t to_ = index_of(l, h->who);
                goes = l->fn[to_] + l->r->fn[to_].piece->begin;
            }
            put32(m->file + field, h->kind == HOLE_DATA_LOW ? m->base + goes : goes - field - 4);
        }
        for (uint32_t j = 0; j < l->ntable; j++)
        {
            uint32_t i = l->table[j];
            const TearData *d = &l->p->data[i];
            TearPlace s = {(uint32_t)(m->base + at), {0}};
            if (d->kind == DATA_FUNCTIONS)
            {
                l->p->say(l->p->ctx, f->who, NULL, s.say);
                memcpy(m->file + l->data[i] + k * sizeof s, &s, sizeof s);
                continue;
            }
            for (uint32_t q = 0; q < p->nstop; q++)
            {
                s.at = (uint32_t)(m->base + at + p->stop[q].at);
                l->p->say(l->p->ctx, f->who, &p->stop[q], s.say);
                memcpy(m->file + l->data[i] + (l->stop[k] + q) * sizeof s, &s, sizeof s);
            }
        }
    }
}

static void headers(TearImage *m, uint64_t in_file)
{
    int parts = m->memory > m->data ? 3 : 2;
    Elf64_Ehdr e = {.e_type = ET_EXEC,
                    .e_machine = EM_X86_64,
                    .e_version = 1,
                    .e_entry = m->entry,
                    .e_phoff = sizeof e,
                    .e_ehsize = sizeof e,
                    .e_phentsize = sizeof(Elf64_Phdr),
                    .e_phnum = (uint16_t)parts,
                    .e_shentsize = sizeof(Elf64_Shdr)};
    memcpy(e.e_ident, ELFMAG, SELFMAG);
    e.e_ident[EI_CLASS] = ELFCLASS64;
    e.e_ident[EI_DATA] = ELFDATA2LSB;
    e.e_ident[EI_VERSION] = EV_CURRENT;
    Elf64_Phdr h[3] = {
        {PT_LOAD, PF_R | PF_X, 0, m->base, m->base, m->text, m->text, PAGE},
        {PT_GNU_STACK, PF_R | PF_W, 0, 0, 0, 0, 0, 16},
        {PT_LOAD, PF_R | PF_W, m->text, m->base + m->data, m->base + m->data, in_file,
         m->memory - m->data, PAGE},
    };
    memcpy(m->file, &e, sizeof e);
    memcpy(m->file + sizeof e, h, (size_t)parts * sizeof *h);
}

TearImage *tear_image(Tear *t, const TearParts *p, TearReach *r, uint64_t entry)
{
    TearImage *m = all_zero(1, sizeof *m);
    Lay l = {.p = p, .r = r, .image = m};
    l.order = all_zero(r->n, sizeof *l.order);
    l.fn = all_zero(r->n, sizeof *l.fn);
    l.stop = all_zero(r->n, sizeof *l.stop);
    l.data = all_zero(p->ndata, sizeof *l.data);
    l.table = all_zero(p->ndata, sizeof *l.table);
    for (uint32_t i = 0; i < p->ndata; i++)
    {
        if (r->data[i] && p->data[i].kind >= DATA_STOPS)
        {
            l.table[l.ntable++] = i;
        }
    }
    put_in_order(&l);
    m->base = BASE;
    uint64_t at = sizeof(Elf64_Ehdr) + 3 * sizeof(Elf64_Phdr);
    at = put_data(&l, at, 1u << DATA_FIXED | 1u << DATA_STOPS | 1u << DATA_FUNCTIONS);
    for (uint32_t k = 0, stops = 0; k < r->n; k++)
    {
        const TearPiece *piece = r->fn[l.order[k]].piece;
        l.fn[l.order[k]] = at;
        l.stop[k] = stops;
        stops += piece->nstop;
        at += piece->size;
        m->code += piece->size;
    }
    m->text = at = up_to(at, 16);
    // The same place in a page as in the file, so that the two are read from it as it is.
    m->data = at = up_to(at, PAGE) + (at & (PAGE - 1));
    at = put_data(&l, at, 1u << DATA_BYTES);
    uint64_t in_file = at - m->data;
    m->memory = put_data(&l, at, 1u << DATA_ZERO);
    m->size = m->text + in_file;
    if (m->base + m->memory <= INT32_MAX)
    {
        // (the data that is written is not where its address says, in the file)
        m->file = all_zero(m->size, 1);
        for (uint32_t i = 0; i < p->ndata; i++)
        {
            const TearData *d = &p->data[i];
            if (r->data[i] && d->kind <= DATA_BYTES)
            {
                uint64_t to = l.data[i] - (d->kind == DATA_BYTES ? m->data - m->text : 0);
                memcpy(m->file + to, d->bytes, d->size);
                for (uint32_t k = 0; k < d->ninside; k++)
                {
                    const uint64_t place = m->base + l.data[i] + d->inside[k][1];
                    memcpy(m->file + to + d->inside[k][0], &place, sizeof place);
                }
            }
            else if (r->data[i] && d->kind == DATA_FUNCTIONS)
            {
                TearPlace last = {(uint32_t)(m->base + m->text), {0}};
                memcpy(m->file + l.data[i] + r->n * sizeof last, &last, sizeof last);
            }
        }
        tear_run(t, (r->n + JOB - 1) / JOB, 1, fill, &l);
        uint32_t e = index_of(&l, entry);
        m->entry = m->base + l.fn[e] + r->fn[e].piece->begin;
        headers(m, in_file);
    }
    free(l.order);
    free(l.fn);
    free(l.stop);
    free(l.table);
    free(l.data);
    if (!m->file)
    {
        free(m);
        return NULL;
    }
    return m;
}

void tear_image_free(TearImage *i)
{
    if (i)
    {
        free(i->file);
        free(i);
    }
}
