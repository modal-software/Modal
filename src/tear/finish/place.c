// place.c: where the image goes: a file, this process, or its memory. Linux only.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "tear/finish/finish.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static int put_all(int fd, const TearImage *i)
{
    for (size_t at = 0; at < i->size;)
    {
        ssize_t n = write(fd, i->file + at, i->size - at);
        if (n < 0 && errno != EINTR)
        {
            return errno;
        }
        at += n > 0 ? (size_t)n : 0;
    }
    return 0;
}

int tear_image_write(const TearImage *i, const char *path)
{
    struct stat st;
    mode_t mode = 0755;
    if (!stat(path, &st))
    {
        if (!S_ISREG(st.st_mode)) // /dev/null, a pipe: not to be put another in its place
        {
            int fd = open(path, O_WRONLY | O_CLOEXEC);
            int e = fd < 0 ? errno : put_all(fd, i);
            if (fd >= 0)
            {
                close(fd);
            }
            return e;
        }
        mode = (st.st_mode & 0777) | (st.st_mode & 0444) >> 2; // who may read it may run it
    }
    size_t n = strlen(path) + 32;
    char *name = malloc(n);
    if (!name)
    {
        return ENOMEM;
    }
    snprintf(name, n, "%s.%ld.part", path, (long)getpid());
    int fd = open(name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
    int e = fd < 0 ? errno : put_all(fd, i);
    if (fd >= 0)
    {
        if (close(fd) && !e)
        {
            e = errno;
        }
        if (!e && rename(name, path))
        {
            e = errno;
        }
        if (e)
        {
            unlink(name);
        }
    }
    free(name);
    return e;
}

int tear_image_run(const TearImage *i, char **argv, char **envp)
{
    int fd = memfd_create("program", MFD_CLOEXEC);
    if (fd < 0)
    {
        return errno;
    }
    int e = put_all(fd, i);
    if (!e)
    {
        fexecve(fd, argv, envp);
        e = errno;
    }
    close(fd);
    return e;
}

#define PAGE 4096ull
static size_t pages(const TearImage *i)
{
    return (size_t)((i->memory + PAGE - 1) & ~(PAGE - 1));
}

void *tear_image_map(const TearImage *i)
{
    int how = MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE;
    void *base = (void *)(uintptr_t)i->base; // NOLINT: the image says where it is
    uint8_t *at = mmap(base, pages(i), PROT_READ | PROT_WRITE, how, -1, 0);
    if (at == MAP_FAILED)
    {
        return NULL;
    }
    if (at != base)
    {
        munmap(at, pages(i));
        return NULL;
    }
    memcpy(at, i->file, i->text);
    memcpy(at + i->data, i->file + i->text, i->size - i->text);
    if (mprotect(at, (size_t)((i->text + PAGE - 1) & ~(PAGE - 1)), PROT_READ | PROT_EXEC))
    {
        munmap(at, pages(i));
        return NULL;
    }
    return (void *)(uintptr_t)i->entry; // NOLINT
}

void tear_image_unmap(const TearImage *i)
{
    munmap((void *)(uintptr_t)i->base, pages(i)); // NOLINT
}
