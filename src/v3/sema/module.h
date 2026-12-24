// module.h (v3): files, domains and visibility (the port of what v2's sema/module.c does before
// any body is checked).
//
//   example/john.modal   module `john`, in domain `example`
//   example/mod.modal    the domain's configuration, and the modules that form its face
//
// A ModuleSet holds every unit a program reaches: the entry, the files its imports name, each
// folder's mod.modal, build.modal beside the entry and the part of std that is wanted by name.
// Every unit is declared (resolve.c) as it is loaded; modules_link then binds the imports, reads
// the manifests and checks the module paths of the top level.
#ifndef MODAL_V3_MODULE_H
#define MODAL_V3_MODULE_H

#include "v3/sema/resolve.h"

#include <limits.h>

typedef struct Mod Mod;
typedef struct ModuleSet ModuleSet;

// A file, as it was when it was read: another one, or another text, says otherwise in one of these
// (ino 0: there was no such file).
typedef struct
{
    uint64_t dev, ino, size, mtime, ctime; // (times in nanoseconds)
} FileId;
typedef struct
{
    const char *path; // (canonical)
    FileId id;
} FileSeen;

// Where a file imports: the import, and the outermost node of the chain on it (`import("a").b.c`).
typedef struct
{
    const Node *top;
    Node *import;
} ImportSite;
typedef VEC(ImportSite) ImportSites;
void import_sites(const Node *root, ImportSites *out); // in the order they are written

struct Mod
{
    Unit unit;
    Resolver r;
    uint32_t id;     // the order of loading
    uint32_t file;   // the diagnostics' id of the file
    uint32_t domain; // the folder, an index in ModuleSet.domains
    const char *canon;
    uint32_t canon_len;
    uint64_t name; // who it is in the program, wherever that is (module.c, place_name)
    uint64_t dev,
        ino; // the file's identity: a link to a loaded file is that unit (0: made from text)
    uint8_t is_manifest; // mod.modal
    uint8_t in_std;
    uint8_t is_build; // build.modal beside the entry
    uint8_t broken;   // it had errors when it was declared: nothing is read through it
    uint8_t bound;    // a module its folder's mod.modal binds
    uint8_t provided; // made by the compiler (`import("target")`): part of no face
    int errors;
    struct Ahead *ahead; // made ahead (front.h): its imports were found; NULL: they were not
    // What each `import` of the file leads to, in the order they were found (NULL: nothing, as
    // for the compiler's own namespaces). Import.aux is 1 + the index here.
    VEC(Mod *) imports;
    VEC(uint32_t) refused; // where its top level said that a path is wrong: not said again by the check
};

typedef struct
{
    const char *dir; // the folder's normalized path
    uint32_t dir_len;
    const char *name; // its last component
    uint32_t name_len;
    Mod *manifest; // its mod.modal, once loaded
    uint8_t manifest_tried;
} Domain;

typedef struct
{
    uint32_t
        *slot; // 1 + a position (0: empty), open addressing, a power of two at least 2x entries
    uint32_t cap;
} PosIndex;

// An error's name and its number (error_id)
typedef struct
{
    const Sym *sym;
    uint32_t number;
    uint32_t salt; // 0: the number is that of its name; or how many times it met another's
} ErrorName;

// --audit: a member of one domain used by another (the domain that uses it)
typedef struct
{
    Sym *member;
    uint32_t domain;
} DomainUse;

// The struct a `grid := type.each(point, F: [1024]F)` makes (module.c). The binding's symbol becomes the
// struct; its fields are copies of the fields of `from` (a symbol each, and a declaration whose type is
// a node of its own: the rule applied to the type of the field of `from`, read by resolve_type).
typedef struct
{
    Sym *made, *from;
    Node *binding;
    Mod *home;          // where the binding is written (the rule's names are read there)
    const Node *rule;   // `F: [1024]F`
    const Node *body;   // the rule's body, a type written as an expression
    uint32_t n;         // the fields
    Node **fields;      // the made struct's declarations, in order
    const Node **types; // the type of the field of `from` each is made from (its declaration's)
} EachMade;

struct ModuleSet
{
    struct Open *open;   // the program is kept open (again.h); NULL: it is compiled once
    struct Front *front; // files made ahead, while the program is read (front.h); NULL: none
    uint8_t kept; // note in `seen` every path that was looked for: what the program is made of
    VEC(FileSeen) seen;
    VEC(EachMade *) each;
    VEC(Mod *) mods;
    uint8_t audit;           // --audit: record what each domain uses of another
    int frozen; // several threads read this: a fork of the set notes nothing (1: the check is over), or
                // notes the uses of the body it checks, whatever is known of them (2: jobs.c)
    VEC(DomainUse) uses;
    VEC(Domain) domains;
    PosIndex by_path, by_inode, domain_by_path;
    const char *std_dir; // the normalized folder of std, or NULL
    char cwd[PATH_MAX];
    size_t cwd_len;
    uint32_t linked; // the units below this are bound
    ErrorName *names; // every error, by number
    uint32_t nnames;
    VEC(ErrorName) moved; // those whose number is not that of their names, by their address
    int errors;
    // std's face is loaded by name: see module.c
    Mod *std_face;
    int std_all;
    uint64_t std_done;
    uint32_t std_nwant;
    struct
    {
        const char *name;
        uint32_t len;
    } std_want[32];
};

void modules_init(ModuleSet *ms, const char *std_dir);
// The file at `path`, loaded and declared; the unit already loaded for it; NULL if it cannot be
// read. A new unit's parse and declaration errors are reported as it is made.
Mod *module_load(ModuleSet *ms, const char *path);
// (ms->kept) Is there another file, or none, or one that was not there, where the set looked for
// one? But for the first unit's own.
int modules_moved(const ModuleSet *ms);
// Binds every unit loaded: imports, manifests, std's face; then the module paths of the top level.
// Returns the errors found by the whole set.
int modules_link(ModuleSet *ms);
// std/<name>.modal, loaded when the checker needs it and no import names it (std/local.modal for a
// `[n]T` local, array.modal and bytes.modal for a method of an array): its unit, linked and with its
// module paths checked; NULL if std or the file was not found. The units it brings are appended to
// ms->mods after those loaded before: the checker takes them from there.
Mod *module_std_file(ModuleSet *ms, const char *name);

// The number of an error's name: unique in the program, never 0 (nil: no error). It comes from the
// name and the file it is written in, so what else the program has does not change it.
uint32_t error_id(const ModuleSet *ms, const Sym *s);

// ---- paths: the one place a unit's canonical name is made
// The absolute form of `path` with `.`, `..` and repeated slashes removed (lexical).
size_t path_normalize(ModuleSet *ms, const char *path, char *out, size_t cap);
// The module's name: the file's name without its extension, or its folder's for a mod.modal. Points
// into `canon`.
void unit_name_of(const char *canon, const char **name, uint32_t *len);
// The folder's name of a canonical path: `self: <folder>` names the module too.
void domain_name_of(const char *canon, const char **name, uint32_t *len);
// Reads a regular file into REGION_SOURCE (NUL after its end).
struct stat;
FileId file_id(const struct stat *st);
const char *source_read(const char *path, size_t *len, FileId *id);

// What an import is written with: `import("./a/b")`, `import(b)`. Points into the source.
typedef struct
{
    const char *name, *rel; // rel: without the "./" it starts with
    int len, rel_len;
    uint8_t relative; // it starts with ./ or ../
    uint8_t has_ext;  // it ends with .modal
    uint8_t bare;     // no folder in it: looked for in the folders above too
    uint8_t compiler; // std, target: where they are is not looked for
} ImportName;
ImportName import_name(const char *src, const Token *arg);
// Offers `try` each path the import could be, in order, from the file at `from`, until it gives
// something: that, or NULL. The one place that knows the order.
void *import_search(const char *from, const ImportName *in,
                    void *(*try)(void *ctx, const char *path), void *ctx);

static inline Mod *mod_at(const ModuleSet *ms, uint32_t id)
{
    return ms->mods.data[id];
}

// `s` is used from another domain (`domain`; UINT32_MAX: from where is not listed): it is public.
void module_use(ModuleSet *ms, Sym *s, uint32_t domain);
// The member `name_tok` (a token of module `m`) of what the chain `base` leads to; NULL if none.
Sym *module_member(ModuleSet *ms, Mod *m, const Node *base, uint32_t name_tok);
int module_chain_known(ModuleSet *ms, Mod *m, const Node *base); // its members can be listed

// Where the errors of a path through modules go: a file's top level and a body each say their own.
typedef struct
{
    void (*say)(void *to, DiagCode code, uint32_t tok, const char *a0, const char *a1);
    void *to;
} PathSay;

// Does the name `tok` after the path `base` lead nowhere, or to what this file cannot reach? Then it
// is said. (Asked of each name from the first: what is wrong in `base` was said at its own.)
int module_path_refused(ModuleSet *ms, Mod *m, const Node *base, uint32_t tok, const PathSay *say);
int module_import_refused(ModuleSet *ms, Mod *m, const Node *import, const PathSay *say);
// What a binding names (`point := import("./geo").point`), through re-exports; NULL if it names no
// declaration.
Sym *module_binding_target(ModuleSet *ms, Sym *binding);
Sym *module_std_type(ModuleSet *ms); // std's `type`, when a file of it that has one was read
const Mod *module_binding_scope(ModuleSet *ms, const Sym *binding); // the file it leads into (NULL: not read)

#endif
