// module.c (v2): files, domains and visibility.
//
//   example/john.modal   module `john`, in domain `example`
//   example/mod.modal    the domain's configuration, and the modules that form its face
//
// One rule at every level: a body hides its inside, and its face is written just outside it.
//   struct  inside the braces: fields and helpers    outside: methods with `self: T`
//   file    its bindings and free functions          outside: what mod.modal binds or defines
//   folder  its files                                outside: what the parent's mod.modal binds
// Nothing is listed anywhere, and a type crosses a domain boundary as an opaque type.
#define _XOPEN_SOURCE 700
#include "v2/compiler/cx.h"
#include "v2/compiler/mir/mir.h"
#include "v2/compiler/syntax/parser/parser.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHAIN_MAX 32
#define FOLLOW_MAX 8

typedef enum
{
    CHAIN_SILENT, // just find where the chain leads
    CHAIN_CHECK,  // report names that do not exist or cannot be seen from here
} ChainMode;

typedef struct
{
    Unit *unit;
    Scope *scope;
    int known;
} Target;

static Target chain_eval(Unit *u, NodeId chain, ChainMode mode, int depth);

// ---- paths and domains -----------------------------------------------------------------------

static const char *arena_strndup(const char *s, size_t n)
{
    char *copy = (char *)arena_alloc(n + 1);
    memcpy(copy, s, n);
    copy[n] = '\0';
    return copy;
}

static const char *base_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

const char *domain_name(uint32_t domain)
{
    return cx.domain_names[domain];
}

// An index of 1 + a position (0: empty), open addressing, a power of two at least twice its
// entries: grown with them, so a build pays for the files it has, not for the ceiling.
typedef struct
{
    uint32_t *slot;
    uint32_t cap; // 0 or a power of two
} PosIndex;

// Room for `entries` (emptied when `fresh`): grown, and every entry put back by `rehash`.
static int pos_index_room(PosIndex *x, uint32_t entries, int fresh)
{
    if (fresh && x->cap)
    {
        memset(x->slot, 0, (size_t)x->cap * sizeof(uint32_t));
    }
    if (2 * (size_t)entries < x->cap)
    {
        return 0;
    }
    uint32_t cap = x->cap ? x->cap : 64; // 256 bytes: the three indexes share a page of the heap
    while (cap <= 2 * (size_t)entries)
    {
        cap *= 2;
    }
    free(x->slot);
    x->slot = (uint32_t *)calloc(cap, sizeof(uint32_t));
    if (!x->slot)
    {
        fprintf(stderr, "fatal: out of memory\n");
        exit(2);
    }
    x->cap = cap;
    return 1; // emptied: the caller puts its entries back
}

static void pos_index_put(PosIndex *x, uint32_t h, uint32_t pos)
{
    for (h &= x->cap - 1; x->slot[h]; h = (h + 1) & (x->cap - 1))
    {
    }
    x->slot[h] = pos + 1;
}

// The folders by path, 1 + a domain.
static PosIndex domain_by_path;

static uint32_t domain_slot(const char *dir, size_t len)
{
    return (uint32_t)hash_bytes(dir, len, 9);
}

static uint32_t domain_intern(const char *dir, size_t len)
{
    if (pos_index_room(&domain_by_path, cx.ndomains + 1, cx.ndomains == 0))
    {
        for (uint32_t i = 0; i < cx.ndomains; i++)
        {
            pos_index_put(&domain_by_path, domain_slot(cx.domains[i], strlen(cx.domains[i])), i);
        }
    }
    uint32_t mask = domain_by_path.cap - 1, h = domain_slot(dir, len) & mask;
    for (; domain_by_path.slot[h]; h = (h + 1) & mask)
    {
        uint32_t i = domain_by_path.slot[h] - 1;
        if (strlen(cx.domains[i]) == len && memcmp(cx.domains[i], dir, len) == 0)
        {
            return i;
        }
    }
    if (cx.ndomains == MAX_DOMAINS)
    {
        fprintf(stderr, "fatal: too many domains (limit is %u)\n", MAX_DOMAINS);
        exit(2);
    }
    cx.domains[cx.ndomains] = arena_strndup(dir, len);
    cx.domain_names[cx.ndomains] = base_name(cx.domains[cx.ndomains]);
    domain_by_path.slot[h] = cx.ndomains + 1;
    return cx.ndomains++;
}

// The absolute form of `path` with `.`, `..` and repeated slashes removed, written to `out`.
// Purely lexical: realpath() walks every component through the file system and costs about
// 100-200 us per call on macOS, more than compiling a small file. Files reached through a link
// are still recognised as one by their inode (see unit_load). Returns the length, 0 if too long.
static size_t path_normalize(const char *path, char *out, size_t cap)
{
    static char cwd[PATH_MAX];
    static size_t cwd_len;
    size_t n = 0;

    if (path[0] != '/')
    {
        if (!cwd_len)
        {
            if (!getcwd(cwd, sizeof(cwd)))
            {
                return 0;
            }
            cwd_len = strlen(cwd);
        }
        if (cwd_len >= cap)
        {
            return 0;
        }
        memcpy(out, cwd, cwd_len);
        n = cwd_len;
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
                n--; // drop the '/' too; at the root this leaves n == 0, which is "/"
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
    out[n] = '\0';
    return n;
}

// Reads a regular file into the arena: one open, fstat, read and close, no stdio.
// Returns the descriptor's identity through dev/ino, or 0 if the file cannot be read.
static const char *read_source(const char *path, size_t *len, uint64_t *dev, uint64_t *ino)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
    {
        cache_read_seen(path, NULL, 0); // (a build that would find it here is another build)
        return NULL;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
    {
        close(fd);
        cache_read_seen(path, NULL, 0);
        return NULL;
    }
    size_t size = (size_t)st.st_size;
    char *buffer = (char *)arena_alloc(size + 1 + SOURCE_PADDING);
    size_t got = 0;
    while (got < size)
    {
        ssize_t r = read(fd, buffer + got, size - got);
        if (r <= 0)
        {
            break;
        }
        got += (size_t)r;
    }
    close(fd);
    cache_read_seen(path, buffer, got);
    arena_shrink(buffer, size + 1 + SOURCE_PADDING, got + 1 + SOURCE_PADDING);
    memset(buffer + got, 0, 1 + SOURCE_PADDING);
    *len = strlen(buffer); // a stray NUL byte ends the source
    *dev = (uint64_t)st.st_dev;
    *ino = (uint64_t)st.st_ino;
    return buffer;
}

static Unit *unit_from_source(const char *path, const char *canon, size_t canon_len, const char *src,
                              size_t len, uint64_t dev, uint64_t ino);

// The loaded units by canonical path and by inode: 1 + an index in cx.units. Emptied when a
// compilation loads its first unit, grown with the units.
static PosIndex unit_by_path, unit_by_inode;

static uint32_t path_slot(const char *canon, size_t len)
{
    return (uint32_t)hash_bytes(canon, len, 7);
}

static uint32_t inode_slot(uint64_t dev, uint64_t ino)
{
    uint64_t k[2] = {dev, ino};
    return (uint32_t)hash_bytes(k, sizeof(k), 8);
}

static Unit *unit_by_canon(const char *canon, size_t len)
{
    uint32_t mask = unit_by_path.cap - 1;
    for (uint32_t h = path_slot(canon, len) & mask; unit_by_path.cap && unit_by_path.slot[h]; h = (h + 1) & mask)
    {
        uint32_t i = unit_by_path.slot[h] - 1;
        if (i < cx.nunits && strcmp(cx.units[i].canon, canon) == 0)
        {
            return &cx.units[i];
        }
    }
    return NULL;
}

static Unit *unit_by_file(uint64_t dev, uint64_t ino)
{
    uint32_t mask = unit_by_inode.cap - 1;
    for (uint32_t h = inode_slot(dev, ino) & mask; unit_by_inode.cap && unit_by_inode.slot[h]; h = (h + 1) & mask)
    {
        uint32_t i = unit_by_inode.slot[h] - 1;
        if (i < cx.nunits && cx.units[i].dev == dev && cx.units[i].ino == ino)
        {
            return &cx.units[i];
        }
    }
    return NULL;
}

static void unit_index_add(const Unit *u)
{
    // (u is in cx.units already: a grown index takes it back with the others)
    int fresh = u->id == 0;
    if (pos_index_room(&unit_by_path, u->id + 1, fresh) | pos_index_room(&unit_by_inode, u->id + 1, fresh))
    {
        memset(unit_by_path.slot, 0, (size_t)unit_by_path.cap * sizeof(uint32_t));
        memset(unit_by_inode.slot, 0, (size_t)unit_by_inode.cap * sizeof(uint32_t));
        for (uint32_t i = 0; i <= u->id; i++)
        {
            const Unit *v = &cx.units[i];
            pos_index_put(&unit_by_path, path_slot(v->canon, strlen(v->canon)), i);
            if (v->dev || v->ino) // (a unit made from text has no file)
            {
                pos_index_put(&unit_by_inode, inode_slot(v->dev, v->ino), i);
            }
        }
        return;
    }
    pos_index_put(&unit_by_path, path_slot(u->canon, strlen(u->canon)), u->id);
    if (u->dev || u->ino)
    {
        pos_index_put(&unit_by_inode, inode_slot(u->dev, u->ino), u->id);
    }
}

static Unit *load_unit(const char *path)
{
    char canon[PATH_MAX];
    size_t canon_len = path_normalize(path, canon, sizeof(canon));
    if (!canon_len)
    {
        return NULL;
    }
    // Same path as a loaded file: no system call at all.
    Unit *known = unit_by_canon(canon, canon_len);
    if (known)
    {
        return known;
    }

    // Opening is the existence test: a missing file costs one failed open(), and leaves
    // nothing behind (no domain, no strings), so probing candidate paths is cheap.
    ArenaMark mark = arena_mark();
    size_t len = 0;
    uint64_t dev = 0, ino = 0;
    Span was = span_enter(SPAN_READ);
    const char *src = read_source(canon, &len, &dev, &ino);
    span_leave(was);
    if (!src)
    {
        arena_release(mark);
        return NULL;
    }
    if ((known = unit_by_file(dev, ino)))
    {
        arena_release(mark); // the same file under another name (a link)
        return known;
    }
    return unit_from_source(path, canon, canon_len, src, len, dev, ino);
}

Unit *unit_load(const char *path)
{
    Span was = span_enter(SPAN_PARSE);
    Unit *r = load_unit(path);
    span_leave(was);
    return r;
}

// A unit from its source text, read from disk or made by the compiler.
static Unit *unit_from_source(const char *path, const char *canon, size_t canon_len, const char *src,
                              size_t len, uint64_t dev, uint64_t ino)
{
    if (cx.nunits == MAX_UNITS)
    {
        fprintf(stderr, "fatal: too many source files (limit is %u)\n", MAX_UNITS);
        exit(2);
    }

    Unit *u = &cx.units[cx.nunits];
    *u = (Unit){.id = cx.nunits, .src = src, .len = len, .dev = dev, .ino = ino};
    u->path = arena_strndup(path, strlen(path));
    u->canon = arena_strndup(canon, canon_len);

    const char *base = base_name(u->canon);
    size_t dir_len = base > u->canon + 1 ? (size_t)(base - u->canon) - 1 : 1;
    u->domain = domain_intern(u->canon, dir_len);
    u->in_std = u->id && opt.std_dir && strcmp(cx.domains[u->domain], opt.std_dir) == 0;
    u->is_manifest = strcmp(base, "mod.modal") == 0;
    if (u->is_manifest && !cx.manifest_unit[u->domain]) // (one per folder: paths and inodes dedupe)
    {
        cx.manifest_unit[u->domain] = u->id + 1;
    }

    if (u->is_manifest)
    {
        u->name = domain_name(u->domain);
        u->name_len = (int)strlen(u->name);
    }
    else
    {
        const char *dot = strrchr(base, '.');
        u->name = base;
        u->name_len = dot ? (int)(dot - base) : (int)strlen(base);
    }

    cx.nunits++;
    unit_index_add(u);

    uint64_t t = clock_ns();
    int lex_errors = scan_all(u->path, u->src, u->len, opt.eager, &u->tokens, &u->max_body);
    u->errors += lex_errors;
    cx.errors += lex_errors;

    t = phase_end(PHASE_SCAN, t);

    // The node array starts small and doubles; slot 0 means "no node".
    node_new(u, AST_NONE, 0, 0, 0);

    Parser parser;
    parser_init(&parser, u);
    u->root = parse_program(&parser);
    // A `&` no text has, after the EOF (the parser never reads it): the checker makes `&xs` of a
    // stage's value with it. There is room: a file of n bytes has at most n + 1 tokens, of n + 3.
    u->amp_tok = (uint32_t)u->tokens.size;
    u->tokens.data[u->tokens.size++] = (Token){.off = (uint32_t)(u->src - token_base), .len = 1, .kind = TOK_AMP};
    static const char held[] = "0held"; // (no program's name starts with a digit)
    static const char *held_text;       // in the arena, where a token's text is
    static const char *held_base;
    if (held_base != token_base || !held_text)
    {
        held_text = (const char *)memcpy(arena_alloc(sizeof(held)), held, sizeof(held));
        held_base = token_base;
    }
    u->held_tok = (uint32_t)u->tokens.size;
    u->tokens.data[u->tokens.size++] = (Token){.off = (uint32_t)(held_text - token_base), .len = sizeof(held) - 1,
                                               .kind = TOK_IDENTIFIER,
                                               .match = name_intern(held_text, sizeof(held) - 1)};

    // Both arrays end their regions, so they are cut to the declarations plus room for the
    // largest deferred body in place: the scanner bounded that body's token count while
    // skipping it, and a body has fewer nodes than tokens. Bodies are tokenized and parsed
    // into that room one at a time, so neither array grows or moves again, and the next file's
    // arrays start right after. Nothing is copied.
    // (and DEFAULT_TOKENS more, for the literals of another file's defaults: check.c, copy_default)
    u->decl_tokens = (uint32_t)u->tokens.size;
    size_t room = (u->max_body ? u->max_body + 16 : 0) + DEFAULT_TOKENS;
    u->tokens.cap = u->tokens.size + room;
    region_set_end(REGION_TOKENS, u->tokens.data + u->tokens.cap);
    u->nodes.cap = u->nodes.size + room;
    region_set_end(REGION_NODES, u->nodes.data + u->nodes.cap);

    cache_unit_loaded(u);
    t = phase_end(PHASE_PARSE, t);

    sema_declare(u);
    u->broken = u->errors > 0;
    phase_end(PHASE_DECLARE, t);
    return u;
}

// ---- import("target"): the machine compiled for, as compile-time values ------------------------
//
// `target := import("target")` reads what the compiler knows about the machine (MachineTarget,
// sema/layout.c) as constants: `target.ptr_size`, `target.arch`, `target.os`, `target.has_output`.
// They are compile-time values (docs/comptime.md §2.2): module level reads them, a body cannot.
// The module is made from text, once per compilation, and needs no file.
Unit *module_target_unit(void)
{
    static const char path[] = "/(compiler)/target.modal";
    Unit *known = unit_by_canon(path, sizeof(path) - 1); // (no file has this path)
    if (known && known->provided)
    {
        return known;
    }
    const MachineTarget *t = target_get();
    static const char *const arch[] = {[TCPU_ARM64] = "arm64", [TCPU_X86_64] = "x86_64"};
    static const char *const os[] = {[TOS_MACOS] = "macos", [TOS_LINUX] = "linux", [TOS_NONE] = "none"};
    char text[512];
    int n = snprintf(text, sizeof(text),
                     "-- made by the compiler: the machine this program is compiled for\n"
                     "ptr_size := %u\nword_size := %u\narch := \"%s\"\nos := \"%s\"\n"
                     "has_output := %s\nbig_endian := %s\n",
                     t->ptr_size, t->word_size, arch[t->cpu], os[t->os],
                     (t->caps & TCAP_SYSOUT) ? "true" : "false", t->big_endian ? "true" : "false");
    char *src = (char *)arena_alloc((size_t)n + 1);
    memcpy(src, text, (size_t)n + 1);
    Unit *u = unit_from_source(path, path, sizeof(path) - 1, src, (size_t)n, 0, 0);
    if (u)
    {
        u->provided = 1;
        u->bound = 1; // part of no domain's face rules: everyone may import it
    }
    return u;
}

// ---- import resolution -----------------------------------------------------------------------

// std's face is loaded by name: std/mod.modal binds a dozen files, and a program reaches a few
// (`import("std").type` needs type.modal, not vec.modal or file.modal). An import of std names
// what it wants with its selector; a binding of mod.modal brings its file in only once a name
// wants it. A use not by name (`std := import("std")`, `.*`, `.(a, b)`) wants all of it. type
// and assert are always wanted: typeof and the type functions find std's type without a name.
#define STD_WANT_MAX 32
static uint32_t std_face;      // 1 + std's mod.modal, once loaded
static uint8_t std_face_all;   // every binding: a use not by name, or a mod.modal it cannot tell
static uint64_t std_face_done; // the bindings (by declaration index) already linked
static uint32_t std_face_imports; // the imports of its text: all of them bindings' chains
static const char *std_want[STD_WANT_MAX];
static uint8_t std_want_len[STD_WANT_MAX];
static uint32_t std_nwant;

static void std_want_name(const char *name, size_t len)
{
    for (uint32_t i = 0; i < std_nwant; i++)
    {
        if (std_want_len[i] == len && memcmp(std_want[i], name, len) == 0)
        {
            return;
        }
    }
    if (std_nwant == STD_WANT_MAX || len > 255)
    {
        std_face_all = 1;
        return;
    }
    std_want[std_nwant] = name;
    std_want_len[std_nwant++] = (uint8_t)len;
}

static void std_want_import(const Unit *u, NodeId import)
{
    for (NodeId id = import + 1; id < u->nodes.size && id <= import + 4; id++)
    {
        const AstNode *n = NODE(u, id);
        if (n->kind == AST_SELECTOR && n->a == import)
        {
            const Token *t = TOK(u, n->tok);
            std_want_name(TSTART(t), t->len);
            return;
        }
    }
    std_face_all = 1;
}

static int std_wants(const Unit *m, NodeId decl)
{
    const Token *t = TOK(m, NODE(m, decl)->tok);
    for (uint32_t i = 0; i < std_nwant; i++)
    {
        if (std_want_len[i] == t->len && memcmp(std_want[i], TSTART(t), t->len) == 0)
        {
            return 1;
        }
    }
    return std_face_all;
}

static void std_face_reset(void)
{
    std_face = 0;
    std_face_all = 0;
    std_face_done = 0;
    std_nwant = 0;
    std_want_name("type", 4);
    std_want_name("assert", 6);
}

static uint32_t discover_imports(Unit *u, NodeId from, NodeId to);

// m is std's mod.modal, reached by an import or as the manifest of a file of std's folder, and not
// linked yet: its bindings are linked as they are wanted.
static void std_face_note(const Unit *m)
{
    if (std_face || !m || !m->is_manifest || m->id < cx.linked || !opt.std_dir)
    {
        return;
    }
    char path[PATH_MAX], canon[PATH_MAX];
    int n = snprintf(path, sizeof(path), "%s/mod.modal", opt.std_dir);
    if (n > 0 && (size_t)n < sizeof(path) && path_normalize(path, canon, sizeof(canon)) &&
        strcmp(canon, m->canon) == 0)
    {
        std_face = m->id + 1;
    }
}

// Links the bindings of std's mod.modal wanted since the last call. Returns whether it found any.
static int std_face_link(void)
{
    Unit *m = std_face ? &cx.units[std_face - 1] : NULL;
    if (!m || !m->root || m->broken)
    {
        return 0;
    }
    if (!std_face_done && !std_face_all) // lazy only when every import is a binding's chain
    {
        uint32_t imports = 0, bindings = 0, k = 0;
        for (NodeId id = 1; id < m->nodes.size; id++)
        {
            imports += NODE(m, id)->kind == AST_IMPORT;
        }
        for (NodeId d = NODE(m, m->root)->a; d; d = NEXT(m, d), k++)
        {
            bindings += NODE(m, d)->kind == AST_DEFINE && ast_import_root(m, NODE(m, d)->a);
        }
        std_face_all = imports != bindings || k > 64;
        std_face_imports = imports;
    }
    int found = 0, k = 0;
    for (NodeId d = NODE(m, m->root)->a; d && k < 64; d = NEXT(m, d), k++)
    {
        NodeId imp = NODE(m, d)->kind == AST_DEFINE ? ast_import_root(m, NODE(m, d)->a) : 0;
        if (!imp || (std_face_done >> k & 1) || !std_wants(m, d))
        {
            continue;
        }
        std_face_done |= (uint64_t)1 << k;
        discover_imports(m, imp, imp + 1);
        uint32_t target = NODE(m, imp)->a;
        if (target && cx.units[target - 1].domain == m->domain)
        {
            cx.units[target - 1].bound = 1; // (read_manifest's, for the bindings it did not see)
        }
        found = 1;
    }
    // every import is at module level, linked or not (the cache's test for imports in bodies)
    m->module_imports = std_face_all ? m->nimports : std_face_imports;
    return found;
}

// Finds the file an import names, relative to the importing file:
//   import("./a/b.modal")  that file
//   import("./a/b")        a/b.modal, or the domain a/b/mod.modal
//   import(b)              a bare name: also looked for in every folder above
// Only `std` may be missing from disk; any other import that resolves to nothing is an error.
static Unit *import_target(Unit *u, NodeId import)
{
    const Token *arg = TOK(u, NODE(u, import)->tok);
    const char *name = TSTART(arg);
    int len = arg->len;
    if (arg->kind == TOK_STRING)
    {
        name++;
        len -= (len >= 2 && TSTART(arg)[len - 1] == '"') ? 2 : 1;
    }
    if (len <= 0)
    {
        diag_at(u, NODE(u, import)->tok, "error", "import needs a module name");
        return NULL;
    }

    const char *slash = strrchr(u->path, '/');
    int dir_len = slash ? (int)(slash - u->path) : 1;
    const char *dir = slash ? u->path : ".";
    int relative = name[0] == '.' && (name[1] == '/' || (name[1] == '.' && name[2] == '/'));
    int has_ext = len > 6 && memcmp(name + len - 6, ".modal", 6) == 0;

    const char *rel = name; // "./x" composes as "dir/x", which reads better in diagnostics
    int rel_len = len;
    while (rel_len > 2 && rel[0] == '.' && rel[1] == '/')
    {
        rel += 2;
        rel_len -= 2;
    }

    // `std` is Modal source in the compiler's std folder (docs/std.md), read only when a
    // program imports it. Without the folder it stays external: what the compiler itself
    // provides (print, sys.put) still works, and nothing else is there.
    if (!relative && len == 6 && memcmp(name, "target", 6) == 0)
    {
        return module_target_unit();
    }
    if (!relative && len == 3 && memcmp(name, "std", 3) == 0)
    {
        char std_path[PATH_MAX];
        int n = opt.std_dir ? snprintf(std_path, sizeof(std_path), "%s/mod.modal", opt.std_dir) : -1;
        Unit *m = n > 0 && (size_t)n < sizeof(std_path) ? unit_load(std_path) : NULL;
        std_face_note(m);
        if (m && m->id + 1 == std_face)
        {
            std_want_import(u, import);
        }
        return m;
    }

    // A path (`./x`, `a/b`, `x.modal`) is looked for next to the importing file only. A bare
    // name is a module or a domain: it is looked for next to the file, then in each folder
    // above it, so `import("example")` means the same anywhere inside the project, including
    // inside `example/` itself, where it finds the domain's own mod.modal.
    char path[PATH_MAX];
    const char *const forms[] = {"%.*s/%.*s", "%.*s/%.*s.modal", "%.*s/%.*s/mod.modal"};
    int bare = !relative && !has_ext && !memchr(name, '/', (size_t)len);
    int up_len = dir_len;
    for (;;)
    {
        for (int i = has_ext ? 0 : 1; i < (has_ext ? 1 : 3); i++)
        {
            int n = snprintf(path, sizeof(path), forms[i], up_len, dir, rel_len, rel);
            if (n > 0 && (size_t)n < sizeof(path))
            {
                Unit *target = unit_load(path); // a failed open() is the "not found"
                if (target)
                {
                    return target;
                }
            }
        }
        if (!bare || !slash)
        {
            break;
        }
        while (up_len > 0 && dir[up_len - 1] != '/') // one folder up
        {
            up_len--;
        }
        if (up_len <= 1)
        {
            break;
        }
        up_len--; // drop the '/'
    }

    // Nothing was found. An unresolved import is always an error, so a mistyped or
    // unreachable path can never pass unchecked.
    if (has_ext)
    {
        diag_at(u, NODE(u, import)->tok, "error", "cannot find module %.*s (looked for %.*s/%.*s)",
                arg->len, TSTART(arg), dir_len, dir, rel_len, rel);
    }
    else
    {
        diag_at(u, NODE(u, import)->tok, "error",
                "cannot find module %.*s (looked for %.*s/%.*s.modal and %.*s/%.*s/mod.modal%s)",
                arg->len, TSTART(arg), dir_len, dir, rel_len, rel, dir_len, dir, rel_len, rel,
                bare ? ", and in the folders above" : "");
    }
    return NULL;
}

// The import chain a top-level declaration carries, if any.
static NodeId decl_chain(const Unit *u, NodeId decl)
{
    const AstNode *n = NODE(u, decl);
    NodeId expr = n->kind == AST_DEFINE ? n->a : n->kind == AST_VAL_DECL ? n->b : decl;
    return ast_import_root(u, expr) ? expr : 0;
}

// ---- location rules --------------------------------------------------------------------------

// Like Go's internal/: a domain can be imported from its parent folder and from anything
// below that parent. Further out, it is reached only through the parent's mod.modal. Any file
// of a domain in reach can be imported: what another domain uses is public (std.md §10).
// A file sees its own domain and every domain above it, as a child sees its ancestors.
static int sees_inside(const Unit *u, const Unit *target)
{
    const char *tdir = cx.domains[target->domain];
    const char *udir = cx.domains[u->domain];
    size_t tlen = strlen(tdir);
    return strncmp(udir, tdir, tlen) == 0 && (udir[tlen] == '/' || udir[tlen] == '\0');
}

static int may_import(Unit *u, uint32_t tok, const Unit *target)
{
    if (sees_inside(u, target))
    {
        return 1;
    }

    const char *tdir = cx.domains[target->domain];
    const char *udir = cx.domains[u->domain];
    const char *slash = strrchr(tdir, '/');
    size_t plen = slash ? (size_t)(slash - tdir) : 0;
    int is_std = opt.std_dir && strcmp(tdir, opt.std_dir) == 0; // a root wherever it lives

    if (!is_std && (strncmp(udir, tdir, plen) != 0 || (udir[plen] != '/' && udir[plen] != '\0')))
    {
        const char *parent_end = tdir + plen;
        const char *parent = parent_end;
        while (parent > tdir && parent[-1] != '/')
        {
            parent--;
        }
        diag_at(u, tok, "error",
                "domain '%s' is internal to '%.*s'. From here, reach it through %.*s/mod.modal",
                domain_name(target->domain), (int)(parent_end - parent), parent,
                (int)(parent_end - parent), parent);
        return 0;
    }
    return 1;
}

// ---- chain evaluation ------------------------------------------------------------------------

// Where a binding leads: `john := import("./john")` leads into john's module scope.
static Target follow_import(SymId id, int depth)
{
    const Symbol *s = SYM(id);
    Unit *owner = &cx.units[s->unit];
    const AstNode *decl = NODE(owner, s->decl);

    // `a := import(x).y` and also the aliases built on it: `b := a.z`, `c := b`.
    if (decl->kind != AST_DEFINE || depth >= FOLLOW_MAX)
    {
        return (Target){0};
    }
    return chain_eval(owner, decl->a, CHAIN_SILENT, depth + 1);
}

// What one name may reach across files. Every member and module-level name of a domain can be
// used; a use from another domain makes it public (std.md §10). What stays out of reach is the
// compile-time side of a domain: its mod.modal configuration and functions. Returns 0 after
// reporting a violation.
static int may_see(Unit *u, uint32_t tok, SymId id)
{
    const Token *name = TOK(u, tok);
    Symbol *s = SYM(id);
    Unit *owner = &cx.units[s->unit];

    if (owner->is_manifest && !sees_inside(u, owner))
    {
        if (s->kind == SYM_CONST)
        {
            diag_at(u, tok, "error", "'%.*s' is configuration of domain '%s', not part of its face",
                    name->len, TSTART(name), domain_name(owner->domain));
            return 0;
        }
        if (s->kind == SYM_METHOD) // compile time only, like C's `static` (docs/comptime.md §2.2)
        {
            diag_at(u, tok, "error",
                    "'%.*s' is a function of %s's mod.modal: it runs in the compiler for domain '%s' "
                    "only. To share it, define it in a module of the domain",
                    name->len, TSTART(name), domain_name(owner->domain), domain_name(owner->domain));
            return 0;
        }
        return 1; // a module mod.modal binds: a name for it
    }
    if (owner->domain != u->domain && !owner->provided && !owner->is_manifest)
    {
        s->flags |= SYM_F_PUBLIC;
        audit_use(id, u->domain);
    }
    return 1;
}

// Resolves one name of a chain inside `cur`.
static Target chain_step(Unit *u, uint32_t tok, Target cur, ChainMode mode, int depth)
{
    const Token *name = TOK(u, tok);
    const char *container = cur.unit->name;
    int container_len = cur.unit->name_len;

    if (cur.scope && cur.scope->owner)
    {
        container = symbol_name(cur.scope->owner, &container_len);
    }

    SymId id = cur.scope ? scope_find_token(cur.scope, name) : 0;
    if (!id)
    {
        if (mode == CHAIN_CHECK)
        {
            diag_at(u, tok, "error", "'%.*s' has no member '%.*s'", container_len, container,
                    name->len, TSTART(name));
        }
        return (Target){0};
    }
    if (mode == CHAIN_CHECK && !may_see(u, tok, id))
    {
        return (Target){0};
    }

    Unit *owner = &cx.units[SYM(id)->unit];
    switch (SYM(id)->kind)
    {
    case SYM_STRUCT:
        return (Target){owner, scope_at(SYM(id)->scope_ref), 1};
    case SYM_IMPORT:
        return follow_import(id, depth);
    default:
        return (Target){owner, NULL, 1}; // a field, method or constant: nothing below it
    }
}

static void chain_items(Unit *u, NodeId item, Target cur, ChainMode mode, int depth)
{
    for (; item; item = NEXT(u, item))
    {
        chain_step(u, NODE(u, item)->tok, cur, mode, depth);
    }
}

static int is_chain_segment(uint8_t kind)
{
    return kind == AST_SELECTOR || kind == AST_IMPORT_ALL || kind == AST_IMPORT_PICK;
}

// Walks a chain from its base outwards. The base is either an import, as in
// import(x).a.b / .* / .(c, d), or a name bound to one, as in `ex.a.b` after
// `ex := import(x)`: member access gets exactly the same checks as a direct import.
static Target chain_eval(Unit *u, NodeId chain, ChainMode mode, int depth)
{
    NodeId segs[CHAIN_MAX];
    int n = 0;
    NodeId id = chain;

    while (is_chain_segment(NODE(u, id)->kind))
    {
        if (n == CHAIN_MAX)
        {
            if (mode == CHAIN_CHECK)
            {
                diag_at(u, NODE(u, id)->tok, "error", "import chain is too long");
            }
            return (Target){0};
        }
        segs[n++] = id;
        id = NODE(u, id)->a;
    }

    const AstNode *base = NODE(u, id);
    Target cur = {0};

    if (base->kind == AST_IMPORT)
    {
        uint32_t target = base->a; // (an import's target: 1 + a unit, set by the linker)
        if (!target || cx.units[target - 1].broken)
        {
            return (Target){0}; // external module, or one that did not compile
        }
        cur = (Target){&cx.units[target - 1], cx.units[target - 1].scope, 1};
        if (mode == CHAIN_CHECK && !may_import(u, base->tok, cur.unit))
        {
            return (Target){0};
        }
    }
    else if (base->kind == AST_IDENT)
    {
        const Token *name = TOK(u, base->tok);
        SymId binding = scope_find_token(u->scope, name);
        if (!binding || (SYM(binding)->kind != SYM_IMPORT && SYM(binding)->kind != SYM_CONST))
        {
            return (Target){0}; // a local value, `self`, ...: not a module path
        }
        cur = follow_import(binding, depth);
    }
    else
    {
        return (Target){0};
    }

    while (n > 0 && cur.known)
    {
        const AstNode *seg = NODE(u, segs[--n]);
        switch (seg->kind)
        {
        case AST_SELECTOR:
            cur = chain_step(u, seg->tok, cur, mode, depth);
            break;
        case AST_IMPORT_PICK:
            chain_items(u, seg->b, cur, mode, depth);
            return cur;
        default: // AST_IMPORT_ALL: brings in whatever is visible
            return cur;
        }
    }
    return cur;
}

// Checks every module path in a file, wherever it is written: top level or inside a body,
// spelled as an import or as member access on a binding.
//
// The node array is scanned linearly, not walked as a tree: a chain is checked once, from
// its outermost node, and a first pass marks which chain nodes sit inside another (one bit
// per node) so the second can tell. Two sequential sweeps over a flat array are several
// times cheaper than a traversal, and a file with no import is skipped outright, since no
// name in it can lead to another module.
void module_check_paths(Unit *u, NodeId from, NodeId to)
{
    if (!u->nimports || from >= to)
    {
        return;
    }

    ArenaMark mark = arena_mark();
    size_t words = (to - from + 63) / 64;
    uint64_t *inner = (uint64_t *)arena_alloc(words * sizeof(uint64_t));
    memset(inner, 0, words * sizeof(uint64_t));

    for (NodeId id = from; id < to; id++)
    {
        const AstNode *n = NODE(u, id);
        NodeId child = is_chain_segment(n->kind) ? n->a : n->kind == AST_VAL_DECL ? n->b : 0;
        if (child >= from) // a chain's inner nodes are created just before it
        {
            inner[(child - from) >> 6] |= (uint64_t)1 << ((child - from) & 63);
        }
    }

    for (NodeId id = from; id < to; id++)
    {
        const AstNode *n = NODE(u, id);
        if (n->kind == AST_VAL_DECL)
        {
            Target end = chain_eval(u, n->b, CHAIN_CHECK, 0);
            if (end.known)
            {
                chain_items(u, n->a, end, CHAIN_CHECK, 0);
            }
        }
        else if ((n->kind == AST_IMPORT || is_chain_segment(n->kind)) &&
                 !(inner[(id - from) >> 6] >> ((id - from) & 63) & 1))
        {
            NodeId base = id;
            while (is_chain_segment(NODE(u, base)->kind))
            {
                base = NODE(u, base)->a;
            }
            uint8_t kind = NODE(u, base)->kind;
            if (kind == AST_IMPORT || kind == AST_IDENT)
            {
                chain_eval(u, id, CHAIN_CHECK, 0);
            }
        }
    }
    arena_release(mark);
}

// Finds the file behind every import among the nodes [from, to) of a unit. Returns how many
// imports were found.
// `import("std").io...` and `import("std").sys...` are the compiler's namespaces (print, put:
// docs/std.md §4): they stay external, so a program that only prints reads no std file. The
// selector on an import is created right after it.
static int compiler_namespace(const Unit *u, NodeId import)
{
    const Token *arg = TOK(u, NODE(u, import)->tok);
    if (!((arg->len == 5 && memcmp(TSTART(arg), "\"std\"", 5) == 0) ||
          (arg->len == 3 && memcmp(TSTART(arg), "std", 3) == 0)))
    {
        return 0;
    }
    for (NodeId id = import + 1; id < u->nodes.size && id <= import + 4; id++)
    {
        const AstNode *n = NODE(u, id);
        if (n->kind == AST_SELECTOR && n->a == import)
        {
            const Token *t = TOK(u, n->tok);
            if (t->len == 2 && memcmp(TSTART(t), "io", 2) == 0)
            {
                // `import("std").io.file`: std's, in Modal (std/io.modal; study, I4)
                const AstNode *next = id + 1 < u->nodes.size ? NODE(u, id + 1) : NULL;
                const Token *m = next && next->kind == AST_SELECTOR && next->a == id ? TOK(u, next->tok) : NULL;
                return !(m && m->len == 4 && memcmp(TSTART(m), "file", 4) == 0);
            }
            return t->len == 3 && memcmp(TSTART(t), "sys", 3) == 0;
        }
    }
    return 0;
}

static uint32_t discover_imports(Unit *u, NodeId from, NodeId to)
{
    uint32_t found = 0;
    for (NodeId id = from; id < to; id++)
    {
        if (NODE(u, id)->kind == AST_IMPORT)
        {
            Unit *target = compiler_namespace(u, id) ? NULL : import_target(u, id);
            NODE(u, id)->a = target ? target->id + 1 : 0;
            found++;
        }
    }
    u->nimports += found;
    return found;
}

// ---- mod.modal: configuration and the face of the domain ----------------------------------------

typedef enum
{
    CONFIG_BOOL,
    CONFIG_STRING,
    CONFIG_INT, // a whole number of bytes
} ConfigKind;

// The closed set of behaviour switches. A name outside it is an error, so a typo never
// silently does nothing.
// `build` marks the build's own (study C2): they go in build.modal, beside the entry file, and a
// mod.modal that sets one is told so. The others are the domain's.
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
    // Memory budgets, checked when the program is compiled (native backend):
    {"max_code", CONFIG_INT, 1}, // bytes of machine code the program may take (flash)
    {"max_ram", CONFIG_INT, 1},  // bytes of memory it may use at run time: stacks and buffers
    {"stack", CONFIG_INT, 1},    // bytes of value stack for a program whose depth is not known
    {"output_buffer", CONFIG_INT, 1}, // bytes buffered before the system output is written
    {"fork_message", CONFIG_INT, 1},  // bytes of a failed branch's message a fork keeps, or "all"
    // Compile time (docs/comptime.md §4): what one evaluation may take.
    {"comptime_steps", CONFIG_INT, 1}, // MIR instructions (1,000,000 by default)
    {"comptime_depth", CONFIG_INT, 1}, // nested calls (1,000 by default)
    // The memory map of a bare-metal target (`--target arm64-none`): where the image goes and
    // where the stack is. flash_size and ram_size are also the default max_code and max_ram.
    {"flash_origin", CONFIG_INT, 1},
    {"flash_size", CONFIG_INT, 1},
    {"ram_origin", CONFIG_INT, 1},
    {"ram_size", CONFIG_INT, 1},
};

// In a manifest, `name := <literal>` is configuration; `name := import(...)` binds a module.
static int is_config(const Unit *u, NodeId decl)
{
    const AstNode *n = NODE(u, decl);
    return n->kind == AST_DEFINE && NODE(u, n->a)->kind != AST_FN_LIT && !ast_import_root(u, n->a);
}

static void check_config(Unit *u, NodeId decl)
{
    const Token *name = TOK(u, NODE(u, decl)->tok);
    const AstNode *value = NODE(u, NODE(u, decl)->a);
    const Token *vt = TOK(u, value->tok);

    for (size_t i = 0; i < sizeof(config_keys) / sizeof(config_keys[0]); i++)
    {
        if (strlen(config_keys[i].name) != (size_t)name->len ||
            memcmp(config_keys[i].name, TSTART(name), (size_t)name->len) != 0)
        {
            continue;
        }
        if (config_keys[i].build)
        {
            diag_at(u, NODE(u, decl)->tok, "error",
                    "'%.*s' is the build's, not the domain's: write it in build.modal, beside the entry file",
                    name->len, TSTART(name));
            return;
        }
        int is_bool =
            value->kind == AST_IDENT && ((vt->len == 4 && !memcmp(TSTART(vt), "true", 4)) ||
                                         (vt->len == 5 && !memcmp(TSTART(vt), "false", 5)));
        int is_int = value->kind == AST_NUMBER_LIT && !memchr(TSTART(vt), '.', vt->len);
        int ok = config_keys[i].kind == CONFIG_BOOL  ? is_bool
                 : config_keys[i].kind == CONFIG_INT ? is_int
                                                     : value->kind == AST_STRING_LIT;
        if (!ok)
        {
            diag_at(u, value->tok, "error", "'%.*s' expects %s", name->len, TSTART(name),
                    config_keys[i].kind == CONFIG_BOOL  ? "true or false"
                    : config_keys[i].kind == CONFIG_INT ? "a whole number of bytes"
                                                        : "a string");
        }
        return;
    }
    diag_at(u, NODE(u, decl)->tok, "error",
            "'%.*s' is not a known configuration of a domain (known: implicit_self, nil_return, "
            "profile, version; the build's own go in build.modal)",
            name->len, TSTART(name));
}

// Reads one mod.modal: validates its configuration and marks the modules it binds.
static void read_manifest(Unit *m)
{
    for (NodeId d = NODE(m, m->root)->a; d; d = NEXT(m, d))
    {
        if (is_config(m, d))
        {
            check_config(m, d);
            continue;
        }
        NodeId chain = decl_chain(m, d);
        uint32_t target = chain ? NODE(m, ast_import_root(m, chain))->a : 0;
        if (target && cx.units[target - 1].domain == m->domain)
        {
            cx.units[target - 1].bound = 1;
        }
    }
}

// The domain's mod.modal, when it is loaded and clean.
static const Unit *domain_manifest_unit(uint32_t domain)
{
    uint32_t at = cx.manifest_unit[domain];
    const Unit *m = at ? &cx.units[at - 1] : NULL;
    return m && !m->broken ? m : NULL;
}

int domain_config_bool(uint32_t domain, const char *key, int fallback)
{
    size_t klen = strlen(key);
    const Unit *m = domain_manifest_unit(domain);
    if (m)
    {
        for (NodeId d = NODE(m, m->root)->a; d; d = NEXT(m, d))
        {
            const Token *name = TOK(m, NODE(m, d)->tok);
            if (is_config(m, d) && name->len == klen && memcmp(TSTART(name), key, klen) == 0)
            {
                const Token *v = TOK(m, NODE(m, NODE(m, d)->a)->tok);
                return v->len == 4 && memcmp(TSTART(v), "true", 4) == 0;
            }
        }
    }
    return fallback;
}

uint64_t domain_config_int(uint32_t domain, const char *key, uint64_t fallback)
{
    size_t klen = strlen(key);
    const Unit *m = domain_manifest_unit(domain);
    if (m)
    {
        for (NodeId d = NODE(m, m->root)->a; d; d = NEXT(m, d))
        {
            const Token *name = TOK(m, NODE(m, d)->tok);
            const AstNode *v = NODE(m, NODE(m, d)->a);
            if (is_config(m, d) && name->len == klen && memcmp(TSTART(name), key, klen) == 0 &&
                v->kind == AST_NUMBER_LIT)
            {
                const Token *t = TOK(m, v->tok);
                uint64_t n = 0;
                number_value(TSTART(t), t->len, &n, NULL);
                return n;
            }
        }
    }
    return fallback;
}

// A function the domain's mod.modal declares: every file of the domain sees it by its name, after
// its own declarations (docs/comptime.md §2.2). It runs only in the compiler, so it stays
// inside the domain, as C's `static` keeps a function inside its file.
SymId module_domain_function(const Unit *u, const Token *name)
{
    if (u->is_manifest)
    {
        return 0; // its own scope already has them
    }
    const Unit *m = domain_manifest_unit(u->domain);
    if (!m)
    {
        return 0;
    }
    SymId s = scope_find_token(m->scope, name);
    if (s && SYM(s)->kind == SYM_CONST && is_config(m, SYM(s)->decl))
    {
        return s; // the domain's configuration: a compile-time value (`max_ram`)
    }
    return s && SYM(s)->kind == SYM_METHOD ? s : 0;
}

int module_wildcard_provides(Unit *u, const char *name, size_t len)
{
    for (NodeId d = NODE(u, u->root)->a; d; d = NEXT(u, d))
    {
        NodeId chain = decl_chain(u, d);
        if (!chain || NODE(u, chain)->kind != AST_IMPORT_ALL)
        {
            continue;
        }
        Target t = chain_eval(u, chain, CHAIN_SILENT, 0);
        if (!t.known || !t.scope)
        {
            return 1; // an external module: its names cannot be listed, so it may provide it
        }
        if (scope_find(t.scope, name, len))
        {
            return 1;
        }
    }
    return 0;
}

// One line of a contract: the signature, then its kind in a column (two spaces at least).
static void sig_line(const char *indent, const char *sig, const char *kind)
{
    int w = printf("%s%s", indent, sig);
    if (*kind)
    {
        printf("%*s%s", w <= 38 ? 40 - w : 2, "", kind);
    }
    putchar('\n');
}

// The effect card under a function's line: `effects: prints, error`, or `effects: none`.
static void effects_line(const char *indent, SymId fn)
{
    static const char *const names[] = {"prints", "device", "global", "error", "stops", "allocates", "system"};
    static const int bits[] = {EFFECT_PRINTS, EFFECT_DEVICE, EFFECT_GLOBAL, EFFECT_ERROR, EFFECT_STOPS,
                               EFFECT_ALLOCATES, EFFECT_SYSTEM};
    int fx = sema_effects(fn);
    if (fx < 0)
    {
        return;
    }
    printf("%seffects:", indent);
    const char *sep = " ";
    for (int i = 0; i < 7; i++)
    {
        if (fx & bits[i])
        {
            printf("%s%s", sep, names[i]);
            sep = ", ";
        }
    }
    puts(fx ? "" : " none");
}

// The derived contract: what other domains can rely on. Nobody writes this by hand.
void contract_print(void)
{
    char sig[256];

    for (uint32_t i = 0; i < cx.nunits; i++)
    {
        Unit *m = &cx.units[i];
        if (!m->is_manifest)
        {
            continue;
        }
        printf("== contract: %s  (%s)\n", domain_name(m->domain), m->path);

        for (NodeId d = NODE(m, m->root)->a; d; d = NEXT(m, d))
        {
            const AstNode *n = NODE(m, d);
            if (is_config(m, d))
            {
                const Token *k = TOK(m, n->tok), *v = TOK(m, NODE(m, n->a)->tok);
                printf("config %.*s = %.*s\n", k->len, TSTART(k), v->len, TSTART(v));
            }
            else if (n->kind == AST_METHOD_DECL || (n->kind == AST_DEFINE && !decl_chain(m, d)))
            {
                sig_line("", ast.sig_str(m, d, sig, sizeof(sig)),
                         n->kind == AST_METHOD_DECL ? "compile time  (declared in mod.modal)" : "");
            }
        }

        for (uint32_t j = 0; j < cx.nunits; j++)
        {
            Unit *u = &cx.units[j];
            if (u->domain != m->domain || u->is_manifest)
            {
                continue;
            }
            // What other domains use of this module (public by use, std.md §10).
            int header = 0;
            for (SymId id = 1; id < cx.syms.size; id++)
            {
                const Symbol *s = SYM(id);
                int len;
                const char *name = symbol_name(id, &len);
                if (s->unit != u->id || (s->flags & SYM_F_LITERAL) || !(s->flags & SYM_F_PUBLIC))
                {
                    continue;
                }
                if (!header)
                {
                    printf("module %.*s\n", u->name_len, u->name);
                    header = 1;
                }
                if (s->kind == SYM_STRUCT)
                {
                    printf("  type %.*s\n", len, name);
                }
                else if (s->kind == SYM_FIELD)
                {
                    char t[64];
                    printf("    %.*s: %s%s\n", len, name, type_str(sema_value_type(u, id), t, sizeof(t)),
                           (s->flags & SYM_F_MUT) ? "  (writable)" : "");
                }
                else
                {
                    char why[160];
                    sig_line(s->owner ? "    " : "  ", ast.sig_str(u, s->decl, sig, sizeof(sig)),
                             s->kind == SYM_METHOD ? sema_fn_kind(id, why, sizeof(why)) : "");
                    if (s->kind == SYM_METHOD)
                    {
                        effects_line(s->owner ? "        " : "      ", id);
                    }
                }
            }
        }
        putchar('\n');
    }

    // Files no contract covers (no mod.modal binds them, as an entry file): their functions and
    // kinds, which is what a reader of this file can rely on.
    for (uint32_t j = 0; j < cx.nunits; j++)
    {
        Unit *u = &cx.units[j];
        if (u->is_manifest || u->bound)
        {
            continue;
        }
        int header = 0;
        for (SymId id = 1; id < cx.syms.size; id++)
        {
            const Symbol *s = SYM(id);
            if (s->unit != u->id || s->kind != SYM_METHOD || (s->flags & SYM_F_LITERAL))
            {
                continue;
            }
            if (!header)
            {
                printf("== functions: %s\n", u->path);
                header = 1;
            }
            char why[160];
            if (sema_is_generic(id))
            {
                sig_line("  ", ast.sig_str(u, s->decl, sig, sizeof(sig)), "generic: made once per type, below");
                continue;
            }
            if (sema_spec_index(id)) // a specialization: its own types, as made
            {
                size_t k = sema_fn_text(u, id, sig, sizeof(sig));
                (void)k;
                memmove(sig + 2, sig + 9, strlen(sig + 9) + 1); // `function ` -> `  ` (indented under it)
                sig[0] = sig[1] = ' ';
            }
            else
            {
                ast.sig_str(u, s->decl, sig, sizeof(sig));
            }
            sig_line("  ", sig, sema_fn_kind(id, why, sizeof(why)));
            effects_line(sema_spec_index(id) ? "        " : "      ", id);
            {
                uint8_t panics;
                const uint64_t *ids;
                uint32_t nids;
                int any;
                if (sema_error_set(id, &panics, &ids, &nids, &any) >= 0 && (panics || nids || any))
                {
                    char line[600], name[64];
                    size_t ll = 0;
                    for (uint32_t i = 0; i < nids && ll + 70 < sizeof(line); i++)
                    {
                        sema_error_name(ids[i], name, sizeof(name));
                        ll += (size_t)snprintf(line + ll, sizeof(line) - ll, "%s%s", ll ? ", " : "", name);
                    }
                    for (int k = 0; k < 7 && ll + 70 < sizeof(line); k++)
                    {
                        if (panics & (1u << k))
                        {
                            sema_error_name((uint64_t)(PANIC_DIVISION + k), name, sizeof(name));
                            ll += (size_t)snprintf(line + ll, sizeof(line) - ll, "%s%s", ll ? ", " : "", name);
                        }
                    }
                    if (any)
                    {
                        snprintf(line + ll, sizeof(line) - ll, "%san error it holds", ll ? ", " : "");
                    }
                    printf("      errors: %s\n", line);
                }
            }
            uint32_t budget;
            int notes = comptime_fold_notes(id, &budget);
            if (notes & FOLD_NOTE_VALUE)
            {
                printf("      ran while compiling, for a value the program uses (a module-level binding, a type, ...)\n");
            }
            if (notes & FOLD_NOTE_DONE)
            {
                printf("      a call with known arguments was computed while compiling\n");
            }
            if (notes & FOLD_NOTE_BUDGET)
            {
                printf("      a call with known arguments is left to run time: it takes more than %u steps, "
                       "the limit for computing one while compiling\n",
                       budget);
            }
            if (notes & FOLD_NOTE_REFUSED)
            {
                printf("      a call with known arguments is left to run time: it does what only the running "
                       "program can (see its kind)\n");
            }
        }
        if (header)
        {
            putchar('\n');
        }
    }
}

// ---- type.each: a struct made from another's fields (std.md §11, study E2) --------------------
//
// `grid := type.each(point, F: [1024]F)` at module level binds a struct with point's fields, in
// their order, with their names and mutability; the type of each is the rule's body with F
// standing for that field's type. Nothing new is in the compiler's checks: the struct is written
// as text, a unit of its own,
//     grid: struct { [1024]F x, [1024]F y }
// declared like any file, and `grid` names it in the file that wrote the binding. Its type
// names resolve there; F, in field i, is point's field i's type (module_each_type).
typedef struct
{
    uint32_t unit;     // the unit made
    SymId from;        // the struct its fields come from
    NameId param;      // the rule's parameter, `F`
    NodeId *fields;    // the made struct's field declarations, in order
    NodeId *types;     // the type node of the field of `from` each comes from
    uint32_t n;
} EachMade;

static EachMade *each_made;
static uint32_t each_nmade, each_cap;

typedef struct
{
    uint32_t unit;
    NodeId method, binding; // `show(self: grid)`, and `grid := type.each(...)`
} EachMethod;

static EachMethod *each_methods;
static uint32_t each_nmethods, each_methods_cap;

void module_each_method(Unit *u, NodeId method, NodeId binding)
{
    if (each_nmethods == each_methods_cap)
    {
        each_methods_cap = each_methods_cap ? each_methods_cap * 2 : 8;
        each_methods = (EachMethod *)realloc(each_methods, each_methods_cap * sizeof(EachMethod));
    }
    each_methods[each_nmethods++] = (EachMethod){u->id, method, binding};
}
static uint32_t each_scanned; // units below this were looked at for type.each bindings

// The callee of a call is std's type.each: `type.each(...)`, `std.type.each(...)`.
static int std_each_call(Unit *u, NodeId call)
{
    const AstNode *c = NODE(u, call);
    if (c->kind != AST_CALL || NODE(u, c->a)->kind != AST_SELECTOR)
    {
        return 0;
    }
    const AstNode *sel = NODE(u, c->a);
    const Token *name = TOK(u, sel->tok);
    SymId st = sema_std_type();
    if (!st || name->len != 4 || memcmp(TSTART(name), "each", 4) != 0)
    {
        return 0;
    }
    const AstNode *base = NODE(u, sel->a);
    SymId s = base->kind == AST_IDENT ? scope_lookup_name(u->scope, token_name(TOK(u, base->tok)))
              : base->kind == AST_SELECTOR ? module_member(u, base->a, base->tok)
                                           : 0;
    if (s && SYM(s)->kind == SYM_IMPORT)
    {
        s = module_binding_target(s);
    }
    return s == st;
}

static SymId each_expand(Unit *u, NodeId d, uint32_t depth);

// The struct an expression names (`point`, `geo.point`, `p := import("./geo").point`), made
// first when it is itself a type.each binding not made yet; 0 if it names no struct.
static SymId each_struct_of(Unit *u, NodeId e, uint32_t depth)
{
    const AstNode *n = NODE(u, e);
    SymId s = n->kind == AST_IDENT ? scope_lookup_name(u->scope, token_name(TOK(u, n->tok)))
              : n->kind == AST_SELECTOR ? module_member(u, n->a, n->tok)
                                        : 0;
    if (s && SYM(s)->kind == SYM_IMPORT)
    {
        s = module_binding_target(s);
    }
    if (s && SYM(s)->kind != SYM_STRUCT)
    {
        Unit *h = &cx.units[SYM(s)->unit];
        const AstNode *dn = NODE(h, SYM(s)->decl);
        s = dn->kind == AST_DEFINE && std_each_call(h, dn->a) ? each_expand(h, SYM(s)->decl, depth + 1) : 0;
    }
    return s && SYM(s)->kind == SYM_STRUCT ? s : 0;
}

static void text_put(char **buf, size_t *len, size_t *cap, const char *p, size_t n)
{
    if (*len + n + 1 > *cap)
    {
        *cap = (*len + n + 1) * 2;
        *buf = (char *)realloc(*buf, *cap);
    }
    memcpy(*buf + *len, p, n);
    *len += n;
    (*buf)[*len] = 0;
}

// Makes the struct of the binding d (`grid := type.each(point, F: [1024]F)`); its symbol, or 0
// after an error. The binding's name then names the struct, and the binding leaves the file's
// declarations (its node is left as nothing): nothing is computed for it or emitted.
static SymId each_expand(Unit *u, NodeId d, uint32_t depth)
{
    const AstNode *dn = NODE(u, d);
    const Token *name = TOK(u, dn->tok);
    SymId bound = scope_find_token(u->scope, name);
    if (bound && SYM(bound)->kind == SYM_STRUCT && cx.units[SYM(bound)->unit].generated)
    {
        return bound; // made already (another binding's rule named it)
    }
    if (depth > 64)
    {
        diag_at(u, dn->tok, "error", "type.each: '%.*s' is made from itself", (int)name->len, TSTART(name));
        return 0;
    }
    const AstNode *call = NODE(u, dn->a);
    NodeId from = call->b, rule = from ? NEXT(u, from) : 0;
    const AstNode *rn = rule ? NODE(u, rule) : NULL;
    if (!rn || NEXT(u, rule) || rn->kind != AST_FN_LIT || !(rn->flags & AST_F_ONELINE))
    {
        diag_at(u, call->tok, "error",
                "type.each takes a struct and a rule for its fields' types: `type.each(point, F: [1024]F)`");
        return 0;
    }
    int errors = cx.errors;
    SymId st = each_struct_of(u, from, depth);
    if (!st && cx.errors > errors)
    {
        return 0; // (reported where it was made from)
    }
    if (!st)
    {
        const Token *t = TOK(u, NODE(u, from)->tok);
        diag_at(u, NODE(u, from)->tok, "error", "type.each makes a struct from a struct: '%.*s' is not one",
                (int)t->len, TSTART(t));
        return 0;
    }
    if (sema_is_register_block(st))
    {
        diag_at(u, NODE(u, from)->tok, "error",
                "type.each over a register block: its fields are at fixed offsets, a rule cannot keep them");
        return 0;
    }

    // The rule's body as written: from after `F:` to the `,` or `)` that ends the argument.
    uint32_t first = rn->tok + 2, last = first;
    for (uint32_t k = first; k < u->tokens.size; k++)
    {
        const Token *t = TOK(u, k);
        if (t->kind == TOK_COMMA || t->kind == TOK_RPAREN || t->kind == TOK_EOF)
        {
            break;
        }
        if ((t->kind == TOK_LPAREN || t->kind == TOK_LBRACKET || t->kind == TOK_LBRACE) && t->match > k)
        {
            k = t->match;
        }
        last = k;
    }
    const Token *rf = TOK(u, first), *rl = TOK(u, last);
    const char *body = TSTART(rf);
    size_t body_len = (size_t)(TSTART(rl) + rl->len - body);

    Unit *home = &cx.units[SYM(st)->unit];
    char *text = NULL;
    size_t len = 0, cap = 0;
    char line[256];
    int ln = snprintf(line, sizeof(line), "-- made by the compiler: %s, %.*s := type.each(...)\n%.*s: struct {\n",
                      u->path, (int)name->len, TSTART(name), (int)name->len, TSTART(name));
    text_put(&text, &len, &cap, line, (size_t)ln);
    uint32_t nf = 0;
    for (NodeId m = NODE(home, SYM(st)->decl)->a; m; m = NEXT(home, m))
    {
        const AstNode *f = NODE(home, m);
        if (f->kind != AST_FIELD_DECL)
        {
            continue; // methods and constants work on the struct they are written in
        }
        const Token *fname = TOK(home, f->tok);
        text_put(&text, &len, &cap, "    ", 4);
        if (f->flags & AST_F_MUT) // `u32 x` stays mutable: `[1024]F x`
        {
            text_put(&text, &len, &cap, body, body_len);
            text_put(&text, &len, &cap, " ", 1);
            text_put(&text, &len, &cap, TSTART(fname), fname->len);
        }
        else // `x: u32` stays immutable: `x: [1024]F`
        {
            text_put(&text, &len, &cap, TSTART(fname), fname->len);
            text_put(&text, &len, &cap, ": ", 2);
            text_put(&text, &len, &cap, body, body_len);
        }
        text_put(&text, &len, &cap, ",\n", 2);
        nf++;
    }
    text_put(&text, &len, &cap, "}\n", 2);
    char *src = (char *)arena_alloc(len + 1);
    memcpy(src, text, len + 1);
    free(text);

    // A path of its own: the binding's file (as given, never absolute when the file is not) and
    // name. The made unit is in the binding's domain, which can see what the binding can.
    char path[PATH_MAX], canon[PATH_MAX];
    snprintf(path, sizeof(path), "%s (%.*s := type.each)", u->path, (int)name->len, TSTART(name));
    int cn = snprintf(canon, sizeof(canon), "/(compiler)/each/%s.%.*s", u->path, (int)name->len, TSTART(name));
    for (int i = (int)sizeof("/(compiler)/each/") - 1; i < cn && canon[i]; i++)
    {
        canon[i] = canon[i] == '/' ? '|' : canon[i];
    }
    Unit *g = unit_from_source(path, canon, strlen(canon), src, len, 0, 0);
    if (!g || g->broken)
    {
        diag_at(u, dn->tok, "error", "type.each: the struct made from this rule does not parse (the rule's body is a type: `F: [1024]F`)");
        return 0;
    }
    g->generated = 1;
    g->domain = u->domain;
    g->in_std = u->in_std;
    g->bound = u->bound;
    SymId made = scope_find_token(g->scope, name);
    if (!made || SYM(made)->kind != SYM_STRUCT)
    {
        return 0;
    }

    if (each_nmade == each_cap)
    {
        each_cap = each_cap ? each_cap * 2 : 8;
        each_made = (EachMade *)realloc(each_made, each_cap * sizeof(EachMade));
    }
    EachMade *row = &each_made[each_nmade++];
    *row = (EachMade){.unit = g->id, .from = st, .param = token_name(TOK(u, rn->tok)), .n = nf};
    row->fields = (NodeId *)malloc((nf ? nf : 1) * sizeof(NodeId));
    row->types = (NodeId *)malloc((nf ? nf : 1) * sizeof(NodeId));
    uint32_t i = 0;
    for (NodeId m = NODE(g, SYM(made)->decl)->a; m && i < nf; m = NEXT(g, m))
    {
        if (NODE(g, m)->kind == AST_FIELD_DECL)
        {
            row->fields[i++] = m;
        }
    }
    i = 0;
    for (NodeId m = NODE(home, SYM(st)->decl)->a; m && i < nf; m = NEXT(home, m))
    {
        if (NODE(home, m)->kind == AST_FIELD_DECL)
        {
            row->types[i++] = NODE(home, m)->a;
        }
    }

    // `grid` names the struct where the binding was written; the struct's names resolve there.
    if (bound)
    {
        scope_replace(u->scope, bound, made);
    }
    scope_at(SYM(made)->scope_ref)->parent = u->scope;
    g->scope = u->scope;
    NODE(u, d)->kind = AST_NONE; // (siblings are consecutive nodes: it stays, as nothing)
    for (uint32_t k = 0; k < each_nmethods; k++)
    {
        if (each_methods[k].unit == u->id && each_methods[k].binding == d)
        {
            sema_declare_method(u, each_methods[k].method, made);
            each_methods[k].binding = 0; // attached
        }
    }
    return made;
}

// ---- type functions: `vec(T: type): struct { ... }` (the owner, after R47) ---------------------
//
// `vec(u8)` is a struct of its own: its text is the type function's struct, as written, in a
// unit the compiler makes (as type.each's), where T names the type given. The same function and
// types give the same struct, made once.

typedef struct
{
    SymId fn;
    uint32_t unit; // the made unit
    uint32_t home; // the file it is seen as part of
    uint32_t n;
    NameId names[8];
    TypeId types[8];
    SymId made;
} TypeFnMade;

static TypeFnMade *typefn_made;
static uint32_t typefn_nmade, typefn_cap;

static SymId typefn_find(SymId fn, const TypeId *types, uint32_t n)
{
    for (uint32_t r = 0; r < typefn_nmade; r++)
    {
        const TypeFnMade *row = &typefn_made[r];
        if (row->fn == fn && row->n == n && !memcmp(row->types, types, n * sizeof(TypeId)))
        {
            return row->made;
        }
    }
    return 0;
}

// Makes the unit of a struct (or a union) `name`, from its text, with `names` meaning `types` in
// it: home is the file it is seen as part of. 0: the text does not parse.
static SymId typefn_unit(const Unit *home, const char *name, int name_len, SymId fn, const NameId *names,
                         const TypeId *types, uint32_t n, const char *text, size_t len)
{
    char *src = (char *)arena_alloc(len + 1);
    memcpy(src, text, len + 1);
    char path[PATH_MAX], canon[PATH_MAX];
    snprintf(path, sizeof(path), "%s (%.*s, made #%u)", home->path, name_len, name, typefn_nmade);
    int cn = snprintf(canon, sizeof(canon), "/(compiler)/typefn/%s.%.*s.%u", home->path, name_len, name, typefn_nmade);
    for (int i = (int)sizeof("/(compiler)/typefn/") - 1; i < cn && canon[i]; i++)
    {
        canon[i] = canon[i] == '/' ? '|' : canon[i];
    }
    if (typefn_nmade == typefn_cap)
    {
        typefn_cap = typefn_cap ? typefn_cap * 2 : 8;
        typefn_made = (TypeFnMade *)realloc(typefn_made, typefn_cap * sizeof(TypeFnMade));
    }
    uint32_t at = typefn_nmade++;
    typefn_made[at] = (TypeFnMade){.fn = fn, .unit = cx.nunits, .home = home->id, .n = n};
    memcpy(typefn_made[at].names, names, n * sizeof(NameId));
    memcpy(typefn_made[at].types, types, n * sizeof(TypeId));
    uint32_t domain = home->domain;
    uint8_t in_std = home->in_std;
    Unit *g = unit_from_source(path, canon, strlen(canon), src, len, 0, 0);
    cx.std_demand++; // brought in by a body, but no other file: what is cached of that body stays
    cx.units[typefn_made[at].unit].made = at + 1;
    if (!g || g->broken)
    {
        return 0;
    }
    g->generated = 1;
    g->domain = domain;
    g->in_std = in_std;
    g->bound = home->bound;
    SymId made = scope_find(g->scope, name, name_len);
    typefn_made[at].made = made && SYM(made)->kind == SYM_STRUCT ? made : 0;
    return typefn_made[at].made;
}

SymId module_type_fn(Unit *at, uint32_t tok, SymId fn, const TypeId *types, uint32_t n)
{
    SymId found = typefn_find(fn, types, n);
    if (found)
    {
        return found;
    }
    Unit *h = &cx.units[SYM(fn)->unit];
    const AstNode *d = NODE(h, SYM(fn)->decl);
    NameId names[8];
    uint32_t np = 0;
    for (NodeId prm = d->a; prm; prm = NEXT(h, prm))
    {
        const AstNode *pn = NODE(h, prm);
        const Token *pt = pn->a ? TOK(h, NODE(h, pn->a)->tok) : NULL;
        if (np == 8 || !pt || pt->len != 4 || memcmp(TSTART(pt), "type", 4) != 0)
        {
            diag_at(h, pn->tok, "error", "a type function's parameters are types, `T: type` (up to 8)");
            return 0;
        }
        names[np++] = token_name(TOK(h, pn->tok));
    }
    const Token *name = TOK(h, d->tok);
    if (np != n)
    {
        diag_at(at, tok, "error", "'%.*s' takes %u type%s, and %u %s given", (int)name->len, TSTART(name), np,
                np == 1 ? "" : "s", n, n == 1 ? "is" : "are");
        return 0;
    }
    uint32_t open = NODE(h, d->b)->tok + 1; // the struct's `{`, and its `}`
    const Token *ot = TOK(h, open), *ct = TOK(h, ot->match);
    char *text = NULL;
    size_t len = 0, cap = 0;
    char line[256];
    int ln = snprintf(line, sizeof(line), "-- made by the compiler: %.*s(...), from %s\n%.*s: struct ",
                      (int)name->len, TSTART(name), h->path, (int)name->len, TSTART(name));
    text_put(&text, &len, &cap, line, (size_t)ln);
    text_put(&text, &len, &cap, TSTART(ot), (size_t)(TSTART(ct) + 1 - TSTART(ot)));
    text_put(&text, &len, &cap, "\n", 1);
    SymId made = typefn_unit(h, TSTART(name), name->len, fn, names, types, n, text, len);
    free(text);
    if (!made)
    {
        diag_at(at, tok, "error", "the struct '%.*s' gives does not parse", (int)name->len, TSTART(name));
    }
    return made;
}

// `: A, B, nil` in a result: the union of these types, with no name (U2). The same types in the
// same order are the same union wherever they are written, so it is made once, in a unit of its
// own, as a type function's struct. names: how the first place to write it names each side.
SymId module_union(const Unit *at, const NameId *names, const TypeId *types, uint32_t n)
{
    SymId made = typefn_find(0, types, n);
    if (made)
    {
        return made;
    }
    char *text = NULL;
    size_t len = 0, cap = 0;
    static const char head[] = "-- made by the compiler: a result's union\nresult: ";
    text_put(&text, &len, &cap, head, sizeof(head) - 1);
    for (uint32_t i = 0; i < n; i++)
    {
        const Name *side = name_at(names[i]);
        text_put(&text, &len, &cap, ", ", i ? 2 : 0);
        text_put(&text, &len, &cap, side->start, side->len);
    }
    text_put(&text, &len, &cap, "\n", 1);
    static const char union_name[] = "result";
    made = typefn_unit(at, union_name, sizeof(union_name) - 1, 0, names, types, n, text, len);
    free(text);
    return made;
}

int module_union_unnamed(SymId st)
{
    return cx.units[SYM(st)->unit].generated && !module_type_fn_home(&cx.units[SYM(st)->unit]);
}

// In a unit a type function made: the type its parameter `name` was given. 0 if none.
int module_type_fn_param(const Unit *u, NameId name, TypeId *out)
{
    for (uint32_t r = 0; r < typefn_nmade; r++)
    {
        const TypeFnMade *row = &typefn_made[r];
        if (row->unit != u->id)
        {
            continue;
        }
        for (uint32_t i = 0; i < row->n; i++)
        {
            if (row->names[i] == name)
            {
                *out = row->types[i];
                return 1;
            }
        }
        return 0;
    }
    return 0;
}

// The file that declares the type function a made unit's struct comes from (its names are seen
// from the struct: `point at` in `holder(T: type): struct { T v, point at }`), or NULL.
Unit *module_type_fn_home(const Unit *u)
{
    for (uint32_t r = 0; u->generated && r < typefn_nmade; r++)
    {
        if (typefn_made[r].unit == u->id && typefn_made[r].fn) // (a result's union: no names but its sides')
        {
            return &cx.units[SYM(typefn_made[r].fn)->unit];
        }
    }
    return NULL;
}

// The struct s, if a type function made it: the function, and the types given (n of them).
SymId module_type_fn_of(SymId s, const TypeId **types, uint32_t *n)
{
    for (uint32_t r = 0; r < typefn_nmade; r++)
    {
        if (typefn_made[r].made == s && s)
        {
            *types = typefn_made[r].types;
            *n = typefn_made[r].n;
            return typefn_made[r].fn;
        }
    }
    return 0;
}

int module_made_from(const Unit *u, MadeFrom *out)
{
    if (!u->made)
    {
        return 0;
    }
    const TypeFnMade *row = &typefn_made[u->made - 1];
    *out = (MadeFrom){row->fn, row->home, row->n, row->types, row->names};
    return 1;
}

uint32_t module_files(void)
{
    return cx.nunits - typefn_nmade;
}

int module_each_type(const Unit *u, NodeId tn, NameId name, TypeId *out)
{
    for (uint32_t r = 0; r < each_nmade; r++)
    {
        const EachMade *row = &each_made[r];
        if (row->unit != u->id)
        {
            continue;
        }
        if (name != row->param)
        {
            return 0;
        }
        uint32_t i = 0; // the field whose type tn is in
        for (; i < row->n; i++)
        {
            NodeId t = NODE(u, row->fields[i])->a;
            while (t && t != tn && (NODE(u, t)->kind == AST_TYPE_PTR || NODE(u, t)->kind == AST_TYPE_SLICE ||
                                    NODE(u, t)->kind == AST_TYPE_ARRAY))
            {
                t = NODE(u, t)->a;
            }
            if (t == tn)
            {
                break;
            }
        }
        if (i == row->n)
        {
            return 0;
        }
        Unit *home = &cx.units[SYM(row->from)->unit];
        *out = sema_type_of(home, row->types[i], row->from);
        return 1;
    }
    return 0;
}

// ---- embed: a file's bytes, read while compiling (study E1) ------------------------------------
//
// `config := embed("data/config.json")` at module level binds a string, the file's bytes. The
// compiler reads only files under a folder (or a file) the build.modal declares,
// `data := build.read("data")`, both paths from the build.modal's folder, never absolute and
// never through `..`; nothing of the environment or the clock. The binding becomes
// `config := "..."` in its own file, before any body is checked, and the file's bytes are part of
// that file's cache key: an edit to a file it did not read changes nothing.
static uint32_t build_at;
int module_std_build_fn(SymId fn, const char *name);

// The function a call's callee names when it is one of std's build.modal, by name; 0 otherwise.
static int std_build_call(Unit *u, NodeId call, const char *name)
{
    const AstNode *c = NODE(u, call);
    if (c->kind != AST_CALL)
    {
        return 0;
    }
    const AstNode *callee = NODE(u, c->a);
    SymId s = callee->kind == AST_IDENT ? scope_lookup_name(u->scope, token_name(TOK(u, callee->tok)))
              : callee->kind == AST_SELECTOR ? module_member(u, callee->a, callee->tok)
                                             : 0;
    if (s && SYM(s)->kind == SYM_IMPORT)
    {
        s = module_binding_target(s);
    }
    return module_std_build_fn(s, name);
}

// A path written in a string literal, between its quotes (no escapes in a path).
static int literal_path(Unit *u, NodeId e, char *out, size_t cap)
{
    const AstNode *n = NODE(u, e);
    if (n->kind != AST_STRING_LIT)
    {
        return 0;
    }
    const Token *t = TOK(u, n->tok);
    if (t->len < 3 || t->len - 2 >= cap || memchr(TSTART(t), '\\', t->len))
    {
        return 0;
    }
    memcpy(out, TSTART(t) + 1, t->len - 2);
    out[t->len - 2] = 0;
    return 1;
}

// Relative and without `..` (nor `.` segments): a path inside the project.
static int inside_path(const char *p)
{
    if (!*p || *p == '/')
    {
        return 0;
    }
    for (const char *seg = p; *seg;)
    {
        const char *end = strchr(seg, '/');
        size_t n = end ? (size_t)(end - seg) : strlen(seg);
        if (n == 0 || (n == 1 && seg[0] == '.') || (n == 2 && seg[0] == '.' && seg[1] == '.'))
        {
            return 0;
        }
        seg += n + (end ? 1 : 0);
    }
    return 1;
}

// The folder build.modal is in, with a '/' (or "" for the working folder).
static void build_dir(char *out, size_t cap)
{
    const Unit *b = build_at ? &cx.units[build_at - 1] : NULL;
    const char *slash = b ? strrchr(b->path, '/') : NULL;
    snprintf(out, cap, "%.*s", slash ? (int)(slash - b->path + 1) : 0, slash ? b->path : "");
}

// Does the build.modal let the compiler read path? (`x := build.read("data")`: path is data, or
// under it)
static int build_reads(const char *path)
{
    if (!build_at || cx.units[build_at - 1].broken)
    {
        return 0;
    }
    Unit *b = &cx.units[build_at - 1];
    for (NodeId d = NODE(b, b->root)->a; d; d = NEXT(b, d))
    {
        const AstNode *dn = NODE(b, d);
        char grant[PATH_MAX];
        if (dn->kind != AST_DEFINE || !std_build_call(b, dn->a, "read") || !NODE(b, dn->a)->b ||
            !literal_path(b, NODE(b, dn->a)->b, grant, sizeof(grant)) || !inside_path(grant))
        {
            continue;
        }
        size_t n = strlen(grant);
        if (strncmp(path, grant, n) == 0 && (path[n] == 0 || path[n] == '/'))
        {
            return 1;
        }
    }
    return 0;
}

#define EMBED_MAX ((size_t)8 << 20) // bytes: a literal of the made unit is one token (16 MB at most)

// Is fn std's build.modal function of that name (`embed`)?
int module_std_build_fn(SymId fn, const char *name)
{
    if (!fn || SYM(fn)->kind != SYM_METHOD || SYM(fn)->owner)
    {
        return 0;
    }
    const Unit *home = &cx.units[SYM(fn)->unit];
    size_t len = strlen(home->canon);
    int nl;
    const char *sn = symbol_name(fn, &nl);
    return len >= 16 && strcmp(home->canon + len - 16, "/std/build.modal") == 0 && (size_t)nl == strlen(name) &&
           memcmp(sn, name, (size_t)nl) == 0;
}

// Makes the string of the binding d (`config := embed("data/config.json")`).
static void embed_expand(Unit *u, NodeId d)
{
    const AstNode *dn = NODE(u, d);
    const AstNode *call = NODE(u, dn->a);
    char rel[PATH_MAX];
    if (!call->b || NEXT(u, call->b) || !literal_path(u, call->b, rel, sizeof(rel)))
    {
        diag_at(u, call->tok, "error", "embed takes the path of one file, as a string literal: `embed(\"data/config.json\")`");
        return;
    }
    if (!inside_path(rel))
    {
        diag_at(u, NODE(u, call->b)->tok, "error",
                "embed reads a file of the project: a path from the build.modal's folder, not absolute, "
                "without `.` or `..`");
        return;
    }
    if (!build_reads(rel))
    {
        const char *slash = strchr(rel, '/');
        diag_at(u, NODE(u, call->b)->tok, "error",
                "the build does not read '%s': declare its folder or the file in build.modal, "
                "`data := build.read(\"%.*s\")`",
                rel, slash ? (int)(slash - rel) : (int)strlen(rel), rel);
        return;
    }
    char dir[PATH_MAX], full[PATH_MAX * 2];
    build_dir(dir, sizeof(dir));
    snprintf(full, sizeof(full), "%s%s", dir, rel);
    FILE *f = fopen(full, "rb");
    if (!f)
    {
        diag_at(u, NODE(u, call->b)->tok, "error", "embed: cannot read '%s'", rel);
        return;
    }
    char *bytes = (char *)malloc(EMBED_MAX + 1);
    size_t n = fread(bytes, 1, EMBED_MAX + 1, f);
    fclose(f);
    cache_read_seen(full, bytes, n);
    if (n > EMBED_MAX)
    {
        free(bytes);
        diag_at(u, NODE(u, call->b)->tok, "error", "embed: '%s' has more than %zu bytes", rel, EMBED_MAX);
        return;
    }

    // The literal, quotes and all, in the arena with every source: the path's token is pointed
    // at it, and the binding's value is that literal. `config := "..."` is then an ordinary
    // module-level string of this file.
    char *text = NULL;
    size_t len = 0, cap = 0;
    text_put(&text, &len, &cap, "\"", 1);
    for (size_t i = 0; i < n; i++)
    {
        char ch = bytes[i];
        const char *esc = ch == '\\' ? "\\\\" : ch == '"' ? "\\\"" : ch == '\n' ? "\\n" : ch == '\r' ? "\\r"
                          : ch == '\t' ? "\\t" : ch == '\0' ? "\\0" : NULL;
        if (esc)
        {
            text_put(&text, &len, &cap, esc, 2);
        }
        else
        {
            text_put(&text, &len, &cap, &ch, 1);
        }
    }
    text_put(&text, &len, &cap, "\"", 1);
    u->inputs_hash = hash_bytes(bytes, n, hash_bytes(rel, strlen(rel), u->inputs_hash ^ 0x9e3779b97f4a7c15ull));
    free(bytes);
    char *lit = (char *)arena_alloc(len + 1);
    memcpy(lit, text, len + 1);
    free(text);
    Token *t = &u->tokens.data[NODE(u, call->b)->tok];
    t->off = (uint32_t)(lit - token_base);
    t->len = (uint32_t)len;
    NODE(u, d)->a = call->b;
}

// Makes the structs of the type.each bindings, and the strings of the embed bindings, of the units
// loaded since the last time.
static void each_expand_new(void)
{
    while (each_scanned < cx.nunits)
    {
        Unit *u = &cx.units[each_scanned++];
        if (u->broken || u->generated || !u->root)
        {
            continue;
        }
        for (NodeId d = NODE(u, u->root)->a; d; d = NEXT(u, d))
        {
            if (NODE(u, d)->kind == AST_DEFINE && std_each_call(u, NODE(u, d)->a))
            {
                each_expand(u, d, 0);
            }
            else if (NODE(u, d)->kind == AST_DEFINE && !u->is_build && std_build_call(u, NODE(u, d)->a, "embed"))
            {
                embed_expand(u, d);
            }
        }
    }
    for (uint32_t k = 0; k < each_nmethods; k++) // a self whose binding was not std's type.each
    {
        if (each_methods[k].binding)
        {
            sema_method_self_error(&cx.units[each_methods[k].unit], each_methods[k].method);
            each_methods[k].binding = 0;
        }
    }
}

// ---- linking ---------------------------------------------------------------------------------

// Brings every unit loaded so far up to date: its domain's mod.modal is loaded, its imports
// are resolved (which may load more units, handled by the same loop), and if it is a
// manifest its configuration and bindings are read. Called again whenever a function body
// turns out to contain an import.
static void link_new_units(void)
{
    if (!std_nwant)
    {
        std_face_reset();
    }
again:
    while (cx.linked < cx.nunits)
    {
        Unit *u = &cx.units[cx.linked++];
        uint64_t t = clock_ns();
        uint64_t loading =
            cx.phase_ns[PHASE_SCAN] + cx.phase_ns[PHASE_PARSE] + cx.phase_ns[PHASE_DECLARE];

        // A domain's mod.modal is looked for once, not once per file of the domain.
        if (!u->is_manifest && !cx.domain_manifest[u->domain])
        {
            cx.domain_manifest[u->domain] = 1;
            char manifest[PATH_MAX];
            const char *slash = strrchr(u->path, '/');
            int n = snprintf(manifest, sizeof(manifest), "%.*s/mod.modal",
                             slash ? (int)(slash - u->path) : 1, slash ? u->path : ".");
            if (n > 0 && (size_t)n < sizeof(manifest))
            {
                std_face_note(unit_load(manifest)); // std/array.modal, loaded for a method: std's
            }
        }
        if (u->id + 1 != std_face) // std's mod.modal: its bindings as they are wanted, below
        {
            discover_imports(u, 1, (NodeId)u->nodes.size);
        }
        u->module_imports = u->nimports;
        if (u->is_manifest && !u->broken)
        {
            read_manifest(u);
        }

        // loading an imported file is accounted to its own scan/parse/declare
        cx.phase_ns[PHASE_LINK] += clock_ns() - t -
                                   (cx.phase_ns[PHASE_SCAN] + cx.phase_ns[PHASE_PARSE] +
                                    cx.phase_ns[PHASE_DECLARE] - loading);
    }
    if (std_face_link())
    {
        goto again;
    }    if (each_scanned < cx.nunits)
    {
        each_expand_new(); // the units it makes have no imports: nothing more to link
        cx.linked = cx.nunits;
    }
}

// What a binding names (`point := import("./geo").point`), through re-exports; 0 if it names
// no declaration.
SymId module_binding_target(SymId binding)
{
    for (int depth = 0; binding && SYM(binding)->kind == SYM_IMPORT && depth < FOLLOW_MAX; depth++)
    {
        Unit *owner = &cx.units[SYM(binding)->unit];
        const AstNode *decl = NODE(owner, SYM(binding)->decl);
        if (decl->kind != AST_DEFINE || NODE(owner, decl->a)->kind != AST_SELECTOR)
        {
            return 0;
        }
        const AstNode *sel = NODE(owner, decl->a);
        binding = module_member(owner, sel->a, sel->tok);
    }
    return binding && SYM(binding)->kind != SYM_IMPORT ? binding : 0;
}

// The function a binding names (`assert := import("std").assert`), through re-exports; 0 if it
// names no function.
SymId module_binding_function(SymId binding)
{
    SymId t = module_binding_target(binding);
    return t && SYM(t)->kind == SYM_METHOD ? t : 0;
}

// std's file `name` (`array`: std/array.modal), loaded and linked if no import brought it yet: the
// methods of an array are its functions (study, I1). NULL without a std folder.
Unit *module_std_file(const char *name)
{
    char path[PATH_MAX];
    int n = opt.std_dir ? snprintf(path, sizeof(path), "%s/%s.modal", opt.std_dir, name) : -1;
    if (n <= 0 || (size_t)n >= sizeof(path))
    {
        return NULL;
    }
    uint32_t before = cx.nunits;
    Unit *u = unit_load(path);
    link_new_units();
    cx.std_demand += cx.nunits - before; // with the files it imports
    if (u)
    {
        cache_note_std(u);
    }
    return u;
}

// What `base.name` names when `base` leads to a module (an import binding, or a path through
// them): its declaration there, or 0. Visibility is checked separately (module_check_paths).
SymId module_member(Unit *u, NodeId base, uint32_t name_tok)
{
    Target t = chain_eval(u, base, CHAIN_SILENT, 0);
    if (!t.known || !t.scope)
    {
        return 0;
    }
    return scope_find_token(t.scope, TOK(u, name_tok));
}

// A body just parsed: one walk finds its imports and whether it has a path to check at all (an
// import, a selector, a val); most bodies have neither, and the two walks of module_check_paths
// are not made for them.
void module_body_nodes(Unit *u, NodeId from)
{
    NodeId to = (NodeId)u->nodes.size;
    uint32_t found = 0;
    int paths = 0;
    for (NodeId id = from; id < to; id++)
    {
        uint8_t kind = NODE(u, id)->kind;
        if (kind == AST_IMPORT)
        {
            Unit *target = compiler_namespace(u, id) ? NULL : import_target(u, id);
            NODE(u, id)->a = target ? target->id + 1 : 0;
            found++;
        }
        paths |= kind == AST_IMPORT || kind == AST_VAL_DECL || is_chain_segment(kind);
    }
    u->nimports += found;
    if (found)
    {
        link_new_units(); // an import inside a body: its file must be linked before use
    }
    if (paths)
    {
        module_check_paths(u, from, (NodeId)u->nodes.size);
    }
}

// Files in checking order: the ones a file imports before it (a depth-first walk over the imports
// of its declarations; a cycle keeps the order files were loaded in).
// Iterative (a chain of imports as long as the build has files is no recursion): `stack` holds
// the units being walked, `at` the declaration each is at; both have room for n.
static NodeId first_decl(uint32_t i)
{
    const Unit *u = &cx.units[i];
    return !u->broken && u->root ? NODE(u, u->root)->a : 0;
}

static void unit_order(uint32_t root, uint32_t n, uint8_t *state, uint32_t *order, uint32_t *norder,
                       uint32_t *stack, NodeId *at)
{
    if (state[root])
    {
        return;
    }
    state[root] = 1;
    uint32_t sp = 0;
    stack[sp] = root;
    at[sp++] = first_decl(root);
    while (sp)
    {
        uint32_t i = stack[sp - 1];
        NodeId d = at[sp - 1];
        if (!d)
        {
            order[(*norder)++] = i;
            sp--;
            continue;
        }
        const Unit *u = &cx.units[i];
        at[sp - 1] = NEXT(u, d);
        const AstNode *dn = NODE(u, d);
        NodeId imp = dn->kind == AST_DEFINE ? ast_import_root(u, dn->a) : 0;
        uint32_t to = imp && NODE(u, imp)->a ? NODE(u, imp)->a - 1 : UINT32_MAX;
        if (to < n && to != i && !state[to])
        {
            state[to] = 1;
            stack[sp] = to;
            at[sp++] = first_decl(to);
        }
    }
}

// ---- build.modal: the build's configuration, in Modal (study C2) ---------------------------
//
// A build.modal beside the entry file is Modal code: it is checked with the program and its
// module-level values are computed while compiling, as any file's; nothing of it is generated
// (nothing the program runs imports it). The compiler reads what it computed: each value of
// std's `build.limit` is the limit of a domain (study C2, C3). A call from outside the domain into
// one of its functions whose effect card has an effect the limit does not allow is an error, at
// the limit: the build that declared it is the one it breaks. Without a limit, --audit says what
// each domain brings in.
// build_at: 1 + the unit of build.modal; 0: none (declared with embed, which reads it)
typedef struct
{
    uint32_t domain;
    int allowed; // EFFECT_ bits
} Limit;
static Limit *limits;
static uint32_t nlimits, limits_cap;
static int build_limited; // build.modal may declare a limit

static void build_load(void)
{
    build_at = 0;
    build_limited = 0;
    nlimits = 0;
    if (!cx.nunits)
    {
        return;
    }
    const Unit *entry = &cx.units[0];
    const char *base = base_name(entry->path);
    if (strcmp(base, "build.modal") == 0)
    {
        return; // compiled on its own: an ordinary file
    }
    char path[PATH_MAX];
    int n = base > entry->path ? snprintf(path, sizeof(path), "%.*s/build.modal", (int)(base - entry->path - 1),
                                          entry->path)
                               : snprintf(path, sizeof(path), "build.modal");
    if (n <= 0 || (size_t)n >= sizeof(path))
    {
        return;
    }
    Unit *b = unit_load(path);
    if (!b)
    {
        return;
    }
    b->is_build = 1;
    b->bound = 1;
    build_at = b->id + 1;
    // A limit needs the card of every function its domain has: a file the cache skips puts its own
    // back (CACHE-02). A function of build.modal might make a limit, so its body counts as one.
    for (size_t k = 0; k < b->tokens.size; k++)
    {
        const Token *t = &b->tokens.data[k];
        if (t->kind == TOK_BODY || (t->kind == TOK_IDENTIFIER && t->len == 6 && memcmp(TSTART(t), "domain", 6) == 0))
        {
            build_limited = 1;
            cache_need_cards();
            break;
        }
    }
}

// The build's settings (config_keys marked build), read from what build.modal computed: one
// binding each, named as the setting, whose value is a whole number (`stack := 64 * 1024`).
#define NCONFIG (sizeof(config_keys) / sizeof(config_keys[0]))
static uint64_t build_value[NCONFIG];
static uint8_t build_has[NCONFIG];

uint64_t build_config_int(const char *key, uint64_t fallback)
{
    for (size_t i = 0; i < NCONFIG; i++)
    {
        if (config_keys[i].build && strcmp(config_keys[i].name, key) == 0)
        {
            return build_has[i] ? build_value[i] : fallback;
        }
    }
    return fallback;
}

uint64_t build_fork_message(void)
{
    return build_config_int("fork_message", FORK_TEXT);
}

// `fork_message := "all"`, or a number of bytes the frame can hold.
static int fork_message_all(const Unit *b, NodeId init)
{
    const Token *t = init && NODE(b, init)->kind == AST_STRING_LIT ? TOK(b, NODE(b, init)->tok) : NULL;
    return t && t->len == 5 && memcmp(TSTART(t), "\"all\"", 5) == 0;
}

static int is_build_limit(SymId st);
static int is_build_input(SymId st);

// Every value build.modal binds is a setting of the build or a limit; anything else is a typo or
// a helper value, and is said so (a helper is written as a function).
static void build_settings(void)
{
    memset(build_has, 0, sizeof(build_has));
    if (!build_at)
    {
        return;
    }
    Unit *b = &cx.units[build_at - 1];
    if (b->broken)
    {
        return;
    }
    for (SymId id = 1; id < cx.syms.size; id++)
    {
        const Symbol *s = SYM(id);
        if (s->unit != b->id || s->owner || (s->kind != SYM_FIELD && s->kind != SYM_CONST))
        {
            continue;
        }
        TypeId t = sema_value_type(b, id);
        if (type_kind(t) == T_STRUCT && (is_build_limit(type_ref(t)) || is_build_input(type_ref(t))))
        {
            continue;
        }
        int len;
        const char *name = symbol_name(id, &len);
        uint32_t tok = NODE(b, s->decl)->tok;
        size_t k = 0;
        while (k < NCONFIG && !(config_keys[k].build && strlen(config_keys[k].name) == (size_t)len &&
                                memcmp(config_keys[k].name, name, (size_t)len) == 0))
        {
            k++;
        }
        if (k == NCONFIG)
        {
            diag_at(b, tok, "error",
                    "'%.*s' is neither a setting of the build (max_code, max_ram, stack, output_buffer, "
                    "fork_message, comptime_steps, comptime_depth, flash_origin, flash_size, ram_origin, ram_size), a "
                    "limit (build.domain(...)) nor a folder read (build.read(...)); a value used to compute them is written as a function",
                    len, name);
            continue;
        }
        uint64_t v;
        // A computed value is the VM's; an unsized one (`stack := 64 * 1024`) or a literal, the
        // checker's exact value.
        const AstNode *dn = NODE(b, s->decl);
        NodeId init = dn->kind == AST_DEFINE ? dn->a : dn->kind == AST_FIELD_DECL ? dn->b : 0;
        int message = strcmp(config_keys[k].name, "fork_message") == 0;
        if (message && fork_message_all(b, init))
        {
            if (target_get()->os == TOS_NONE)
            {
                diag_at(b, tok, "error", "fork_message := \"all\" takes memory from the system when a branch fails, "
                        "and the target is %s: say how many bytes to keep (0: none)", target_get()->name);
            }
            build_value[k] = FORK_MESSAGE_ALL;
            build_has[k] = 1;
            continue;
        }
        if (!(type_is_int(t) || type_kind(t) == T_INT_LIT))
        {
            diag_at(b, tok, "error", message ? "'%.*s' is a whole number of bytes, or \"all\""
                                             : "'%.*s' is a whole number of bytes", len, name);
            continue;
        }
        int negative = 0;
        int known = sema_comptime_value(id, &v) || (init && sema_exact_value(b, init, &v, &negative));
        if (negative)
        {
            diag_at(b, tok, "error", "'%.*s' is a whole number of bytes, not negative", len, name);
        }
        else if (known && message && v > FORK_TEXT_MAX)
        {
            diag_at(b, tok, "error", "fork_message is at most %u bytes, kept in the function's frame: \"all\" has no "
                    "end", FORK_TEXT_MAX);
        }
        else if (known)
        {
            build_value[k] = v;
            build_has[k] = 1;
        }
    }
}

int module_domain_limit(uint32_t domain)
{
    for (uint32_t i = 0; i < nlimits; i++)
    {
        if (limits[i].domain == domain)
        {
            return limits[i].allowed;
        }
    }
    return -1;
}

// Is st a struct of std's build.modal? The compiler reads its values: its fields keep their bytes
// even when no Modal code reads them.
int module_build_struct(SymId st)
{
    const Unit *home = &cx.units[SYM(st)->unit];
    size_t len = strlen(home->canon);
    return SYM(st)->kind == SYM_STRUCT && len >= 16 && strcmp(home->canon + len - 16, "/std/build.modal") == 0;
}

// Is st std's build.limit?
static int is_build_limit(SymId st)
{
    int nl;
    const char *name = symbol_name(st, &nl);
    return module_build_struct(st) && nl == 5 && memcmp(name, "limit", 5) == 0;
}

// Is st std's build.input (`build.read("data")`)?
static int is_build_input(SymId st)
{
    int nl;
    const char *name = symbol_name(st, &nl);
    return module_build_struct(st) && nl == 5 && memcmp(name, "input", 5) == 0;
}

static void build_limits(void)
{
    if (!build_at || cx.units[build_at - 1].errors)
    {
        return;
    }
    Unit *b = &cx.units[build_at - 1];
    static const char *const fields[] = {"prints", "device", "global", "fails", "stops", "allocates", "system"};
    static const int bits[] = {EFFECT_PRINTS, EFFECT_DEVICE, EFFECT_GLOBAL, EFFECT_ERROR, EFFECT_STOPS,
                               EFFECT_ALLOCATES, EFFECT_SYSTEM};
    static const char *const card[] = {"prints", "device", "global", "error", "stops", "allocates", "system"};
    for (SymId id = 1; id < cx.syms.size; id++)
    {
        const Symbol *s = SYM(id);
        if (s->unit != b->id || s->owner || (s->kind != SYM_FIELD && s->kind != SYM_CONST))
        {
            continue;
        }
        TypeId t = sema_value_type(b, id);
        if (type_kind(t) != T_STRUCT || !is_build_limit(type_ref(t)))
        {
            continue;
        }
        const ComptimeAggregate *agg = sema_comptime_aggregate(id);
        if (!agg)
        {
            continue; // it could not be computed: that was reported
        }
        // Its fields, by name, at their offsets in the computed bytes.
        SymId st = type_ref(t);
        const uint8_t *dname = NULL;
        uint32_t dlen = 0;
        int allowed = 0;
        for (SymId f = 1; f < cx.syms.size; f++)
        {
            if (SYM(f)->owner != st || SYM(f)->kind != SYM_FIELD)
            {
                continue;
            }
            int fl;
            const char *fname = symbol_name(f, &fl);
            uint32_t off = field_offset_of(f);
            if (off / 8 >= agg->n)
            {
                continue;
            }
            if (fl == 6 && memcmp(fname, "domain", 6) == 0)
            {
                dname = agg->str[off / 8];
                dlen = agg->len[off / 8];
                continue;
            }
            for (int k = 0; k < 7; k++)
            {
                if ((size_t)fl == strlen(fields[k]) && memcmp(fname, fields[k], (size_t)fl) == 0 &&
                    ((agg->slots[off / 8] >> (8 * (off % 8))) & 0xff))
                {
                    allowed |= bits[k];
                }
            }
        }
        uint32_t tok = NODE(b, s->decl)->tok;
        uint32_t domain = UINT32_MAX;
        for (uint32_t d = 0; dname && d < cx.ndomains; d++)
        {
            const char *dn = domain_name(d);
            if (dn && strlen(dn) == dlen && memcmp(dn, dname, dlen) == 0)
            {
                domain = d;
                break;
            }
        }
        if (domain == UINT32_MAX)
        {
            diag_at(b, tok, "error", "no domain named '%.*s' is part of this build: the limit would hold nothing",
                    (int)dlen, dname ? (const char *)dname : "");
            continue;
        }
        if (nlimits == limits_cap)
        {
            limits_cap = limits_cap ? limits_cap * 2 : 8;
            limits = (Limit *)realloc(limits, limits_cap * sizeof(Limit));
        }
        limits[nlimits++] = (Limit){domain, allowed};
        // Each function of the domain called from outside it, once: its card against the limit.
        SymId seen[64];
        uint32_t nseen = 0, reported = 0;
        size_t at = 0;
        SymId caller, callee;
        while (sema_call_into(domain, &at, &caller, &callee))
        {
            if (cx.units[SYM(caller)->unit].is_build)
            {
                continue;
            }
            int fx = sema_effects(callee);
            int beyond = fx < 0 ? 0 : fx & ~allowed;
            int known = 0;
            for (uint32_t k = 0; k < nseen && !known; k++)
            {
                known = seen[k] == callee;
            }
            if (!beyond || known)
            {
                continue;
            }
            if (nseen < 64)
            {
                seen[nseen++] = callee;
            }
            if (++reported > 8)
            {
                continue; // (the first few say enough)
            }
            for (int k = 0; k < 7; k++)
            {
                if (!(beyond & bits[k]))
                {
                    continue;
                }
                char why[400];
                sema_effect_reason(callee, bits[k], why, sizeof(why));
                int cl, gl;
                const char *cn = symbol_name(caller, &cl);
                const char *gn = symbol_name(callee, &gl);
                diag_at(b, tok, "error",
                        "the limit of '%s' does not allow %s: '%.*s', called by '%.*s' (%s), has it (%s)",
                        domain_name(domain), card[k], gl, gn, cl, cn, base_name(cx.units[SYM(caller)->unit].path),
                        why);
                break; // one effect a function: the first the limit refuses
            }
        }
        if (reported > 8)
        {
            diag_at(b, tok, "error", "... and %u more functions of '%s' the limit refuses", reported - 8,
                    domain_name(domain));
        }
    }
}

// A skipped file's turn: what its bodies printed while compiling, and their cards when a limit will
// ask. 0: the cards are not of this program, so the hit is undone and the file is checked.
static int cached_turn(Unit *u)
{
    if (build_limited && !cache_cards_replay(u))
    {
        cache_unhit(u);
        return 0;
    }
    cache_replay(u, CACHE_BODIES);
    return 1;
}

static void link_modules(void)
{
    sema_kinds_reset();
    comptime_reset();
    build_load();
    link_new_units();

    // Every file's declarations first (load order), the entry's module values and the backend's
    // start, then the bodies: a file a file imports before it, so a function of another file is
    // checked (what it can raise is known, it is lowered: inlined if small) before its callers
    // (context.md §63). Files a body brings in while checked go after, as they come.
    uint32_t first = cx.nunits;
    uint8_t *skip = (uint8_t *)calloc(first + 1, 1);
    uint32_t *order = (uint32_t *)malloc((first + 1) * sizeof(uint32_t));
    uint32_t *walk = (uint32_t *)malloc((first + 1) * sizeof(uint32_t)); // unit_order's stack
    NodeId *walk_at = (NodeId *)malloc((first + 1) * sizeof(NodeId));
    uint8_t *state = (uint8_t *)calloc(first + 1, 1);
    uint32_t *decl_names = (uint32_t *)calloc(first + 1, sizeof(uint32_t)); // what its declarations
    uint32_t *decl_calls = (uint32_t *)calloc(first + 1, sizeof(uint32_t)); // resolved (the cache's count)
    for (uint32_t i = 0; i < first; i++)
    {
        Unit *u = &cx.units[i];
        if (u->broken)
        {
            sema_syntax_only(u); // still report the syntax errors inside its bodies
            skip[i] = 1;
            continue;
        }
        uint64_t t = clock_ns();
        module_check_paths(u, 1, (NodeId)u->nodes.size);
        t = phase_end(PHASE_LINK, t);
        if (cache_lookup(u))
        {
            phase_end(PHASE_CHECK, t);
            skip[i] = 1; // unchanged, and so were the declarations it can see: checked before
            continue;
        }
        uint32_t n0 = cx.names_resolved, c0 = cx.calls_resolved;
        cache_note_begin(u, CACHE_DECLS); // what checking sees from here is this file's doing
        sema_check_decls(u);
        decl_names[i] = cx.names_resolved - n0;
        decl_calls[i] = cx.calls_resolved - c0;
        phase_end(PHASE_CHECK, t);
    }
    if (build_at && build_at - 1 < first && !skip[build_at - 1])
    {
        // build.modal before every other file: its values (its settings bound the evaluation of
        // everyone else's) and its bodies, which are few.
        Unit *b = &cx.units[build_at - 1];
        uint64_t t = clock_ns();
        cache_note_begin(b, CACHE_BODIES);
        sema_check_bodies(b);
        skip[build_at - 1] = 1;
        phase_end(PHASE_CHECK, t);
    }
    build_settings();
    if (first && cx.units[0].cached)
    {
        cache_replay(&cx.units[0], CACHE_ENTRY);
    }
    if (first && !skip[0])
    {
        Unit *entry = &cx.units[0];
        entry->valued = 1;
        cache_note_begin(entry, CACHE_ENTRY);
        if (!entry->errors)
        {
            comptime_unit(entry); // C writes its module values at the start
        }
        codegen_begin(entry);
    }
    // Files of std check only the bodies main can reach (check.c), found from the text before any
    // body is checked. Finding it costs ~10 us a process: worth it past a few KB of std's text
    // (type.modal and debug.modal alone, which most programs load, have little main does not reach).
    size_t std_text = 0;
    for (uint32_t i = 0; i < first; i++)
    {
        std_text += cx.units[i].in_std && !cx.units[i].is_manifest ? cx.units[i].len : 0;
    }
    if (std_text >= 4096)
    {
        module_reachable_prepare();
    }
    uint32_t norder = 0;
    for (uint32_t i = 0; i < first; i++)
    {
        unit_order(i, first, state, order, &norder, walk, walk_at);
    }
    free(walk);
    free(walk_at);
    for (uint32_t k = 0; k < norder; k++)
    {
        uint32_t i = order[k];
        Unit *u = &cx.units[i];
        if (skip[i])
        {
            if (!u->cached || cached_turn(u))
            {
                continue;
            }
            sema_check_decls(u);
        }
        uint64_t t = clock_ns();
        uint64_t inside = cx.phase_ns[PHASE_PARSE] + cx.phase_ns[PHASE_EMIT];
        uint32_t names = cx.names_resolved, calls = cx.calls_resolved;
        uint32_t units = cx.nunits, demand = cx.std_demand;
        cache_note_begin(u, CACHE_BODIES);
        sema_check_bodies(u);
        cache_note_unit(u); // what its declarations name, for the reach of the files that depend on it
        // clean, and no body brought in another file (std/array.modal, for a method, is in its
        // reach: a file loaded after the keys is reached whole, by its text)
        if (!u->errors && cx.nunits - units == cx.std_demand - demand)
        {
            cache_record(u, cx.names_resolved - names + decl_names[i], cx.calls_resolved - calls + decl_calls[i]);
        }
        cx.phase_ns[PHASE_CHECK] +=
            clock_ns() - t - (cx.phase_ns[PHASE_PARSE] + cx.phase_ns[PHASE_EMIT] - inside);
    }
    free(skip);
    free(order);
    free(state);
    free(decl_names);
    free(decl_calls);
    for (uint32_t i = first; i < cx.nunits; i++) // brought in by a body: in turn
    {
        Unit *u = &cx.units[i];
        if (u->broken)
        {
            sema_syntax_only(u);
            continue;
        }
        uint64_t t = clock_ns();
        module_check_paths(u, 1, (NodeId)u->nodes.size);
        t = phase_end(PHASE_LINK, t);
        if (cache_lookup(u) && cached_turn(u))
        {
            phase_end(PHASE_CHECK, t);
            continue;
        }
        uint64_t inside = cx.phase_ns[PHASE_PARSE] + cx.phase_ns[PHASE_EMIT];
        uint32_t names = cx.names_resolved, calls = cx.calls_resolved;
        uint32_t units = cx.nunits, demand = cx.std_demand;
        cache_note_begin(u, CACHE_BODIES);
        sema_check(u);
        cache_note_unit(u);
        if (!u->errors && cx.nunits - units == cx.std_demand - demand)
        {
            cache_record(u, cx.names_resolved - names, cx.calls_resolved - calls);
        }
        cx.phase_ns[PHASE_CHECK] +=
            clock_ns() - t - (cx.phase_ns[PHASE_PARSE] + cx.phase_ns[PHASE_EMIT] - inside);
    }
    cache_note_begin(NULL, CACHE_BODIES);
    if (opt.cache)
    {
        sema_cards_keep(); // what each checked body does, for the runs that skip its file
        for (uint32_t i = 0; !build_limited && sema_facts_asked() && i < cx.nunits; i++)
        {
            if (cx.units[i].cached)
            {
                cache_cards_replay(&cx.units[i]); // (none: its functions are checked quietly, as they are met)
            }
        }
        sema_cards_settle();
    }
    sema_errors_finish(); // the errors each function can give are known now
    sema_forks_finish();  // what each function writes through its parameters too
    sema_views_finish();  // and what each function's result views
    build_limits();       // and every function's card: the build's limits are held to them
    for (uint32_t i = 0; i < cx.nunits; i++)
    {
        if (cx.units[i].errors)
        {
            cache_forget(&cx.units[i]); // an error found at the end: shown again next time
        }
    }
}

void modules_link(void)
{
    Span was = span_enter(SPAN_CHECK);
    link_modules();
    span_leave(was);
}

// ---- what the program can reach, from its text (development.md §9.4.2) ------------------------
//
// Native generated every function and dropped those the entry does not reach at the end (shake):
// a function nobody calls cost its lowering, optimizing and emitting. Callees are generated
// first, before their callers are checked, so the call graph is not known yet when a callee's
// turn comes. This is found once, before the first function is generated, from the text alone.
// The entry file is generated whole (a program's own file holds little it does not use, and
// reading its bodies cost 7% of the compile of a file whose functions are all used): what it
// reaches in other files is what its imports bind. A binding of a module makes that file whole
// too; a binding of a declaration reaches it, and from there every name a reached declaration's
// text holds reaches every declaration of that name (a function, a constant, a struct and all its
// methods, a binding and what it names). A name in a comment or a string reaches too: it can only
// keep more, never less, than the calls do. An `import(` in a whole file's body turns it all off.
static uint8_t *reach;      // per symbol: 1 reached (0 past reach_n: not known, so reached)
static uint8_t *reach_whole; // per unit: every function of it is generated
static size_t reach_n;      // symbols when it was found
static uint32_t reach_units; // units when it was found: a later unit turns it off
static int reach_state;     // 0 not found yet, 1 found, 2 off (everything is generated)

typedef struct
{
    uint32_t *start; // per top-level declaration of a unit, in source order: its first byte
    uint32_t *tok;   // and its first module-level token
    uint32_t n;
    uint8_t *scanned;
} DeclRanges;

static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

// A symbol's declaration: the index of the top-level declaration whose text holds its name.
static uint32_t decl_index(const DeclRanges *r, uint32_t off)
{
    uint32_t lo = 0, hi = r->n;
    while (hi - lo > 1)
    {
        uint32_t mid = (lo + hi) / 2;
        if (r->start[mid] <= off)
        {
            lo = mid;
        }
        else
        {
            hi = mid;
        }
    }
    return lo;
}

// A unit's declarations and their first tokens (the module-level ones, in order: a body being
// checked appends its own after them, so they stop where an offset goes back).
static void decl_ranges(DeclRanges *r, uint32_t i)
{
    Unit *u = &cx.units[i];
    uint32_t count = 0;
    for (NodeId d = NODE(u, u->root)->a; d; d = NEXT(u, d))
    {
        count++;
    }
    r->start = malloc((count + 1) * sizeof(uint32_t));
    r->tok = malloc((count + 2) * sizeof(uint32_t));
    r->scanned = calloc(count + 1, 1);
    r->start[0] = 0; // text before the first declaration belongs to it
    uint32_t k = 1;
    for (NodeId d = NODE(u, u->root)->a; d; d = NEXT(u, d))
    {
        r->start[k++] = (uint32_t)(TSTART(TOK(u, NODE(u, d)->tok)) - u->src);
    }
    qsort(r->start + 1, count, sizeof(uint32_t), cmp_u32);
    r->n = count + 1;
    size_t ntok = 0;
    while (ntok < u->tokens.size && (ntok == 0 || u->tokens.data[ntok].off >= u->tokens.data[ntok - 1].off))
    {
        ntok++;
    }
    size_t t = 0;
    for (uint32_t d = 0; d < r->n; d++)
    {
        while (t < ntok && (uint32_t)(TSTART(&u->tokens.data[t]) - u->src) < r->start[d])
        {
            t++;
        }
        r->tok[d] = (uint32_t)t;
    }
    r->tok[r->n] = (uint32_t)ntok;
}

// A cheap filter in front of name_find for a body's names: most (`return`, a parameter) name no
// declaration. Two bits per declared name, from its length and three of its bytes, in 32 bits or
// more a symbol (a power of two, from 4096: a small program does not clear 32 KB to read a few).
static uint32_t reach_filter_hash(const char *p, uint32_t n)
{
    uint32_t h = n * 0x9e3779b1u;
    h ^= (uint8_t)p[0] * 0x85ebca6bu;
    h ^= (uint8_t)p[n - 1] * 0xc2b2ae35u;
    h ^= (uint8_t)p[n / 2] * 0x27d4eb2fu;
    return h ^ (h >> 15);
}

// How many times a file's text holds the word `import` outside a `--` comment or a string on its
// line (memchr for its first byte; the line is read from its start). A `-{ }-` block over several
// lines is still counted: that can only turn pruning off, never miss an import.
static uint32_t text_imports(const char *src, size_t len)
{
    const char *p = src, *end = src + len;
    uint32_t n = 0;
    while (p + 6 <= end && (p = memchr(p, 'i', (size_t)(end - p - 5))) != NULL)
    {
        const char *at = p++;
        if (memcmp(at, "import", 6) != 0 ||
            (at > src && (at[-1] == '_' || ((unsigned char)at[-1] | 32) - 'a' < 26u || (unsigned char)at[-1] - '0' < 10u)))
        {
            continue;
        }
        const char *line = at;
        while (line > src && line[-1] != '\n')
        {
            line--;
        }
        int in_string = 0, comment = 0;
        for (const char *c = line; c < at && !comment; c++)
        {
            if (in_string)
            {
                c += *c == '\\' && c + 1 < at;
                in_string = *c != '"';
            }
            else if (*c == '"')
            {
                in_string = 1;
            }
            else if (c[0] == '-' && c + 1 < at && c[1] == '-')
            {
                comment = 1;
            }
        }
        n += !comment && !in_string;
        p = at + 6;
    }
    return n;
}

int module_body_imports(const Unit *u)
{
    return text_imports(u->src, u->len) != u->module_imports;
}

// Does this text, at `at` (the first byte of a word), write the word's variable, or may it? A
// `=` that is not `==`, an operator with `=` (`+=`, `<<=`), `++` and `--`, `&` in front, and a
// `.`, `[`, `(` or `:` after it (a method on it, an element, a rebinding) all count. Conservative
// on purpose: a string, a comment or another thing with the same name only says «written».
static int word_may_write(const char *src, size_t len, const char *at, size_t wl)
{
    const char *p = at;
    while (p > src && (p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\n' || p[-1] == '\r'))
    {
        p--;
    }
    if (p > src && p[-1] == '&')
    {
        return 1;
    }
    const char *end = src + len;
    p = at + wl;
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
    {
        p++;
    }
    if (p >= end)
    {
        return 0;
    }
    char c = *p, d = p + 1 < end ? p[1] : 0;
    if (c == '=')
    {
        return d != '=';
    }
    if (c == '.' || c == '[' || c == '(' || c == ':')
    {
        return 1;
    }
    if (strchr("+-*/%&|^", c) && d == '=')
    {
        return 1;
    }
    if ((c == '+' || c == '-') && d == c)
    {
        return 1;
    }
    return (c == '<' || c == '>') && d == c && p + 2 < end && p[2] == '=';
}

static int word_char(char c)
{
    return c == '_' || ((unsigned char)c | 32) - 'a' < 26u || (unsigned char)c - '0' < 10u;
}

// Can nothing in the program write the module-level variable s after its first value? Proven from
// the text of every file loaded: its own, outside the declaration, must never write its name (see
// word_may_write), and no other file may say the name at all (it could write through an import or
// an alias). A file that imports inside a body may bring in a file later, which this cannot see:
// then no. 1: the variable is a constant for the whole program.
int module_global_unwritten(SymId s)
{
    const Symbol *sym = SYM(s);
    if (!sym->decl || sym->unit >= cx.nunits)
    {
        return 0;
    }
    const Unit *home = &cx.units[sym->unit];
    const AstNode *decl = NODE(home, sym->decl);
    if (!home->src || decl->kind != AST_FIELD_DECL || home->broken)
    {
        return 0;
    }
    for (uint32_t i = 0; i < cx.nunits; i++)
    {
        const Unit *u = &cx.units[i];
        if (u->src && module_body_imports(u))
        {
            return 0;
        }
    }
    const Token *dt = TOK(home, decl->tok);
    const char *name = TSTART(dt);
    size_t wl = dt->len;
    if (!wl)
    {
        return 0;
    }
    for (uint32_t i = 0; i < cx.nunits; i++)
    {
        const Unit *u = &cx.units[i];
        if (!u->src)
        {
            continue;
        }
        const char *p = u->src, *end = u->src + u->len;
        while (p + wl <= end && (p = memchr(p, name[0], (size_t)(end - p - (wl - 1)))) != NULL)
        {
            const char *at = p++;
            if (memcmp(at, name, wl) != 0 || (at > u->src && word_char(at[-1])) || (at + wl < end && word_char(at[wl])))
            {
                continue;
            }
            if (u == home && at == name)
            {
                continue; // the declaration itself
            }
            if (u != home || word_may_write(u->src, u->len, at, wl))
            {
                return 0;
            }
        }
    }
    return 1;
}

static void reach_compute(void)
{
    reach_state = 2;
    SymId main_fn = cx.nunits ? scope_find(cx.units[0].scope, "main", 4) : 0;
    if (opt.eager || !main_fn || SYM(main_fn)->kind != SYM_METHOD)
    {
        return; // no entry to start from (or bodies parsed with their file): everything
    }
    for (uint32_t i = 0; i < cx.nunits; i++)
    {
        if (!cx.units[i].src || cx.units[i].broken)
        {
            return;
        }
    }
    size_t n = cx.syms.size;
    // symbols by name (a list per NameId), and methods by their struct
    SymId *by_name = calloc(cx.nnames + 1, sizeof(SymId));
    SymId *next_name = calloc(n, sizeof(SymId));
    SymId *by_owner = calloc(n, sizeof(SymId));
    SymId *next_owner = calloc(n, sizeof(SymId));
    SymId *imports_of = calloc(cx.nunits, sizeof(SymId)); // per unit: its bindings
    SymId *next_import = calloc(n, sizeof(SymId));

    uint32_t fbits = 4096;
    while (fbits < 32 * n && fbits < (1u << 24))
    {
        fbits *= 2;
    }
    uint64_t *filter = calloc(fbits / 64, sizeof(uint64_t));
    uint64_t *declared = calloc(cx.nnames / 64 + 1, sizeof(uint64_t)); // per NameId: a declaration has it

    for (SymId s = 1; s < n; s++)
    {
        const Symbol *sym = SYM(s);
        if (sym->kind == SYM_FIELD || sym->kind == SYM_NONE || (sym->flags & SYM_F_LITERAL) || !sym->decl)
        {
            continue;
        }
        if (sym->kind == SYM_IMPORT && sym->unit < cx.nunits)
        {
            next_import[s] = imports_of[sym->unit];
            imports_of[sym->unit] = s;
        }
        if (sym->unit == 0)
        {
            continue; // the entry: whole, and no other file names its declarations
        }
        NameId nm = cx.sym_names[s];
        if (nm && nm <= cx.nnames)
        {
            if (!by_name[nm])
            {
                const Name *name = name_at(nm);
                if (name->len)
                {
                    uint32_t h = reach_filter_hash(name->start, (uint32_t)name->len);
                    filter[(h & (fbits - 1)) / 64] |= 1ull << (h % 64);
                    h = h * 0x2545f491u;
                    filter[(h & (fbits - 1)) / 64] |= 1ull << (h % 64);
                }
            }
            next_name[s] = by_name[nm];
            by_name[nm] = s;
            declared[nm / 64] |= 1ull << (nm % 64);
        }
        if (sym->kind == SYM_METHOD && sym->owner && sym->owner < n)
        {
            next_owner[s] = by_owner[sym->owner];
            by_owner[sym->owner] = s;
        }
    }
    DeclRanges *ranges = calloc(cx.nunits, sizeof(DeclRanges)); // per unit, made when first read
    reach = realloc(reach, n);
    memset(reach, 0, n);
    reach_whole = realloc(reach_whole, cx.nunits);
    memset(reach_whole, 0, cx.nunits);
    reach_n = n;
    reach_units = cx.nunits;
    SymId *work = malloc(n * sizeof(SymId));
    size_t nwork = 0;
    int off = 0; // an import inside a body: a file may come in later, calling anything
#define REACH(s)                                                                                       \
    do                                                                                                 \
    {                                                                                                  \
        SymId r_ = (s);                                                                                \
        if (r_ && r_ < n && !reach[r_])                                                                \
        {                                                                                              \
            reach[r_] = 1;                                                                             \
            work[nwork++] = r_;                                                                        \
        }                                                                                              \
    } while (0)
#define REACH_NAME(nm)                                                                                 \
    do                                                                                                 \
    {                                                                                                  \
        NameId n_ = (nm);                                                                              \
        for (SymId t_ = n_ && n_ <= cx.nnames ? by_name[n_] : 0; t_; t_ = next_name[t_])               \
        {                                                                                              \
            REACH(t_);                                                                                 \
        }                                                                                              \
    } while (0)
    // a whole file: its bindings are what it reaches elsewhere; an `import(` in a body is not seen
    // by them, so it turns pruning off
#define WHOLE(ui)                                                                                      \
    do                                                                                                 \
    {                                                                                                  \
        uint32_t w_ = (ui);                                                                            \
        if (w_ < cx.nunits && !reach_whole[w_])                                                        \
        {                                                                                              \
            reach_whole[w_] = 1;                                                                       \
            Unit *wu_ = &cx.units[w_];                                                                 \
            off |= text_imports(wu_->src, wu_->len) != wu_->module_imports; /* one in a body, or a comment */ \
            for (SymId b_ = imports_of[w_]; b_; b_ = next_import[b_])                                  \
            {                                                                                          \
                REACH(b_);                                                                             \
            }                                                                                          \
        }                                                                                              \
    } while (0)
    WHOLE(0);
    for (uint32_t i = 1; i < cx.nunits; i++)
    {
        if (cx.units[i].is_build)
        {
            WHOLE(i); // build.modal runs while compiling: what it calls in std is checked too
        }
    }
    int partial = 0; // a file that is not whole has a function: something may be dropped
    for (SymId f = 1; f < n && !partial; f++)
    {
        partial = SYM(f)->kind == SYM_METHOD && SYM(f)->unit < cx.nunits && !reach_whole[SYM(f)->unit] &&
                  !cx.units[SYM(f)->unit].is_manifest;
    }
    off |= !partial;
    while (nwork && !off)
    {
        SymId s = work[--nwork];
        const Symbol *sym = SYM(s);
        if (sym->kind == SYM_STRUCT) // its methods, called by name or by the compiler (`out.put`)
        {
            for (SymId m = by_owner[s]; m; m = next_owner[m])
            {
                REACH(m);
            }
        }
        if (sym->kind == SYM_TYPEFN) // `vec(u32)`: its file's functions, reached by a stage (`xs.push(v)`)
        {
            for (SymId m = 1; m < n; m++)
            {
                if (SYM(m)->unit == sym->unit && SYM(m)->kind == SYM_METHOD && !SYM(m)->owner)
                {
                    REACH(m);
                }
            }
        }
        if (sym->kind == SYM_IMPORT)
        {
            SymId target = module_binding_target(s);
            if (target)
            {
                REACH(target);
            }
            else // a module (`util := import("util")`), or a path into one: that file, whole
            {
                Unit *owner = &cx.units[sym->unit];
                const AstNode *decl = NODE(owner, sym->decl);
                Target t = decl->kind == AST_DEFINE ? chain_eval(owner, decl->a, CHAIN_SILENT, 0) : (Target){0};
                if (t.known && t.unit)
                {
                    WHOLE(t.unit->id);
                }
            }
            continue;
        }
        if (sym->kind == SYM_METHOD)
        {
            for (SymId o = sym->next_overload; o; o = SYM(o)->next_overload)
            {
                REACH(o); // its clauses and overloads: one name
            }
        }
        if (sym->unit < cx.nunits && reach_whole[sym->unit])
        {
            continue; // generated with its file: what it reaches elsewhere, its file's bindings say
        }
        Unit *u = &cx.units[sym->unit];
        DeclRanges *r = &ranges[sym->unit];
        if (!r->start)
        {
            decl_ranges(r, sym->unit);
        }
        uint32_t at = decl_index(r, (uint32_t)(TSTART(TOK(u, sym->tok)) - u->src));
        if (r->scanned[at])
        {
            continue;
        }
        r->scanned[at] = 1;
        for (uint32_t k = r->tok[at]; k < r->tok[at + 1]; k++)
        {
            const Token *tk = &u->tokens.data[k];
            if (tk->kind == TOK_IDENTIFIER) // a signature or a one-line body: named by the scanner
            {
                NameId nm = tk->match ? (NameId)tk->match : name_find(TSTART(tk), tk->len);
                if (nm <= cx.nnames && (declared[nm / 64] >> (nm % 64) & 1))
                {
                    REACH_NAME(nm);
                }
                continue;
            }
            if (tk->kind != TOK_BODY)
            {
                continue;
            }
            const char *text = TSTART(tk);
            uint32_t end = tk->len;
            for (uint32_t i = 0; i < end;)
            {
                unsigned char ch = (unsigned char)text[i];
                if (!(ch == '_' || (ch | 32) - 'a' < 26u))
                {
                    i++;
                    continue;
                }
                uint32_t b = i;
                while (i < end && (text[i] == '_' || ((unsigned char)text[i] | 32) - 'a' < 26u ||
                                   (unsigned char)text[i] - '0' < 10u))
                {
                    i++;
                }
                uint32_t len = i - b;
                if (len == 6 && memcmp(text + b, "import", 6) == 0)
                {
                    off = 1;
                    break;
                }
                uint32_t h = reach_filter_hash(text + b, len);
                uint32_t h2 = h * 0x2545f491u;
                if (!(filter[(h & (fbits - 1)) / 64] >> (h % 64) & 1) ||
                    !(filter[(h2 & (fbits - 1)) / 64] >> (h2 % 64) & 1))
                {
                    continue; // names no declaration
                }
                REACH_NAME(name_find(text + b, len));
            }
        }
    }
#undef WHOLE
#undef REACH_NAME
#undef REACH
    for (uint32_t i = 0; i < cx.nunits; i++)
    {
        free(ranges[i].start);
        free(ranges[i].tok);
        free(ranges[i].scanned);
    }
    free(ranges);
    free(work);
    free(by_name);
    free(next_name);
    free(by_owner);
    free(next_owner);
    free(filter);
    free(declared);
    free(imports_of);
    free(next_import);

    reach_state = off ? 2 : 1;
}

int module_reachable(SymId fn)
{
    if (!reach_state)
    {
        reach_compute();
    }
    if (reach_state != 1 || cx.nunits != reach_units)
    {
        return 1;
    }
    if (fn < reach_n && reach_whole[SYM(fn)->unit])
    {
        return 1; // its file is generated whole (the entry's always is): the common case, first
    }
    SymId of = sema_spec_generic(fn);
    if (of)
    {
        fn = of; // a specialization: reached when its generic is
    }
    if (fn >= reach_n || (SYM(fn)->flags & SYM_F_LITERAL))
    {
        return 1; // made after (the compiler's routines), or a literal: generated in its body's turn
    }
    if (sema_local_heap_used() && (fn == sema_local_heap(0) || fn == sema_local_heap(1)))
    {
        return 1; // a `[n]T` local calls them, and no text names them (R58)
    }
    return reach[fn] || (SYM(fn)->unit < reach_units && reach_whole[SYM(fn)->unit]);
}

// Was it found before any body was checked (with a main to start from, and no import in a body),
// and no file came in since? A file checking brings in (std/array.modal for an array's stage) is
// reached by what the checker meets, which the text does not say.
int module_reachable_known(void)
{
    return reach_state == 1 && cx.nunits == reach_units;
}

void module_reachable_reset(void)
{
    reach_state = 0;
}

// A new compilation (context_reset, --repeat): what the last one made names its units and
// symbols, which are made again. The tables keep their storage.
void module_tables_reset(void)
{
    typefn_nmade = 0;  // `vec(u8)`: its struct and made unit
    for (uint32_t i = 0; i < each_nmade; i++) // (each row's fields and types are its own)
    {
        free(each_made[i].fields);
        free(each_made[i].types);
    }
    each_nmade = 0;    // type.each's structs
    each_nmethods = 0;
    each_scanned = 0;  // the units are looked at again
    reach_state = 0;
    std_nwant = 0;     // std's face is wanted again
}

void module_reachable_prepare(void) // before any body is checked: the units hold only their own tokens
{
    if (!reach_state)
    {
        reach_compute();
    }
}

