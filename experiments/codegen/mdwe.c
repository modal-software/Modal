// runs a command with the kernel refusing to make memory executable that was not (PR_SET_MDWE)
#include <stdio.h>
#include <sys/prctl.h>
#include <unistd.h>
#ifndef PR_SET_MDWE
#define PR_SET_MDWE 65
#endif
int main(int n, char **v) { (void)n; if (prctl(PR_SET_MDWE, 1L, 0L, 0L, 0L)) perror("mdwe"); execvp(v[1], v + 1); perror(v[1]); return 1; }
