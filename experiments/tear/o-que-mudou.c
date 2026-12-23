// o-que-mudou.c: quanto custa achar o que mudou num arquivo desde a última compilação.
// O texto é cortado em declarações (uma linha que começa na coluna 0 e não é `}`), cada uma ganha um
// resumo de 64 bits do seu texto, sem a posição, e o resumo é procurado na tabela da vez anterior.
//   gcc -O2 -march=x86-64-v3 -pthread experiments/tear/o-que-mudou.c -o /tmp/o && /tmp/o ANTES DEPOIS
#include <immintrin.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct
{
    uint64_t h;
    uint32_t at, len;
} Piece;
typedef struct
{
    const uint8_t *s;
    size_t a, b, n; // o pedaço [a, b) deste operário
    Piece *out;
    const uint64_t *old;
    uint64_t mask;
    size_t changed;
} Job;

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e6 + (double)t.tv_nsec * 1e-3;
}

static int starts(const uint8_t *s, size_t i) // começa uma declaração em i (depois de um '\n')?
{
    uint8_t c = s[i];
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '[' || c == '*';
}

static uint64_t hash(const uint8_t *p, size_t n)
{
    uint64_t h = n * 0x9E3779B97F4A7C15ull;
    for (; n >= 8; p += 8, n -= 8)
    {
        uint64_t v;
        memcpy(&v, p, 8);
        unsigned __int128 m = (unsigned __int128)(h ^ v) * 0xD6E8FEB86659FD93ull;
        h = (uint64_t)m ^ (uint64_t)(m >> 64);
    }
    uint64_t v = 0;
    memcpy(&v, p, n);
    unsigned __int128 m = (unsigned __int128)(h ^ v ^ 1) * 0xD6E8FEB86659FD93ull;
    h = (uint64_t)m ^ (uint64_t)(m >> 64);
    return h ? h : 1;
}

static void piece(Job *j, size_t from, size_t to)
{
    uint64_t h = hash(j->s + from, to - from);
    j->out[j->n++] = (Piece){h, (uint32_t)from, (uint32_t)(to - from)};
    if (j->old)
    {
        uint64_t k = h & j->mask;
        while (j->old[k] && j->old[k] != h)
        {
            k = (k + 1) & j->mask;
        }
        j->changed += !j->old[k];
    }
}

static void *job(void *p)
{
    Job *j = p;
    const __m256i nl = _mm256_set1_epi8('\n');
    size_t from = j->a;
    j->n = j->changed = 0;
    for (size_t i = j->a; i < j->b; i += 32)
    {
        uint32_t m = (uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(nl, _mm256_loadu_si256((const void *)(j->s + i))));
        for (; m; m &= m - 1)
        {
            size_t at = i + (size_t)__builtin_ctz(m) + 1;
            if (at < j->b && starts(j->s, at))
            {
                piece(j, from, at);
                from = at;
            }
        }
    }
    if (from < j->b)
    {
        piece(j, from, j->b);
    }
    return NULL;
}

static uint8_t *load(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f)
    {
        perror(path), exit(1);
    }
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    rewind(f);
    uint8_t *s = calloc(*n + 64, 1);
    if (fread(s, 1, *n, f) != *n)
    {
        exit(1);
    }
    fclose(f);
    return s;
}

static size_t all(const uint8_t *s, size_t n, int T, Piece *out, const uint64_t *old, uint64_t mask, size_t *changed)
{
    Job j[16];
    pthread_t t[16];
    size_t a = 0;
    for (int i = 0; i < T; i++)
    {
        size_t b = i == T - 1 ? n : n / (size_t)T * (size_t)(i + 1);
        while (b < n && !(s[b - 1] == '\n' && starts(s, b)))
        {
            b++;
        }
        j[i] = (Job){s, a, b, 0, out + a / 2, old, mask, 0};
        a = b;
    }
    for (int i = 1; i < T; i++)
    {
        pthread_create(&t[i], NULL, job, &j[i]);
    }
    job(&j[0]);
    size_t k = 0;
    *changed = 0;
    for (int i = 0; i < T; i++)
    {
        if (i)
        {
            pthread_join(t[i], NULL);
        }
        memmove(out + k, j[i].out, j[i].n * sizeof(Piece));
        k += j[i].n;
        *changed += j[i].changed;
    }
    return k;
}

int main(int argc, char **argv)
{
    if (argc != 3)
    {
        return 2;
    }
    size_t na, nb, c;
    uint8_t *a = load(argv[1], &na), *b = load(argv[2], &nb);
    size_t most = (na > nb ? na : nb) / 2 + 64;
    Piece *p = calloc(most, sizeof(Piece));
    size_t n = all(a, na, 1, p, NULL, 0, &c);
    uint64_t mask = 1;
    while (mask < 2 * n)
    {
        mask *= 2;
    }
    uint64_t *old = calloc(mask--, 8);
    for (size_t i = 0; i < n; i++)
    {
        uint64_t k = p[i].h & mask;
        while (old[k] && old[k] != p[i].h)
        {
            k = (k + 1) & mask;
        }
        old[k] = p[i].h;
    }
    for (int T = 1; T <= 4; T *= 2)
    {
        double best = 1e18;
        for (int r = 0; r < 200; r++)
        {
            double t = now();
            n = all(b, nb, T, p, old, mask, &c);
            t = now() - t;
            best = t < best ? t : best;
        }
        printf("%d thread(s): %zu declarations, %zu changed, %7.1f us (%.1f GB/s)\n", T, n, c, best, (double)nb / best / 1e3);
    }
    return 0;
}
