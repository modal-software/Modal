// scan.c: see scan.h. Names and blanks are read 16 bytes at a time, where the processor can.
#include "v4/text/scan.h"

#include "tear/tape/line.h"

#include <string.h>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

#define SLOTS 128
static struct
{
    uint64_t hash;
    uint8_t kind, type;
} words[SLOTS];

enum
{
    LETTER = 1,
    DIGIT = 2
};
static uint8_t class_of[256];
static uint16_t longs[256]; // of the words that begin with this byte: how long they are

// Of a sign: what it is alone, and with a `=` after it.
static const uint8_t with_equal[256] = {
    [':'] = T_DEFINE, ['='] = T_EQ, ['!'] = T_NE, ['<'] = T_LE, ['>'] = T_GE};
static uint8_t signs_of[256];

static uint32_t name_length(const char *p)
{
    uint32_t n = 0;
#if defined(__SSE2__)
    for (;; n += 16)
    {
        __m128i x = _mm_loadu_si128((const __m128i *)(p + n));
        __m128i l = _mm_sub_epi8(_mm_or_si128(x, _mm_set1_epi8(32)), _mm_set1_epi8('a'));
        __m128i d = _mm_sub_epi8(x, _mm_set1_epi8('0'));
        l = _mm_cmpeq_epi8(_mm_min_epu8(l, _mm_set1_epi8(25)), l);
        d = _mm_cmpeq_epi8(_mm_min_epu8(d, _mm_set1_epi8(9)), d);
        __m128i in = _mm_or_si128(_mm_or_si128(l, d), _mm_cmpeq_epi8(x, _mm_set1_epi8('_')));
        uint32_t out = (uint32_t)_mm_movemask_epi8(in) ^ 0xffff;
        if (out)
        {
            return n + (uint32_t)__builtin_ctz(out);
        }
    }
#else
    while (class_of[(uint8_t)p[n]])
    {
        n++;
    }
    return n;
#endif
}

uint32_t scan_name(const char *p, uint64_t *hash)
{
    uint32_t n = name_length(p), i = 0;
    uint64_t h = n * 0x9e3779b97f4a7c15u, v;
    for (; i < n; i += 8)
    {
        memcpy(&v, p + i, 8);
        v &= n - i >= 8 ? ~0ull : ~0ull >> (64 - (n - i) * 8);
        h = (h ^ v) * 0xff51afd7ed558ccdu;
        h ^= h >> 32;
    }
    *hash = h;
    return n;
}

int scan_is_name(char c)
{
    return class_of[(uint8_t)c] != 0;
}

uint64_t scan_hash(const char *name)
{
    char b[64] = {0};
    uint64_t h;
    memcpy(b, name, strlen(name));
    scan_name(b, &h);
    return h;
}

static void word(const char *name, int kind, int type)
{
    uint64_t h = scan_hash(name);
    uint32_t i = (uint32_t)(h >> 32) % SLOTS;
    while (words[i].kind)
    {
        i = (i + 1) % SLOTS;
    }
    words[i].hash = h;
    words[i].kind = (uint8_t)kind;
    words[i].type = (uint8_t)type;
    longs[(uint8_t)*name] |= (uint16_t)(1u << strlen(name));
}

void scan_words(void)
{
    static const char *const reserved[] = {
        "as",    "fun",   "use",   "asm",   "val",    "test",     "defer",    "alias",   "union",
        "async", "await", "write", "const", "struct", "autofree", "comptime", "volatile"};
    for (int c = 0; c < 256; c++)
    {
        int letter = (c | 32) >= 'a' && (c | 32) <= 'z' && c < 128;
        signs_of[c] = c && c < 128 && strchr("(){}[]:,;.=<>+-*/!&", c) ? (uint8_t)c : T_STRANGE;
        class_of[c] = letter || c == '_' ? LETTER : c >= '0' && c <= '9' ? DIGIT : 0;
    }
    for (uint32_t i = 0; i < sizeof reserved / sizeof *reserved; i++)
    {
        word(reserved[i], T_RESERVED, 0);
    }
    word("if", T_IF, 0);
    word("else", T_ELSE, 0);
    word("for", T_FOR, 0);
    word("return", T_RETURN, 0);
    word("and", T_AND, 0);
    word("or", T_OR, 0);
    word("import", T_IMPORT, 0);
    for (int ty = TY_BOOL; ty <= TY_I64; ty++)
    {
        word(tear_type_name[ty], T_NAME, ty);
    }
    word("int", T_NAME, TY_I32);
}

static int hex_digit(int c)
{
    return c >= '0' && c <= '9'                 ? c - '0'
           : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10
                                                : -1;
}

static const char *number(Scan *s, const char *p)
{
    int base = 10;
    uint64_t v = 0;
    s->kind = T_NUMBER;
    if (*p == '0' && (p[1] | 32) == 'x' && hex_digit(p[2]) >= 0)
    {
        base = 16;
        p += 2;
    }
    for (;; p++)
    {
        int d = hex_digit(*p);
        if (*p == '_' && hex_digit(p[1]) >= 0 && hex_digit(p[1]) < base)
        {
            continue;
        }
        if (d < 0 || d >= base)
        {
            break;
        }
        if (v > (UINT64_MAX - (uint64_t)d) / (uint64_t)base)
        {
            s->kind = T_STRANGE;
        }
        v = v * (uint64_t)base + (uint64_t)d;
    }
    if (*p == '.' && (class_of[(uint8_t)p[1]] & DIGIT))
    {
        s->kind = T_STRANGE;
    }
    s->number = v;
    return p;
}

static const char *after_text(const char *p) // after the `"` that begins it
{
    while (*p && *p != '"')
    {
        p += *p == '\\' && p[1] ? 2 : 1;
    }
    return p;
}

static const char *after_block(const char *p, const char **line) // -{ ... }-
{
    p += 2;
    while (*p && !(*p == '}' && p[1] == '-'))
    {
        *line = *p == '\n' ? p : *line;
        p++;
    }
    return p + (*p ? 2 : 0);
}

void scan_next(Scan *s)
{
    const char *p = s->p, *line = NULL;
    for (;;)
    {
        while (*p == ' ' || *p == '\t' || *p == '\r')
        {
            p++;
        }
        if (*p == '\n')
        {
            line = p++;
        }
        else if (*p == '-' && p[1] == '-')
        {
            while (*p && *p != '\n')
            {
                p++;
            }
        }
        else if (*p == '-' && p[1] == '{')
        {
            const char *open = p;
            p = after_block(p, &line);
            if (!*p && p[-1] != '-') // nothing closes it
            {
                s->at = (uint32_t)(open - s->text);
                s->len = 2;
                s->line = 1;
                s->kind = T_STRANGE;
                s->p = p;
                return;
            }
        }
        else
        {
            break;
        }
    }
    const char *from = p;
    uint8_t c = (uint8_t)*p;
    s->at = (uint32_t)(p - s->text);
    s->line = line != NULL;
    s->type = 0;
    if (class_of[c] & LETTER)
    {
        s->len = scan_name(p, &s->hash);
        s->p = p + s->len;
        s->kind = T_NAME;
        if (s->len < 9 && longs[c] >> s->len & 1)
        {
            for (uint32_t i = (uint32_t)(s->hash >> 32) % SLOTS; words[i].kind; i = (i + 1) % SLOTS)
            {
                if (words[i].hash == s->hash)
                {
                    s->kind = words[i].kind;
                    s->type = words[i].type;
                    break;
                }
            }
        }
        return;
    }
    if (class_of[c] & DIGIT)
    {
        p = number(s, p);
    }
    else if (c == '"')
    {
        p = after_text(p + 1);
        s->kind = *p ? T_TEXT : T_STRANGE;
        p += *p != 0;
    }
    else if (!c)
    {
        s->kind = T_END;
    }
    else
    {
        uint8_t next = (uint8_t)p[1], two = next == '=' ? with_equal[c] : 0;
        two = next == '.' && c == '.' ? T_RANGE : next == '>' && c == '-' ? T_STRANGE : two;
        s->kind = two ? two : signs_of[c];
        p += two ? 2 : 1;
    }
    s->len = (uint32_t)(p - from);
    s->p = p;
}

void scan_from(Scan *s, uint32_t at)
{
    s->p = s->text + at;
    scan_next(s);
}

uint32_t scan_close(const char *text, uint32_t len, uint32_t at)
{
    const char *p = text + at, *line = NULL;
    for (uint32_t open = 1;;)
    {
#if defined(__SSE2__)
        __m128i x = _mm_loadu_si128((const __m128i *)p);
        __m128i a = _mm_or_si128(_mm_cmpeq_epi8(x, _mm_set1_epi8('{')),
                                 _mm_cmpeq_epi8(x, _mm_set1_epi8('}')));
        __m128i b = _mm_or_si128(_mm_cmpeq_epi8(x, _mm_set1_epi8('"')),
                                 _mm_cmpeq_epi8(x, _mm_set1_epi8('-')));
        uint32_t k = (uint32_t)_mm_movemask_epi8(_mm_or_si128(a, b));
        if (!k)
        {
            p += 16;
            if (p - text >= (ptrdiff_t)len)
            {
                return 0;
            }
            continue;
        }
        p += __builtin_ctz(k);
#endif
        if (p - text >= (ptrdiff_t)len)
        {
            return 0;
        }
        if (*p == '}' && !--open)
        {
            return (uint32_t)(p - text);
        }
        if (*p == '"')
        {
            p = after_text(p + 1);
        }
        else if (*p == '-' && p[1] == '-')
        {
            while (*p && *p != '\n')
            {
                p++;
            }
            continue;
        }
        else if (*p == '-' && p[1] == '{')
        {
            p = after_block(p, &line);
            continue;
        }
        open += *p == '{';
        p++;
    }
}

static void over_brackets(Scan *s) // to after the one that closes the one in hand
{
    uint32_t open = 0;
    do
    {
        open += s->kind == '(' || s->kind == '[';
        open -= s->kind == ')' || s->kind == ']';
        scan_next(s);
    } while (open && s->kind != T_END);
}

void scan_over_type(Scan *s)
{
    while (s->kind == '*' || s->kind == '[')
    {
        if (s->kind == '[')
        {
            over_brackets(s);
        }
        else
        {
            scan_next(s);
        }
    }
    const Scan name = *s;
    if (s->kind == T_NAME)
    {
        scan_next(s);
    }
    while (s->kind == '.' && !s->line)
    {
        scan_next(s);
        scan_next(s);
    }
    if (s->kind == '(' && !s->line)
    {
        over_brackets(s);
        if (s->kind == ':' && name.len == 8 && !memcmp(name.text + name.at, "function", 8))
        {
            scan_next(s);
            scan_over_type(s);
        }
    }
}
