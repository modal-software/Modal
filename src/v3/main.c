// main.c (v3): the driver. Stage 0: reads the file into the source region.
#include "v3/base/diag.h"
#include "v3/base/region.h"

#include <stdio.h>
#include <string.h>

static const char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
    {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0)
    {
        fclose(f);
        return NULL;
    }
    // One byte past the end is a 0: the scanner stops on it without a length check.
    char *buf = REGION_NEW(&regions[REGION_SOURCE], char, (size_t)n + 1);
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[got] = 0;
    *len = got;
    return buf;
}

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        diag_report(&(Diag){.code = DIAG_USAGE});
        return diag_status();
    }
    size_t len = 0;
    const char *src = read_file(argv[1], &len);
    if (!src)
    {
        diag_report(&(Diag){.code = DIAG_NO_INPUT, .args = {argv[1]}});
        return diag_status();
    }
    (void)src;
    return 0;
}
