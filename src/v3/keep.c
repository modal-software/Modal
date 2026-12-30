// keep.c (v3): see keep.h.
#include "v3/keep.h"
#include "v3/mir/deliver.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// The end of the file: the note, then this.
typedef struct
{
    uint64_t note; // its bytes
    char mark[16];
} Tail;
static const char mark[16] = "modal3 keeps 01";

// The note: this, the files (KeptFile), and then the texts, that each end in a zero: what was
// asked, the paths of the files, what the compile wrote.
typedef struct
{
    FileId compiler;
    uint64_t nfiles, nasked, nsaid;
} Note;

static FileId id_of(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) ? file_id(&st) : (FileId){0};
}

// What was asked, and from where: the paths of a program are told from the folder of who asks.
static char *asked(const Keep *k, size_t *n)
{
    char cwd[PATH_MAX];
    const char *from = getcwd(cwd, sizeof(cwd)) ? cwd : "";
    const size_t most = strlen(from) + strlen(k->path) + (k->std ? strlen(k->std) : 0) + 32;
    char *text = malloc(most);
    *n = !text ? 0
               : 1 + (size_t)snprintf(text, most, "%s\n%s\n%s\n%d", from, k->path,
                                      k->std ? k->std : "", k->fold);
    return text;
}

// The note of the file open at fd. NULL: it has none.
static Note *note_read(int fd, size_t *len)
{
    Tail t;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < (off_t)sizeof(t) ||
        pread(fd, &t, sizeof(t), st.st_size - (off_t)sizeof(t)) != (ssize_t)sizeof(t) ||
        memcmp(t.mark, mark, sizeof(mark)) || t.note < sizeof(Note) ||
        t.note > (uint64_t)st.st_size - sizeof(t))
    {
        return NULL;
    }
    Note *n = malloc(t.note);
    if (n && pread(fd, n, t.note, st.st_size - (off_t)sizeof(t) - (off_t)t.note) != (ssize_t)t.note)
    {
        free(n);
        n = NULL;
    }
    *len = t.note;
    return n;
}

static KeepState state_of(const Keep *k, const Note *n, size_t len, const char **said)
{
    const FileId *file = (const FileId *)(const void *)(n + 1);
    if (n->nfiles > (len - sizeof(*n)) / sizeof(FileId))
    {
        return KEEP_OLD;
    }
    const char *text = (const char *)(file + n->nfiles), *end = (const char *)n + len;
    size_t nasks;
    char *asks = asked(k, &nasks);
    const FileId me = id_of("/proc/self/exe");
    int same = asks && me.ino && !memcmp(&me, &n->compiler, sizeof(me)) && n->nasked == nasks &&
               (size_t)(end - text) > nasks && !memcmp(asks, text, nasks);
    free(asks);
    text += same ? nasks : 0;
    for (uint64_t i = 0; same && i < n->nfiles; i++)
    {
        const char *zero = memchr(text, 0, (size_t)(end - text));
        const FileId now = zero ? id_of(text) : (FileId){0};
        same = zero && !memcmp(&now, &file[i], sizeof(now));
        text = zero ? zero + 1 : end;
    }
    *said = text;
    return same && (size_t)(end - text) == n->nsaid ? KEEP_SERVES : KEEP_OLD;
}

static KeepState look(const Keep *k, int say)
{
    const int fd = open(k->file, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
    {
        return access(k->file, F_OK) ? KEEP_NONE : KEEP_OTHER;
    }
    size_t len;
    const char *said;
    Note *n = note_read(fd, &len);
    close(fd);
    const KeepState s = n ? state_of(k, n, len, &said) : KEEP_OTHER;
    if (s == KEEP_SERVES && say)
    {
        fwrite(said, 1, n->nsaid, stdout);
        fflush(stdout);
    }
    free(n);
    return s;
}

KeepState keep_state(const Keep *k)
{
    return look(k, 0);
}

int keep_run(const Keep *k, int say)
{
    if (say)
    {
        look(k, 1);
    }
    execl(k->file, k->file, (char *)NULL);
    return 0;
}

int keep_write(const Keep *k, const ModuleSet *ms, const uint8_t *program, size_t len,
               const uint8_t *said, size_t nsaid, const char **why)
{
    size_t nasks;
    char *asks = asked(k, &nasks);
    size_t note = sizeof(Note) + ms->seen.len * sizeof(FileId) + nasks + nsaid;
    for (uint32_t i = 0; i < ms->seen.len; i++)
    {
        note += strlen(ms->seen.data[i].path) + 1;
    }
    const size_t from = (len + 7) & ~(size_t)7;
    uint8_t *all = calloc(1, from + note + sizeof(Tail)), *to = all + from;
    if (!all || !asks)
    {
        free(all), free(asks);
        *why = "no memory";
        return 0;
    }
    memcpy(all, program, len);
    const Note n = {id_of("/proc/self/exe"), ms->seen.len, nasks, nsaid};
    memcpy(to, &n, sizeof(n)), to += sizeof(n);
    for (uint32_t i = 0; i < ms->seen.len; i++, to += sizeof(FileId))
    {
        FileId id = ms->seen.data[i].id;
        // The clock of files goes in steps of some milliseconds: one written that close to being
        // read could be written again and not look so. What is noted of it is of no file.
        id.ino = id.ctime + 20000000 > k->began ? UINT64_MAX : id.ino;
        memcpy(to, &id, sizeof(id));
    }
    memcpy(to, asks, nasks), to += nasks;
    for (uint32_t i = 0; i < ms->seen.len; i++)
    {
        const size_t bytes = strlen(ms->seen.data[i].path) + 1;
        memcpy(to, ms->seen.data[i].path, bytes), to += bytes;
    }
    if (nsaid)
    {
        memcpy(to, said, nsaid), to += nsaid;
    }
    Tail t = {.note = note};
    memcpy(t.mark, mark, sizeof(mark));
    memcpy(to, &t, sizeof(t));
    const int good = deliver_write(k->file, all, from + note + sizeof(t), why);
    free(all), free(asks);
    return good;
}
