// seal.c: the text of a program kept open, seen by two processes at the same address: the compiler
// writes it, the program only reads and runs it, and cannot have it to write by any way tried here.
//   gcc -O2 -o seal seal.c && ./seal && ./mdwe ./seal
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#ifndef F_SEAL_FUTURE_WRITE
#define F_SEAL_FUTURE_WRITE 0x0010
#endif
static void put(uint8_t *p, int v) { p[0] = 0xb8, memcpy(p + 1, &v, 4), p[5] = 0xc3; }
int main(void)
{
    const size_t n = 4096;
    int fd = memfd_create("text", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0 || ftruncate(fd, (off_t)n)) return perror("memfd"), 1;
    uint8_t *w = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (fcntl(fd, F_ADD_SEALS, F_SEAL_FUTURE_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL)) perror("seal");
    for (int v = 1; v <= 2; v++)
    {
        put(w, v); // (the compiler still writes, after the seal)
        fflush(stdout);
        if (fork() == 0)
        {
            uint8_t *x = mmap(w, n, PROT_READ | PROT_EXEC, MAP_SHARED | MAP_FIXED, fd, 0);
            if (x != w) return perror("map to run"), 1;
            printf("edit %d: runs %d", v, ((int (*)(void))(uintptr_t)x)());
            printf(" | mprotect to write: %s", mprotect(x, n, PROT_READ | PROT_WRITE) ? "refused" : "GIVEN");
            printf(" | another map to write: %s", mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) == MAP_FAILED ? "refused" : "GIVEN");
            uint8_t b = 0;
            printf(" | write(): %s", pwrite(fd, &b, 1, 0) == 1 ? "GIVEN" : "refused");
            char path[64];
            snprintf(path, sizeof path, "/proc/%d/fd/%d", getppid(), fd);
            int again = open(path, O_RDWR);
            printf(" | by /proc: %s\n", again < 0 || mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, again, 0) == MAP_FAILED ? "refused" : "GIVEN");
            fflush(stdout);
            _exit(0);
        }
        wait(NULL);
    }
    return 0;
}
