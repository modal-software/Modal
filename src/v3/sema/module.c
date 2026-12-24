// module.c (v3): files, domains and visibility; see module.h. This is what v2's sema/module.c
// does before any body is checked. Everything it makes is cut from REGION_CHECK (the texts from
// REGION_SOURCE); nothing is global: the state is the ModuleSet.
#define _XOPEN_SOURCE 700
#include "v3/sema/module.h"
#include "v3/sema/front.h"
#include "v3/syntax/parser.h"
#include "v3/syntax/token.h"

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK (&regions[REGION_CHECK])
#define CHAIN_MAX 32
#define FOLLOW_MAX 8

static Mod *import_of(const ModuleSet *ms, const Mod *m, const Node *import);

// ---- small helpers -----------------------------------------------------------------------------

static const char *str_n(const char *s, size_t n)
{
    char *copy = REGION_NEW(CHECK, char, n + 1);
    memcpy(copy, s, n);
    copy[n] = 0;
    return copy;
}

static const char *fmt(const char *format, ...)
{
    char buf[2 * PATH_MAX + 64];
    va_list ap;
    va_start(ap, format);
    int n = vsnprintf(buf, sizeof(buf), format, ap);
    va_end(ap);
    return str_n(buf, n < 0 ? 0 : (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1);
}

static const char *base_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static const char *tok_chars(const Mod *m, uint32_t tok)
{
    return res_chars(&m->r, tok);
}

static uint32_t tok_len(const Mod *m, uint32_t tok)
{
    return res_tok(&m->r, tok)->len;
}

static int tok_word(const Mod *m, uint32_t tok, const char *word)
{
    size_t n = strlen(word);
    return tok_len(m, tok) == n && memcmp(tok_chars(m, tok), word, n) == 0;
}

static void mod_error(Mod *m, DiagCode code, uint32_t tok, const char *a0, const char *a1,
                      const char *a2, const char *a3)
{
    const Token *t = res_tok(&m->r, tok);
    m->r.errors++;
    diag_report(&(Diag){.code = code,
                        .at = {m->file, t->start, t->start + (t->len ? t->len : 1)},
                        .args = {a0, a1, a2, a3}});
}

// ---- paths: the one place a unit's canonical name is made --------------------------------------

size_t path_normalize(ModuleSet *ms, const char *path, char *out, size_t cap)
{
    size_t n = 0;
    if (path[0] != '/')
    {
        if (!ms->cwd_len)
        {
            if (!getcwd(ms->cwd, sizeof(ms->cwd)))
            {
                return 0;
            }
            ms->cwd_len = strlen(ms->cwd);
        }
        if (ms->cwd_len >= cap)
        {
            return 0;
        }
        memcpy(out, ms->cwd, ms->cwd_len);
        n = ms->cwd_len;
        if (n == 1)
        {
            n = 0; // cwd is "/": components are appended as "/name"
        }
    }
    const char *c = path;
    while (*c)
    {
        while (*c == '/')
        {
            c++;
        }
        const char *part = c;
        while (*c && *c != '/')
        {
            c++;
        }
        size_t len = (size_t)(c - part);
        if (len == 0 || (len == 1 && part[0] == '.'))
        {
            continue;
        }
        if (len == 2 && part[0] == '.' && part[1] == '.')
        {
            while (n > 0 && out[n - 1] != '/')
            {
                n--;
            }
            if (n > 0)
            {
                n--;
            }
            continue;
        }
        if (n + 1 + len >= cap)
        {
            return 0;
        }
        out[n++] = '/';
        memcpy(out + n, part, len);
        n += len;
    }
    if (n == 0)
    {
        out[n++] = '/';
    }
    out[n] = 0;
    return n;
}

void domain_name_of(const char *canon, const char **name, uint32_t *len)
{
    const char *base = base_name(canon);
    const char *end = base > canon + 1 ? base - 1 : canon + 1; // the folder, without its last '/'
    const char *start = end;
    while (start > canon && start[-1] != '/')
    {
        start--;
    }
    if (end <= canon + 1 && base <= canon + 1)
    {
        start = end = canon + strlen(canon); // the root: no name
    }
    *name = start;
    *len = (uint32_t)(end - start);
}

void unit_name_of(const char *canon, const char **name, uint32_t *len)
{
    const char *base = base_name(canon);
    if (strcmp(base, "mod.modal") == 0)
    {
        domain_name_of(canon, name, len);
        return;
    }
    const char *dot = strrchr(base, '.');
    *name = base;
    *len = (uint32_t)(dot ? dot - base : (ptrdiff_t)strlen(base));
}

FileId file_id(const struct stat *st)
{
    return (FileId){(uint64_t)st->st_dev, (uint64_t)st->st_ino, (uint64_t)st->st_size,
                    (uint64_t)st->st_mtim.tv_sec * 1000000000 + (uint64_t)st->st_mtim.tv_nsec,
                    (uint64_t)st->st_ctim.tv_sec * 1000000000 + (uint64_t)st->st_ctim.tv_nsec};
}

const char *source_read(const char *path, size_t *len, FileId *id)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
    {
        return NULL;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
    {
        close(fd);
        return NULL;
    }
    size_t size = (size_t)st.st_size;
    // One byte past the end is a 0: the scanner stops on it without a length check.
    char *buf = REGION_NEW(&regions[REGION_SOURCE], char, size + 1);
    size_t got = 0;
    while (got < size)
    {
        ssize_t r = read(fd, buf + got, size - got);
        if (r <= 0)
        {
            break;
        }
        got += (size_t)r;
    }
    close(fd);
    buf[got] = 0;
    *len = strlen(buf); // a stray NUL byte ends the source
    if (id)
    {
        *id = file_id(&st);
    }
    return buf;
}

// ---- the indexes: 1 + a position, open addressing ----------------------------------------------

#define NO_HASH UINT64_MAX
typedef uint64_t (*HashOf)(const ModuleSet *ms, uint32_t pos);

static void index_put(PosIndex *x, uint64_t h, uint32_t pos)
{
    uint32_t i = (uint32_t)h & (x->cap - 1);
    while (x->slot[i])
    {
        i = (i + 1) & (x->cap - 1);
    }
    x->slot[i] = pos + 1;
}

// Adds item `pos` (the items before it are in): grown (and every item put back) when it is half
// full.
static void index_add(const ModuleSet *ms, PosIndex *x, uint32_t pos, HashOf hash)
{
    if (2 * (size_t)(pos + 1) > x->cap)
    {
        uint32_t cap = x->cap ? x->cap : 64;
        while (cap < 4 * (size_t)(pos + 1))
        {
            cap *= 2;
        }
        x->slot = REGION_ZNEW(CHECK, uint32_t, cap);
        x->cap = cap;
        for (uint32_t i = 0; i < pos; i++)
        {
            uint64_t h = hash(ms, i);
            if (h != NO_HASH)
            {
                index_put(x, h, i);
            }
        }
    }
    uint64_t h = hash(ms, pos);
    if (h != NO_HASH)
    {
        index_put(x, h, pos);
    }
}

static uint64_t hash_path(const ModuleSet *ms, uint32_t pos)
{
    const Mod *m = ms->mods.data[pos];
    return sym_hash(m->canon, m->canon_len, 7);
}

static uint64_t hash_inode(const ModuleSet *ms, uint32_t pos)
{
    const Mod *m = ms->mods.data[pos];
    if (!m->dev && !m->ino)
    {
        return NO_HASH; // made from text: it has no file
    }
    uint64_t k[2] = {m->dev, m->ino};
    return sym_hash(k, sizeof(k), 8);
}

static uint64_t hash_domain(const ModuleSet *ms, uint32_t pos)
{
    const Domain *d = &ms->domains.data[pos];
    return sym_hash(d->dir, d->dir_len, 9);
}

static Mod *by_canon(const ModuleSet *ms, const char *canon, size_t len)
{
    const PosIndex *x = &ms->by_path;
    if (!x->cap)
    {
        return NULL;
    }
    for (uint32_t i = (uint32_t)sym_hash(canon, len, 7) & (x->cap - 1); x->slot[i];
         i = (i + 1) & (x->cap - 1))
    {
        Mod *m = ms->mods.data[x->slot[i] - 1];
        if (m->canon_len == len && memcmp(m->canon, canon, len) == 0)
        {
            return m;
        }
    }
    return NULL;
}

static Mod *by_file(const ModuleSet *ms, uint64_t dev, uint64_t ino)
{
    const PosIndex *x = &ms->by_inode;
    if (!x->cap)
    {
        return NULL;
    }
    uint64_t k[2] = {dev, ino};
    for (uint32_t i = (uint32_t)sym_hash(k, sizeof(k), 8) & (x->cap - 1); x->slot[i];
         i = (i + 1) & (x->cap - 1))
    {
        Mod *m = ms->mods.data[x->slot[i] - 1];
        if (m->dev == dev && m->ino == ino)
        {
            return m;
        }
    }
    return NULL;
}

static uint32_t domain_intern(ModuleSet *ms, const char *dir, size_t len)
{
    PosIndex *x = &ms->domain_by_path;
    for (uint32_t i = x->cap ? (uint32_t)sym_hash(dir, len, 9) & (x->cap - 1) : 0;
         x->cap && x->slot[i]; i = (i + 1) & (x->cap - 1))
    {
        const Domain *d = &ms->domains.data[x->slot[i] - 1];
        if (d->dir_len == len && memcmp(d->dir, dir, len) == 0)
        {
            return x->slot[i] - 1;
        }
    }
    Domain d = {.dir = str_n(dir, len), .dir_len = (uint32_t)len};
    const char *slash = strrchr(d.dir, '/');
    d.name = slash ? slash + 1 : d.dir;
    d.name_len = (uint32_t)strlen(d.name);
    VEC_PUSH(CHECK, &ms->domains, d);
    index_add(ms, x, ms->domains.len - 1, hash_domain);
    return ms->domains.len - 1;
}

// ---- the numbers of the errors -----------------------------------------------------------------
//
// An error is its name and the file it is written in. The number a program carries for it is a hash
// of the two, so that neither another error, nor another file, nor where the project is changes it,
// and what was made of a function stays good. Two names may hash alike: both are hashed again,
// until each number is of one (a few in a hundred thousand errors), and those are remembered.

enum
{
    ERROR_STD = 1 << 30, // std's have this bit: a file of std may come when numbers were given
    ERROR_FIRST = 16,    // (below: nil, and std's panics)
};

// A file in the program: as it is reached from the folder of the first one, which has no name.
static uint64_t place_name(const ModuleSet *ms, const Mod *m)
{
    if (!m->id)
    {
        return 0;
    }
    const Domain *own = &ms->domains.data[m->domain],
                 *root = &ms->domains.data[mod_at(ms, 0)->domain];
    const char *base = base_name(m->canon);
    size_t base_len = m->canon_len - (size_t)(base - m->canon);
    if (m->in_std)
    {
        return sym_hash(base, base_len, 1);
    }
    uint32_t same = 0, up = 0; // the folders the two have in common, and those to leave
    for (uint32_t i = 0; i <= own->dir_len && i <= root->dir_len; i++)
    {
        char a = i < own->dir_len ? own->dir[i] : '/', b = i < root->dir_len ? root->dir[i] : '/';
        if (a != b)
        {
            break;
        }
        same = a == '/' ? i + 1 : same;
    }
    for (uint32_t i = same; i < root->dir_len; i++)
    {
        up += i == same || root->dir[i] == '/';
    }
    return sym_hash(m->canon + (same < m->canon_len ? same : 0), m->canon_len - same, 2 + up);
}

static uint32_t error_hash(const ModuleSet *ms, const Sym *s, uint32_t salt)
{
    const Mod *m = mod_at(ms, s->unit);
    uint64_t h = sym_hash(s->name, s->len, m->name + salt * 0x9E3779B97F4A7C15ull);
    return (m->in_std ? ERROR_STD : 0) | (uint32_t)(h & (ERROR_STD - 1));
}

// 1 to 7 for std's panics (std/panic.modal: `division: error`, ...), in the file's order; or 0.
static uint32_t panic_number(const ModuleSet *ms, const Sym *s)
{
    static const char *const panics[] = {
#define PANIC(name) #name,
#include "v3/defs/panic.def"
#undef PANIC
    };
    const Unit *u = &mod_at(ms, s->unit)->unit;
    if (!mod_at(ms, s->unit)->in_std || s->owner || u->name_len != 5 ||
        memcmp(u->name, "panic", 5) != 0)
    {
        return 0;
    }
    for (uint32_t k = 0; k < sizeof(panics) / sizeof(panics[0]); k++)
    {
        if (s->len == strlen(panics[k]) && memcmp(s->name, panics[k], s->len) == 0)
        {
            return k + 1;
        }
    }
    return 0;
}

static int by_sym(const void *a, const void *b)
{
    uintptr_t x = (uintptr_t)((const ErrorName *)a)->sym,
              y = (uintptr_t)((const ErrorName *)b)->sym;
    return (x > y) - (x < y);
}

uint32_t error_id(const ModuleSet *ms, const Sym *s)
{
    uint32_t n = panic_number(ms, s);
    if (!n && ms->moved.len)
    {
        const ErrorName *e =
            bsearch(&(ErrorName){.sym = s}, ms->moved.data, ms->moved.len, sizeof(*e), by_sym);
        n = e ? e->number : 0;
    }
    return n ? n : error_hash(ms, s, 0);
}

static int by_number(const void *a, const void *b)
{
    const ErrorName *x = a, *y = b;
    return (x->number > y->number) - (x->number < y->number);
}

// Each error has a number of its own. Those of the units below `from` have theirs already.
static void errors_apart(ModuleSet *ms, uint32_t from)
{
    uint32_t n = 0, again = 1;
    for (uint32_t i = 0; i < ms->mods.len; i++)
    {
        n += mod_at(ms, i)->r.names.len;
    }
    ErrorName *all = REGION_NEW(CHECK, ErrorName, n + 1);
    n = 0;
    for (uint32_t i = 0; i < ms->mods.len; i++)
    {
        const Mod *m = mod_at(ms, i);
        for (uint32_t k = 0; !m->broken && k < m->r.names.len; k++) // (broken: twice the same)
        {
            const Sym *s = m->r.names.data[k];
            if (!panic_number(ms, s))
            {
                all[n++] = (ErrorName){s, error_id(ms, s), 0};
            }
        }
    }
    while (again)
    {
        again = 0;
        qsort(all, n, sizeof(*all), by_number);
        for (uint32_t i = 0, end; i < n; i = end)
        {
            for (end = i + 1; end < n && all[end].number == all[i].number; end++)
            {
            }
            for (uint32_t k = i; (end > i + 1 || all[i].number < ERROR_FIRST) && k < end; k++)
            {
                if (all[k].sym->unit >= from)
                {
                    again = 1;
                    all[k].number = error_hash(ms, all[k].sym, ++all[k].salt);
                }
            }
        }
    }
    for (uint32_t i = 0; i < n; i++)
    {
        if (all[i].salt)
        {
            VEC_PUSH(CHECK, &ms->moved, all[i]);
        }
    }
    if (ms->moved.len)
    {
        qsort(ms->moved.data, ms->moved.len, sizeof(ErrorName), by_sym);
    }
    ms->names = all;
    ms->nnames = n;
}

// ---- loading a unit ----------------------------------------------------------------------------

void modules_init(ModuleSet *ms, const char *std_dir)
{
    *ms = (ModuleSet){0};
    if (std_dir)
    {
        char canon[PATH_MAX];
        size_t n = path_normalize(ms, std_dir, canon, sizeof(canon));
        ms->std_dir = n ? str_n(canon, n) : NULL;
    }
    // type and assert are always wanted: typeof and the type functions find std's type without a
    // name
    ms->std_want[0].name = "type";
    ms->std_want[0].len = 4;
    ms->std_want[1].name = "assert";
    ms->std_want[1].len = 6;
    ms->std_nwant = 2;
}

// A unit from its text, read from disk or made by the compiler: scanned, parsed and declared (or
// that was done `ahead`).
static Mod *mod_make(ModuleSet *ms, const char *path, const char *canon, size_t canon_len,
                     const char *src, size_t len, uint64_t dev, uint64_t ino, Ahead *ahead)
{
    Mod *m = REGION_ZNEW(CHECK, Mod, 1);
    m->id = ms->mods.len;
    VEC_PUSH(CHECK, &ms->mods, m);
    m->canon = str_n(canon, canon_len);
    m->canon_len = (uint32_t)canon_len;
    m->dev = dev;
    m->ino = ino;
    const char *base = base_name(m->canon);
    size_t dir_len = base > m->canon + 1 ? (size_t)(base - m->canon) - 1 : 1;
    m->domain = domain_intern(ms, m->canon, dir_len);
    m->in_std = m->id && ms->std_dir && strcmp(ms->domains.data[m->domain].dir, ms->std_dir) == 0;
    m->name = place_name(ms, m);
    m->is_manifest = strcmp(base, "mod.modal") == 0;
    if (m->is_manifest && !ms->domains.data[m->domain].manifest)
    {
        ms->domains.data[m->domain].manifest = m; // (one per folder: paths and inodes dedupe)
    }
    index_add(ms, &ms->by_path, m->id, hash_path);
    index_add(ms, &ms->by_inode, m->id, hash_inode);

    Unit *u = &m->unit;
    u->path = str_n(path, strlen(path));
    u->src = src;
    unit_name_of(m->canon, &u->name, &u->name_len);
    m->file = diag_add_file(u->path, src, len);

    int before = diag_count();
    if (ahead && front_tree(ms->front, ahead))
    {
        u->toks = ahead->toks.data;
        u->ntoks = ahead->toks.len;
        u->root = ahead->root;
        m->ahead = ahead;
        m->r = ahead->r;
        resolve_place(&m->r, u, m->file, ms, m->id);
    }
    else
    {
        TokenList toks;
        scan(m->file, src, len, &toks);
        u->toks = toks.data;
        u->ntoks = toks.len;
        u->root = parse(m->file, src, &toks);
        const Domain *dom = &ms->domains.data[m->domain];
        resolve_unit(&m->r, u, m->file, ms, m->id, dom->name, dom->name_len);
    }
    m->errors = diag_count() - before;
    m->broken = m->errors > 0;
    return m;
}

static void note_seen(ModuleSet *ms, const char *canon, size_t len, FileId id)
{
    if (ms->kept)
    {
        VEC_PUSH(CHECK, &ms->seen, ((FileSeen){str_n(canon, len), id}));
    }
}

int modules_moved(const ModuleSet *ms)
{
    for (uint32_t i = 0; i < ms->seen.len; i++)
    {
        const FileSeen *s = &ms->seen.data[i];
        struct stat st;
        const FileId now =
            stat(s->path, &st) == 0 && S_ISREG(st.st_mode) ? file_id(&st) : (FileId){0};
        if (memcmp(&now, &s->id, sizeof now) && strcmp(s->path, mod_at(ms, 0)->canon))
        {
            return 1;
        }
    }
    return 0;
}

Mod *module_load(ModuleSet *ms, const char *path)
{
    char canon[PATH_MAX];
    size_t canon_len = path_normalize(ms, path, canon, sizeof(canon));
    if (!canon_len)
    {
        return NULL;
    }
    Mod *known = by_canon(ms, canon, canon_len); // the same path as a loaded file: no system call
    if (known)
    {
        return known;
    }
    if (ms->front)
    {
        Ahead *ahead = front_take(ms->front, path, canon, canon_len);
        note_seen(ms, canon, canon_len, ahead->id);
        known = ahead->src ? by_file(ms, ahead->id.dev, ahead->id.ino) : NULL;
        return known || !ahead->src ? known
                                    : mod_make(ms, path, canon, canon_len, ahead->src, ahead->len,
                                               ahead->id.dev, ahead->id.ino, ahead);
    }
    // Opening is the existence test: a missing file leaves nothing behind.
    RegionMark mark = region_mark(&regions[REGION_SOURCE]);
    size_t len = 0;
    FileId id = {0};
    const char *src = source_read(canon, &len, &id);
    note_seen(ms, canon, canon_len, id);
    if (!src ||
        (known = by_file(ms, id.dev, id.ino))) // not there, or the same file under another name
    {
        region_release(&regions[REGION_SOURCE], mark);
        return src ? known : NULL;
    }
    return mod_make(ms, path, canon, canon_len, src, len, id.dev, id.ino, NULL);
}

// import("target"): the machine compiled for, as compile-time values. Made from text, once.
static Mod *target_unit(ModuleSet *ms)
{
    static const char path[] = "/(compiler)/target.modal";
    Mod *known = by_canon(ms, path, sizeof(path) - 1);
    if (known)
    {
        return known;
    }
    static const char text[] =
        "-- made by the compiler: the machine this program is compiled for\n"
        "ptr_size := 8\nword_size := 8\narch := \"x86_64\"\nos := \"linux\"\n"
        "has_output := true\nbig_endian := false\n";
    char *src = REGION_NEW(&regions[REGION_SOURCE], char, sizeof(text));
    memcpy(src, text, sizeof(text));
    Mod *m = mod_make(ms, path, path, sizeof(path) - 1, src, sizeof(text) - 1, 0, 0, NULL);
    m->provided = 1;
    m->bound = 1; // part of no domain's face rules: everyone may import it
    return m;
}

// ---- std's face: loaded by name --------------------------------------------------------------
//
// std/mod.modal binds a dozen files, and a program reaches a few (`import("std").type` needs
// type.modal, not vec.modal or file.modal). An import of std names what it wants with its
// selector; a binding of mod.modal brings its file in only once a name wants it. A use not by name
// (`std := import("std")`, `.*`, `.(a, b)`) wants all of it.

static void std_want_name(ModuleSet *ms, const char *name, uint32_t len)
{
    for (uint32_t i = 0; i < ms->std_nwant; i++)
    {
        if (ms->std_want[i].len == len && memcmp(ms->std_want[i].name, name, len) == 0)
        {
            return;
        }
    }
    if (ms->std_nwant == sizeof(ms->std_want) / sizeof(ms->std_want[0]) || len > 255)
    {
        ms->std_all = 1;
        return;
    }
    ms->std_want[ms->std_nwant].name = name;
    ms->std_want[ms->std_nwant++].len = len;
}

static int std_wants(const ModuleSet *ms, const Mod *m, const Node *decl)
{
    for (uint32_t i = 0; i < ms->std_nwant; i++)
    {
        if (ms->std_want[i].len == tok_len(m, decl->tok) &&
            memcmp(ms->std_want[i].name, tok_chars(m, decl->tok), ms->std_want[i].len) == 0)
        {
            return 1;
        }
    }
    return ms->std_all;
}

// m is std's mod.modal, reached by an import or as the manifest of a file of std's folder, and not
// linked yet: its bindings are linked as they are wanted.
static void std_face_note(ModuleSet *ms, Mod *m)
{
    if (ms->std_face || !m || !m->is_manifest || m->id < ms->linked || !ms->std_dir)
    {
        return;
    }
    char path[PATH_MAX], canon[PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/mod.modal", ms->std_dir);
    if (n > 0 && (size_t)n < sizeof(path) && path_normalize(ms, path, canon, sizeof(canon)) &&
        strcmp(canon, m->canon) == 0)
    {
        ms->std_face = m;
    }
}

// ---- finding the file an import names ----------------------------------------------------------

// Finds the file an import names, relative to the importing file:
//   import("./a/b.modal")  that file
//   import("./a/b")        a/b.modal, or the domain a/b/mod.modal
//   import(b)              a bare name: also looked for in every folder above
// Only `std` may be missing from disk; any other import that resolves to nothing is an error.
// `sel` is the selector right on the import, if any: what of std it wants.
ImportName import_name(const char *src, const Token *arg)
{
    ImportName in = {.name = src + arg->start, .len = (int)arg->len};
    if (arg->kind == TOK_STRING)
    {
        in.name++;
        in.len -= (in.len >= 2 && in.name[in.len - 2] == '"') ? 2 : 1;
    }
    if (in.len <= 0)
    {
        return in;
    }
    in.relative =
        in.name[0] == '.' && (in.name[1] == '/' || (in.name[1] == '.' && in.name[2] == '/'));
    in.has_ext = in.len > 6 && memcmp(in.name + in.len - 6, ".modal", 6) == 0;
    in.bare = !in.relative && !in.has_ext && !memchr(in.name, '/', (size_t)in.len);
    in.compiler = !in.relative && ((in.len == 6 && memcmp(in.name, "target", 6) == 0) ||
                                   (in.len == 3 && memcmp(in.name, "std", 3) == 0));
    in.rel = in.name; // "./x" composes as "dir/x", which reads better in diagnostics
    in.rel_len = in.len;
    while (in.rel_len > 2 && in.rel[0] == '.' && in.rel[1] == '/')
    {
        in.rel += 2;
        in.rel_len -= 2;
    }
    return in;
}

// A path (`./x`, `a/b`, `x.modal`) is looked for next to the importing file only. A bare name is a
// module or a domain: it is looked for next to the file, then in each folder above it, so
// `import("example")` means the same anywhere inside the project, including inside `example/`
// itself, where it finds the domain's own mod.modal.
void *import_search(const char *from, const ImportName *in,
                    void *(*try)(void *ctx, const char *path), void *ctx)
{
    const char *slash = strrchr(from, '/');
    const char *dir = slash ? from : ".";
    int up_len = slash ? (int)(slash - from) : 1;
    char path[PATH_MAX];
    static const char *const forms[] = {"%.*s/%.*s", "%.*s/%.*s.modal", "%.*s/%.*s/mod.modal"};
    for (;;)
    {
        for (int i = in->has_ext ? 0 : 1; i < (in->has_ext ? 1 : 3); i++)
        {
            int n = snprintf(path, sizeof(path), forms[i], up_len, dir, in->rel_len, in->rel);
            void *found = n > 0 && (size_t)n < sizeof(path) ? try(ctx, path) : NULL;
            if (found)
            {
                return found;
            }
        }
        if (!in->bare || !slash)
        {
            return NULL;
        }
        while (up_len > 0 && dir[up_len - 1] != '/') // one folder up
        {
            up_len--;
        }
        if (up_len <= 1)
        {
            return NULL;
        }
        up_len--; // drop the '/'
    }
}

static void *try_load(void *ms, const char *path)
{
    return module_load(ms, path); // a failed open() is the "not found"
}

static Mod *import_target(ModuleSet *ms, Mod *m, const Node *import, const Node *sel)
{
    const Token *arg = res_tok(&m->r, import->tok);
    ImportName in = import_name(m->unit.src, arg);
    if (in.len <= 0)
    {
        mod_error(m, DIAG_MODULE_NO_NAME, import->tok, NULL, NULL, NULL, NULL);
        return NULL;
    }
    if (in.compiler && in.len == 6)
    {
        return target_unit(ms);
    }
    if (in.compiler)
    {
        char std_path[PATH_MAX];
        int n =
            ms->std_dir ? snprintf(std_path, sizeof(std_path), "%s/mod.modal", ms->std_dir) : -1;
        Mod *s = n > 0 && (size_t)n < sizeof(std_path) ? module_load(ms, std_path) : NULL;
        std_face_note(ms, s);
        if (s && s == ms->std_face)
        {
            if (sel && sel->kind == AST_Selector)
            {
                std_want_name(ms, tok_chars(m, sel->tok), tok_len(m, sel->tok));
            }
            else
            {
                ms->std_all = 1;
            }
        }
        return s;
    }

    Mod *target = import_search(m->unit.path, &in, try_load, ms);
    if (target)
    {
        return target;
    }

    // Nothing was found. An unresolved import is always an error, so a mistyped or unreachable
    // path can never pass unchecked.
    const char *slash = strrchr(m->unit.path, '/');
    const char *dir = slash ? m->unit.path : ".";
    int dir_len = slash ? (int)(slash - m->unit.path) : 1;
    const char *written = str_n(tok_chars(m, import->tok), arg->len);
    if (in.has_ext)
    {
        mod_error(m, DIAG_MODULE_NOT_FOUND_FILE, import->tok, written,
                  fmt("%.*s/%.*s", dir_len, dir, in.rel_len, in.rel), NULL, NULL);
    }
    else
    {
        mod_error(m, DIAG_MODULE_NOT_FOUND, import->tok, written,
                  fmt("%.*s/%.*s.modal", dir_len, dir, in.rel_len, in.rel),
                  fmt("%.*s/%.*s/mod.modal", dir_len, dir, in.rel_len, in.rel),
                  in.bare ? ", and in the folders above" : "");
    }
    return NULL;
}

// `import("std").io...` and `import("std").sys...` are the compiler's namespaces (print, put:
// docs/std.md §4): they stay external, so a program that only prints reads no std file.
// `top` is the outermost node of the chain, `sel` the selector right on the import, `above` the
// node that holds `sel`.
static int compiler_namespace(const Mod *m, const Node *import, const Node *sel, const Node *above)
{
    const Token *arg = res_tok(&m->r, import->tok);
    const char *s = tok_chars(m, import->tok);
    if (!((arg->len == 5 && memcmp(s, "\"std\"", 5) == 0) ||
          (arg->len == 3 && memcmp(s, "std", 3) == 0)))
    {
        return 0;
    }
    if (!sel || sel->kind != AST_Selector)
    {
        return 0;
    }
    if (tok_word(m, sel->tok, "io")) // `import("std").io.file` is std's, in Modal (std/io.modal)
    {
        return !(above && above->kind == AST_Selector && tok_word(m, above->tok, "file"));
    }
    return tok_word(m, sel->tok, "sys");
}

// Binds one import: its target is loaded (and declared) if it is not yet.
static void bind_import(ModuleSet *ms, Mod *m, const Node *top, Node *import)
{
    const Node *sel = NULL, *above = NULL, *n = top;
    while (n != import)
    {
        above = sel;
        sel = n;
        n = n->kid[0];
    }
    // (sel is the node right on the import; above, the one that holds sel)
    // The walk above goes from the outermost node down: the last one seen before the import is the
    // selector on it, the one before that is its parent.
    Mod *target =
        compiler_namespace(m, import, sel, above) ? NULL : import_target(ms, m, import, sel);
    VEC_PUSH(CHECK, &m->imports, target);
    import->aux = (uint16_t)m->imports.len;
}

typedef struct
{
    ModuleSet *ms;
    Mod *m;
} FindCtx;

static unsigned site_found(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    ImportSites *in = ctx;
    if (n->kind == AST_Import || n->kind == AST_Selector || n->kind == AST_ImportAll ||
        n->kind == AST_ImportPick)
    {
        Node *import = ast_import_root((Node *)n);
        if (import && !(in->len && in->data[in->len - 1].import ==
                                       import)) // (the chain is met whole, then inside it)
        {
            VEC_PUSH(CHECK, in, ((ImportSite){n, import}));
        }
    }
    return 0;
}

void import_sites(const Node *root, ImportSites *out)
{
    ast_walk(root, site_found, out);
}

// The imports of the whole file, in the order they are written.
static void discover_imports(ModuleSet *ms, Mod *m)
{
    ImportSites here = {0}, *in = m->ahead ? &m->ahead->imports : &here;
    if (!m->ahead)
    {
        import_sites(m->unit.root, in);
    }
    for (uint32_t i = 0; i < in->len && m->imports.len < UINT16_MAX; i++)
    {
        if (!in->data[i].import->aux)
        {
            bind_import(ms, m, in->data[i].top, in->data[i].import);
        }
    }
}

static Mod *import_of(const ModuleSet *ms, const Mod *m, const Node *import)
{
    (void)ms;
    return import->aux ? m->imports.data[import->aux - 1] : NULL;
}

// ---- location rules ----------------------------------------------------------------------------

// Like Go's internal/: a domain can be imported from its parent folder and from anything below
// that parent. Further out, it is reached only through the parent's mod.modal. Any file of a
// domain in reach can be imported: what another domain uses is public (std.md §10). A file sees
// its own domain and every domain above it, as a child sees its ancestors.
static int sees_inside(const ModuleSet *ms, const Mod *m, const Mod *target)
{
    const Domain *t = &ms->domains.data[target->domain], *u = &ms->domains.data[m->domain];
    return strncmp(u->dir, t->dir, t->dir_len) == 0 &&
           (u->dir[t->dir_len] == '/' || u->dir[t->dir_len] == 0);
}

static int may_import(ModuleSet *ms, Mod *m, uint32_t tok, const Mod *target, const PathSay *say)
{
    if (sees_inside(ms, m, target))
    {
        return 1;
    }
    const Domain *t = &ms->domains.data[target->domain], *u = &ms->domains.data[m->domain];
    const char *slash = strrchr(t->dir, '/');
    size_t plen = slash ? (size_t)(slash - t->dir) : 0;
    int is_std = ms->std_dir && strcmp(t->dir, ms->std_dir) == 0; // a root wherever it lives
    if (!is_std &&
        (strncmp(u->dir, t->dir, plen) != 0 || (u->dir[plen] != '/' && u->dir[plen] != 0)))
    {
        const char *parent_end = t->dir + plen;
        const char *parent = parent_end;
        while (parent > t->dir && parent[-1] != '/')
        {
            parent--;
        }
        if (say)
        {
            say->say(say->to, DIAG_DOMAIN_INTERNAL, tok, t->name,
                     str_n(parent, (size_t)(parent_end - parent)));
        }
        return 0;
    }
    return 1;
}

// ---- chain evaluation --------------------------------------------------------------------------

// The top level says its errors in the file's own count (mod_error); a body, as its check does.
static void say_of_file(void *to, DiagCode code, uint32_t tok, const char *a0, const char *a1)
{
    Mod *m = to;
    VEC_PUSH(CHECK, &m->refused, tok);
    mod_error(m, code, tok, a0, a1, NULL, NULL);
}

static int said_of_file(const Mod *m, uint32_t tok)
{
    for (uint32_t i = 0; i < m->refused.len; i++)
    {
        if (m->refused.data[i] == tok)
        {
            return 1;
        }
    }
    return 0;
}

typedef struct
{
    Mod *mod;
    Scope *scope;
    int known;
} Target;

// Without `say`, only finds where the chain leads; with it, the names that do not exist or cannot be
// seen from here are said, and the others are used.
static Target chain_eval(ModuleSet *ms, Mod *m, const Node *chain, const PathSay *say, int depth);

// In a manifest, `name := <literal>` is configuration; `name := import(...)` binds a module.
static int is_config(const Node *decl)
{
    return decl->kind == AST_Define && decl->Define.value &&
           decl->Define.value->kind != AST_FnLit && !ast_import_root(decl->Define.value);
}

// Where a binding leads: `john := import("./john")` leads into john's module scope.
static Target follow_import(ModuleSet *ms, const Sym *s, int depth)
{
    Mod *owner = mod_at(ms, s->unit);
    // `a := import(x).y` and also the aliases built on it: `b := a.z`, `c := b`.
    if (s->decl->kind != AST_Define || depth >= FOLLOW_MAX || !s->decl->Define.value)
    {
        return (Target){0};
    }
    return chain_eval(ms, owner, s->decl->Define.value, NULL, depth + 1);
}

// What one name may reach across files. Every member and module-level name of a domain can be
// used; a use from another domain makes it public (std.md §10). What stays out of reach is the
// compile-time side of a domain: its mod.modal configuration and functions. Returns 0 after
// reporting a violation.
static int may_see(ModuleSet *ms, Mod *m, uint32_t tok, const Sym *s, const PathSay *say)
{
    const Mod *owner = mod_at(ms, s->unit);
    if (owner->is_manifest && !sees_inside(ms, m, owner))
    {
        const char *name = str_n(tok_chars(m, tok), tok_len(m, tok));
        if (s->kind == SYM_CONST)
        {
            say->say(say->to, DIAG_CONFIG_NOT_FACE, tok, name, ms->domains.data[owner->domain].name);
            return 0;
        }
        if (s->kind == SYM_METHOD) // compile time only, like C's `static` (docs/comptime.md §2.2)
        {
            say->say(say->to, DIAG_CONFIG_FN_NOT_FACE, tok, name,
                     ms->domains.data[owner->domain].name);
            return 0;
        }
    }
    return 1; // (a module mod.modal binds is a name for it)
}

static void no_member(const Mod *m, uint32_t tok, Target in, const PathSay *say)
{
    const char *container = in.mod->unit.name;
    uint32_t len = in.mod->unit.name_len;
    if (in.scope && in.scope->owner)
    {
        container = in.scope->owner->name;
        len = in.scope->owner->len;
    }
    say->say(say->to, DIAG_NO_MEMBER, tok, str_n(container, len),
             str_n(tok_chars(m, tok), tok_len(m, tok)));
}

// Resolves one name of a chain inside `cur`.
static Target chain_step(ModuleSet *ms, Mod *m, uint32_t tok, Target cur, const PathSay *say,
                         int depth)
{
    Sym *s = cur.scope ? scope_find(cur.scope, tok_chars(m, tok), tok_len(m, tok)) : NULL;
    if (!s)
    {
        if (say)
        {
            no_member(m, tok, cur, say);
        }
        return (Target){0};
    }
    if (say && !may_see(ms, m, tok, s, say))
    {
        return (Target){0};
    }
    Mod *owner = mod_at(ms, s->unit);
    if (say && owner->domain != m->domain && !owner->provided && !owner->is_manifest)
    {
        module_use(ms, s, m->domain);
    }
    switch (s->kind)
    {
    case SYM_STRUCT:
        return (Target){owner, s->members, 1};
    case SYM_IMPORT:
        return follow_import(ms, s, depth);
    default:
        return (Target){owner, NULL, 1}; // a field, method or constant: nothing below it
    }
}

static int is_chain_segment(uint8_t kind)
{
    return kind == AST_Selector || kind == AST_ImportAll || kind == AST_ImportPick;
}

// Walks a chain from its base outwards. The base is either an import, as in
// import(x).a.b / .* / .(c, d), or a name bound to one, as in `ex.a.b` after `ex := import(x)`:
// member access gets exactly the same checks as a direct import.
static Target chain_eval(ModuleSet *ms, Mod *m, const Node *chain, const PathSay *say, int depth)
{
    const Node *segs[CHAIN_MAX];
    int n = 0;
    const Node *base = chain;
    while (is_chain_segment(base->kind))
    {
        if (n == CHAIN_MAX)
        {
            if (say)
            {
                say->say(say->to, DIAG_CHAIN_TOO_LONG, base->tok, "32", NULL);
            }
            return (Target){0};
        }
        segs[n++] = base;
        base = base->kid[0];
    }

    Target cur = {0};
    if (base->kind == AST_Import)
    {
        Mod *target = import_of(ms, m, base);
        if (!target || target->broken)
        {
            return (Target){0}; // external module, or one that did not compile
        }
        cur = (Target){target, target->r.scope, 1};
        if (say && !may_import(ms, m, base->tok, target, say))
        {
            return (Target){0};
        }
    }
    else if (base->kind == AST_Ident)
    {
        const Sym *binding = scope_find(m->r.scope, tok_chars(m, base->tok), tok_len(m, base->tok));
        if (!binding || (binding->kind != SYM_IMPORT && binding->kind != SYM_CONST))
        {
            return (Target){0}; // a local value, `self`, ...: not a module path
        }
        cur = follow_import(ms, binding, depth);
    }
    else
    {
        return (Target){0};
    }

    while (n > 0 && cur.known)
    {
        const Node *seg = segs[--n];
        switch (seg->kind)
        {
        case AST_Selector:
            cur = chain_step(ms, m, seg->tok, cur, say, depth);
            break;
        case AST_ImportPick:
            for (const Node *item = seg->ImportPick.items; item; item = item->next)
            {
                chain_step(ms, m, item->tok, cur, say, depth);
            }
            return cur;
        default: // AST_ImportAll: brings in whatever is visible
            return cur;
        }
    }
    return cur;
}

void module_use(ModuleSet *ms, Sym *s, uint32_t domain)
{
    if (ms->frozen)
    {
        if (ms->frozen == 2)
        {
            VEC_PUSH(CHECK, &ms->uses, ((DomainUse){s, domain}));
        }
        return;
    }
    s->flags |= SYM_F_PUBLIC;
    if (ms->audit && domain != UINT32_MAX)
    {
        VEC_PUSH(CHECK, &ms->uses, ((DomainUse){s, domain}));
    }
}

Sym *module_member(ModuleSet *ms, Mod *m, const Node *base, uint32_t name_tok)
{
    Target t = chain_eval(ms, m, base, NULL, 0);
    if (!t.known || !t.scope)
    {
        return NULL;
    }
    Sym *s = scope_find(t.scope, tok_chars(m, name_tok), tok_len(m, name_tok));
    // `wire.send(3)` in a body is a path as much as one at the top level (v2 checks both alike): a
    // name of another domain, used, is public (std.md §10) and a dependency
    Mod *owner = s ? mod_at(ms, s->unit) : NULL;
    if (owner && owner->domain != m->domain && !owner->provided && !owner->is_manifest)
    {
        module_use(ms, s, m->domain);
    }
    return s;
}

int module_path_refused(ModuleSet *ms, Mod *m, const Node *base, uint32_t tok, const PathSay *say)
{
    if (said_of_file(m, tok))
    {
        return 1;
    }
    Target t = chain_eval(ms, m, base, NULL, 0);
    const Node *root = base;
    while (is_chain_segment(root->kind))
    {
        root = root->kid[0];
    }
    if (!t.known ||
        (root->kind == AST_Import && !may_import(ms, m, root->tok, import_of(ms, m, root), NULL)))
    {
        return 0; // (an external module may provide any name; and what is wrong before was said there)
    }
    const Sym *s = t.scope ? scope_find(t.scope, tok_chars(m, tok), tok_len(m, tok)) : NULL;
    if (!s)
    {
        no_member(m, tok, t, say);
        return 1;
    }
    return !may_see(ms, m, tok, s, say);
}

int module_import_refused(ModuleSet *ms, Mod *m, const Node *import, const PathSay *say)
{
    const Mod *target = import_of(ms, m, import);
    return target && !target->broken &&
           (said_of_file(m, import->tok) || !may_import(ms, m, import->tok, target, say));
}

// Does the chain name a module whose members are known? (An external one cannot be listed: it may
// provide any name.)
int module_chain_known(ModuleSet *ms, Mod *m, const Node *base)
{
    Target t = chain_eval(ms, m, base, NULL, 0);
    return t.known && t.scope;
}

const Mod *module_binding_scope(ModuleSet *ms, const Sym *binding)
{
    Target t = follow_import(ms, binding, 0);
    return t.known ? t.mod : NULL;
}

Sym *module_binding_target(ModuleSet *ms, Sym *binding)
{
    for (int depth = 0; binding && binding->kind == SYM_IMPORT && depth < FOLLOW_MAX; depth++)
    {
        Mod *owner = mod_at(ms, binding->unit);
        const Node *decl = binding->decl;
        if (decl->kind != AST_Define || !decl->Define.value ||
            decl->Define.value->kind != AST_Selector)
        {
            return NULL;
        }
        const Node *sel = decl->Define.value;
        binding = module_member(ms, owner, sel->Selector.target, sel->tok);
    }
    return binding && binding->kind != SYM_IMPORT ? binding : NULL;
}

// ---- checking the module paths of the top level ------------------------------------------------

static unsigned check_chain(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    FindCtx *c = ctx;
    if (n->kind != AST_Import && !is_chain_segment(n->kind))
    {
        return 0;
    }
    const Node *base = n;
    while (is_chain_segment(base->kind))
    {
        base = base->kid[0];
    }
    if (base->kind == AST_Import || base->kind == AST_Ident)
    {
        // the whole chain at once: not again inside it
        chain_eval(c->ms, c->m, n, &(PathSay){say_of_file, c->m}, 0);
        return n->kind == AST_Import ? 0 : 1;
    }
    return 0;
}

// Every module path a top-level declaration holds, spelled as an import or as member access on a
// binding. What is inside a function, a method or a struct's body is read with the body
// (module_path_refused).
static void check_paths(ModuleSet *ms, Mod *m)
{
    FindCtx c = {ms, m};
    const PathSay say = {say_of_file, m};
    for (Node *d = m->unit.root->Module.decls; d; d = d->next)
    {
        if (d->kind == AST_MethodDecl || d->kind == AST_StructDecl || d->kind == AST_TypefnDecl ||
            (d->kind == AST_Define && d->Define.value && d->Define.value->kind == AST_FnLit))
        {
            continue;
        }
        if (d->kind == AST_ValDecl)
        {
            Target end = d->ValDecl.source ? chain_eval(ms, m, d->ValDecl.source, &say, 0)
                                           : (Target){0};
            for (const Node *item = d->ValDecl.items; end.known && item; item = item->next)
            {
                chain_step(ms, m, item->tok, end, &say, 0);
            }
            continue;
        }
        ast_walk(d, check_chain, &c);
    }
}

// ---- mod.modal: configuration and the face of the domain ---------------------------------------

typedef enum
{
    CONFIG_BOOL,
    CONFIG_STRING,
    CONFIG_INT, // a whole number of bytes
} ConfigKind;

// The closed set of behaviour switches. A name outside it is an error, so a typo never silently
// does nothing. `build` marks the build's own (study C2): they go in build.modal, beside the entry
// file, and a mod.modal that sets one is told so. The others are the domain's.
static const struct
{
    const char *name;
    ConfigKind kind;
    uint8_t build;
} config_keys[] = {
    {"implicit_self", CONFIG_BOOL, 0}, // may `n1` stand for `self.n1` in a method body
    {"nil_return", CONFIG_BOOL, 0},    // the compiler adds the implicit nil to return types
    {"profile", CONFIG_STRING, 0},     // which function declaration forms the domain accepts
    {"version", CONFIG_STRING, 0},     // version of the domain's contract
    {"max_code", CONFIG_INT, 1},       {"max_ram", CONFIG_INT, 1},
    {"stack", CONFIG_INT, 1},          {"output_buffer", CONFIG_INT, 1},
    {"fork_message", CONFIG_INT, 1},   {"comptime_steps", CONFIG_INT, 1},
    {"comptime_depth", CONFIG_INT, 1}, {"flash_origin", CONFIG_INT, 1},
    {"flash_size", CONFIG_INT, 1},     {"ram_origin", CONFIG_INT, 1},
    {"ram_size", CONFIG_INT, 1},
};

static void check_config(Mod *m, const Node *decl)
{
    const Node *value = decl->Define.value;
    const char *name = str_n(tok_chars(m, decl->tok), tok_len(m, decl->tok));
    for (size_t i = 0; i < sizeof(config_keys) / sizeof(config_keys[0]); i++)
    {
        if (!tok_word(m, decl->tok, config_keys[i].name))
        {
            continue;
        }
        if (config_keys[i].build)
        {
            mod_error(m, DIAG_CONFIG_BUILD_KEY, decl->tok, name, NULL, NULL, NULL);
            return;
        }
        int is_bool = value->kind == AST_Ident &&
                      (tok_word(m, value->tok, "true") || tok_word(m, value->tok, "false"));
        int is_int = value->kind == AST_NumberLit &&
                     !memchr(tok_chars(m, value->tok), '.', tok_len(m, value->tok));
        int ok = config_keys[i].kind == CONFIG_BOOL  ? is_bool
                 : config_keys[i].kind == CONFIG_INT ? is_int
                                                     : value->kind == AST_StringLit;
        if (!ok)
        {
            mod_error(m, DIAG_CONFIG_EXPECTS, value->tok, name,
                      config_keys[i].kind == CONFIG_BOOL  ? "true or false"
                      : config_keys[i].kind == CONFIG_INT ? "a whole number of bytes"
                                                          : "a string",
                      NULL, NULL);
        }
        return;
    }
    mod_error(m, DIAG_CONFIG_UNKNOWN, decl->tok, name, NULL, NULL, NULL);
}

// The import chain a top-level declaration carries, if any.
static Node *decl_chain(const Node *d)
{
    Node *expr = d->kind == AST_Define    ? d->Define.value
                 : d->kind == AST_ValDecl ? d->ValDecl.source
                                          : (Node *)d;
    return ast_import_root(expr) ? expr : NULL;
}

// Reads one mod.modal: validates its configuration and marks the modules it binds.
static void read_manifest(ModuleSet *ms, Mod *m)
{
    for (Node *d = m->unit.root->Module.decls; d; d = d->next)
    {
        if (is_config(d))
        {
            check_config(m, d);
            continue;
        }
        Node *chain = decl_chain(d);
        Mod *target = chain ? import_of(ms, m, ast_import_root(chain)) : NULL;
        if (target && target->domain == m->domain)
        {
            target->bound = 1;
        }
    }
}

// Links the bindings of std's mod.modal wanted since the last call. Returns whether it found any.
static unsigned count_imports(const Node *n, unsigned depth, void *ctx)
{
    (void)depth;
    *(uint32_t *)ctx += n->kind == AST_Import;
    return 0;
}

static int std_face_link(ModuleSet *ms)
{
    Mod *m = ms->std_face;
    if (!m || !m->unit.root || m->broken)
    {
        return 0;
    }
    if (!ms->std_done && !ms->std_all) // lazy only when every import is a binding's chain
    {
        uint32_t imports = 0, bindings = 0, k = 0;
        ast_walk(m->unit.root, count_imports, &imports);
        for (Node *d = m->unit.root->Module.decls; d; d = d->next, k++)
        {
            bindings +=
                d->kind == AST_Define && d->Define.value && ast_import_root(d->Define.value);
        }
        ms->std_all = imports != bindings || k > 64;
    }
    int found = 0, k = 0;
    for (Node *d = m->unit.root->Module.decls; d && k < 64; d = d->next, k++)
    {
        Node *imp =
            d->kind == AST_Define && d->Define.value ? ast_import_root(d->Define.value) : NULL;
        if (!imp || (ms->std_done >> k & 1) || !std_wants(ms, m, d))
        {
            continue;
        }
        ms->std_done |= (uint64_t)1 << k;
        if (!imp->aux)
        {
            bind_import(ms, m, d->Define.value, imp);
        }
        Mod *target = import_of(ms, m, imp);
        if (target && target->domain == m->domain)
        {
            target->bound = 1; // (read_manifest's, for the bindings it did not see)
        }
        found = 1;
    }
    return found;
}

// ---- linking -----------------------------------------------------------------------------------

// Brings every unit loaded so far up to date: its domain's mod.modal is loaded, its imports are
// resolved (which may load more units, handled by the same loop), and if it is a manifest its
// configuration and bindings are read.
static void link_new_units(ModuleSet *ms)
{
again:
    while (ms->linked < ms->mods.len)
    {
        Mod *m = mod_at(ms, ms->linked++);
        // A domain's mod.modal is looked for once, not once per file of the domain.
        if (!m->is_manifest && !ms->domains.data[m->domain].manifest_tried)
        {
            ms->domains.data[m->domain].manifest_tried = 1;
            const char *slash = strrchr(m->unit.path, '/');
            const char *manifest = fmt("%.*s/mod.modal", slash ? (int)(slash - m->unit.path) : 1,
                                       slash ? m->unit.path : ".");
            std_face_note(ms,
                          module_load(ms, manifest)); // std/array.modal, loaded for a method: std's
        }
        if (m != ms->std_face) // std's mod.modal: its bindings as they are wanted, below
        {
            discover_imports(ms, m);
        }
        if (m->is_manifest && !m->broken)
        {
            read_manifest(ms, m);
        }
    }
    if (std_face_link(ms))
    {
        goto again;
    }
}

// build.modal beside the entry file: the build's configuration, in Modal.
static void build_load(ModuleSet *ms)
{
    if (!ms->mods.len)
    {
        return;
    }
    const Mod *entry = mod_at(ms, 0);
    const char *base = base_name(entry->unit.path);
    if (strcmp(base, "build.modal") == 0)
    {
        return; // compiled on its own: an ordinary file
    }
    const char *path =
        base > entry->unit.path
            ? fmt("%.*s/build.modal", (int)(base - entry->unit.path - 1), entry->unit.path)
            : "build.modal";
    Mod *b = module_load(ms, path);
    if (b)
    {
        b->is_build = 1;
        b->bound = 1;
    }
}

// The callee of a call is std's type.each: `type.each(...)`, `std.type.each(...)`.
Sym *module_std_type(ModuleSet *ms)
{
    for (uint32_t i = 0; ms->std_dir && i < ms->mods.len; i++)
    {
        Mod *m = mod_at(ms, i);
        Sym *s = m->in_std ? scope_find(m->r.scope, "type", 4) : NULL;
        if (s && s->kind == SYM_STRUCT && !s->owner)
        {
            return s;
        }
    }
    return NULL;
}

static int std_each_call(ModuleSet *ms, Mod *m, const Node *binding)
{
    const Node *call = binding->Define.value;
    if (!call || call->kind != AST_Call || call->Call.callee->kind != AST_Selector)
    {
        return 0;
    }
    const Node *sel = call->Call.callee;
    Sym *st = module_std_type(ms);
    if (!st || !tok_word(m, sel->tok, "each"))
    {
        return 0;
    }
    const Node *base = sel->Selector.target;
    Sym *s = base->kind == AST_Ident
                 ? scope_find(m->r.scope, tok_chars(m, base->tok), tok_len(m, base->tok))
             : base->kind == AST_Selector ? module_member(ms, m, base->Selector.target, base->tok)
                                          : NULL;
    if (s && s->kind == SYM_IMPORT)
    {
        s = module_binding_target(ms, s);
    }
    return s == st;
}


// ---- type.each: a struct made from another's fields (std.md §11) --------------------------------
//
// `grid := type.each(point, F: [1024]F)` at module level: the binding's symbol becomes a struct with
// point's fields, in their order, with their names and mutability. The declaration of each field has a
// type node of its own, and the table (ModuleSet.each) says which field of `from` it is made from:
// resolve_type reads the rule's body, written in the binding's file, with F the type of that field.
// Nothing of the tree is changed.

static Sym *each_expand(ModuleSet *ms, Mod *m, Sym *s, uint32_t depth);

// The struct an expression names (`point`, `geo.point`, `p := import("./geo").point`), made first
// when it is itself a type.each binding not made yet; NULL when it names no struct.
static Sym *each_struct_of(ModuleSet *ms, Mod *m, const Node *e, uint32_t depth)
{
    Sym *s = e->kind == AST_Ident
                 ? scope_find(m->r.scope, tok_chars(m, e->tok), tok_len(m, e->tok))
             : e->kind == AST_Selector ? module_member(ms, m, e->Selector.target, e->tok)
                                       : NULL;
    if (s && s->kind == SYM_IMPORT)
    {
        s = module_binding_target(ms, s);
    }
    if (s && s->kind == SYM_CONST && !s->each && s->decl && s->decl->kind == AST_Define &&
        s->decl->Define.value && std_each_call(ms, mod_at(ms, s->unit), s->decl))
    {
        s = each_expand(ms, mod_at(ms, s->unit), s, depth + 1);
    }
    return s && s->kind == SYM_STRUCT ? s : NULL;
}

static Sym *each_expand(ModuleSet *ms, Mod *m, Sym *s, uint32_t depth)
{
    if (s->each)
    {
        return s; // made already (another binding's rule named it)
    }
    Node *d = s->decl;
    if (depth > 64)
    {
        mod_error(m, DIAG_EACH_CYCLE, d->tok, str_n(tok_chars(m, d->tok), tok_len(m, d->tok)), NULL,
                  NULL, NULL);
        return NULL;
    }
    const Node *call = d->Define.value;
    const Node *from = call->Call.args;
    const Node *rule = from ? from->next : NULL;
    if (!rule || rule->next || rule->kind != AST_FnLit || !(rule->flags & AST_F_ONELINE) ||
        !rule->FnLit.params || rule->FnLit.params->next || !rule->FnLit.sig ||
        !rule->FnLit.sig->Sig.body)
    {
        mod_error(m, DIAG_EACH_ARGS, call->tok, NULL, NULL, NULL, NULL);
        return NULL;
    }
    EachMade *row = NULL; // (one for the binding even when no struct comes of it: it has no value)
    for (uint32_t k = 0; k < ms->each.len && !row; k++)
    {
        row = ms->each.data[k]->binding == d ? ms->each.data[k] : NULL;
    }
    if (!row)
    {
        row = REGION_ZNEW(CHECK, EachMade, 1);
        row->binding = d;
        VEC_PUSH(CHECK, &ms->each, row);
    }
    int errors = diag_count();
    Sym *st = each_struct_of(ms, m, from, depth);
    if (!st)
    {
        if (diag_count() == errors) // (when it was made from itself, that was said already)
        {
            mod_error(m, DIAG_EACH_NOT_STRUCT, from->tok,
                      str_n(tok_chars(m, from->tok), tok_len(m, from->tok)), NULL, NULL, NULL);
        }
        return NULL;
    }
    if (st->flags & SYM_F_REGISTERS)
    {
        mod_error(m, DIAG_EACH_REGISTERS, from->tok, NULL, NULL, NULL, NULL);
        return NULL;
    }
    row->made = s;
    row->from = st;
    row->binding = d;
    row->home = m;
    row->rule = rule;
    row->body = rule->FnLit.sig->Sig.body;
    uint32_t nf = 0;
    for (const Node *f = st->decl->StructDecl.members; f; f = f->next)
    {
        nf += f->kind == AST_FieldDecl;
    }
    row->n = nf;
    row->fields = REGION_ZNEW(CHECK, Node *, nf ? nf : 1);
    row->types = REGION_ZNEW(CHECK, const Node *, nf ? nf : 1);
    Mod *home = mod_at(ms, st->unit);
    uint32_t buckets = 8;
    while (buckets < nf)
    {
        buckets *= 2;
    }
    Scope *members = scope_new(s, buckets);
    Node *head = NULL, **tail = &head;
    uint32_t i = 0;
    for (Node *f = st->decl->StructDecl.members; f; f = f->next)
    {
        if (f->kind != AST_FieldDecl) // methods and constants work on the struct they are written in
        {
            continue;
        }
        Sym *was = scope_find(st->members, tok_chars(home, f->tok), tok_len(home, f->tok));
        while (was && (was->kind != SYM_FIELD || was->len != tok_len(home, f->tok) ||
                       memcmp(was->name, tok_chars(home, f->tok), was->len) != 0))
        {
            was = was->next; // (a method of the same name may be in front of the field)
        }
        Node *type = node_make(AST_TypeName, f->tok, NULL, NULL);
        Node *nf_ = new_FieldDecl(f->tok, type, NULL);
        nf_->flags = f->flags & AST_F_MUT;
        nf_->aux = f->aux;
        row->fields[i] = nf_;
        row->types[i++] = f->FieldDecl.type;
        *tail = nf_;
        tail = &nf_->next;
        if (was)
        {
            Sym *fs = REGION_ZNEW(CHECK, Sym, 1);
            *fs = (Sym){.kind = SYM_FIELD,
                        .flags = was->flags,
                        .id = was->id,
                        .unit = was->unit,
                        .tok = f->tok,
                        .hash = was->hash,
                        .name = was->name,
                        .len = was->len,
                        .owner = s,
                        .decl = nf_};
            scope_insert(members, fs);
        }
    }
    Node *sd = new_StructDecl(d->tok, head);
    sd->aux = st->decl->aux;
    // the binding's symbol is now the struct (in the file's scope and in every file that reaches it)
    s->kind = SYM_STRUCT;
    s->decl = sd;
    s->members = members;
    s->unit = st->unit; // (its field declarations' tokens are in the file of `from`)
    for (uint32_t k = 0; k < ms->each.len; k++)
    {
        s->each = ms->each.data[k] == row ? k + 1 : s->each;
    }
    for (uint32_t k = 0; k < m->r.each_methods.len; k++)
    {
        EachMethod *e = &m->r.each_methods.data[k];
        if (e->binding == d)
        {
            resolve_attach(&m->r, s, e->method);
            e->binding = NULL; // attached
        }
    }
    return s;
}

static void each_expand_all(ModuleSet *ms)
{
    for (uint32_t i = 0; i < ms->mods.len; i++)
    {
        Mod *m = mod_at(ms, i);
        if (m->broken || !m->unit.root)
        {
            continue;
        }
        for (Node *d = m->unit.root->Module.decls; d; d = d->next)
        {
            if (d->kind != AST_Define || !d->Define.value || !std_each_call(ms, m, d))
            {
                continue;
            }
            Sym *s = scope_find(m->r.scope, tok_chars(m, d->tok), tok_len(m, d->tok));
            if (s && s->kind == SYM_CONST && s->decl == d)
            {
                each_expand(ms, m, s, 0);
            }
        }
    }
}

int modules_link(ModuleSet *ms)
{
    int before = diag_count();
    build_load(ms);
    link_new_units(ms);
    each_expand_all(ms);
    errors_apart(ms, 0);
    // A method whose self names a binding that is not std's type.each. (When it is, the struct is
    // made above and the method attached to it.)
    for (uint32_t i = 0; i < ms->mods.len; i++)
    {
        Mod *m = mod_at(ms, i);
        for (uint32_t k = 0; k < m->r.each_methods.len; k++)
        {
            const EachMethod *e = &m->r.each_methods.data[k];
            if (e->binding && !std_each_call(ms, m, e->binding))
            {
                uint32_t tok = e->method->MethodDecl.params->Param.type->tok;
                mod_error(m, DIAG_SELF_TYPE_NOT_EACH, tok,
                          str_n(tok_chars(m, tok), tok_len(m, tok)), NULL, NULL, NULL);
            }
        }
    }
    for (uint32_t i = 0; i < ms->mods.len; i++)
    {
        Mod *m = mod_at(ms, i);
        if (!m->broken)
        {
            check_paths(ms, m);
        }
    }
    return diag_count() - before;
}

Mod *module_std_file(ModuleSet *ms, const char *name)
{
    if (!ms->std_dir)
    {
        return NULL;
    }
    char path[PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/%s.modal", ms->std_dir, name);
    if (n <= 0 || (size_t)n >= sizeof(path))
    {
        return NULL;
    }
    uint32_t before = ms->mods.len;
    Mod *m = module_load(ms, path);
    if (ms->mods.len > before)
    {
        link_new_units(ms);
        errors_apart(ms, before);
        for (uint32_t i = before; i < ms->mods.len; i++)
        {
            Mod *u = mod_at(ms, i);
            if (!u->broken)
            {
                check_paths(ms, u);
            }
        }
    }
    return m && !m->broken ? m : NULL;
}
