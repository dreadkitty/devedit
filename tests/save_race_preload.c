/* LD_PRELOAD shim for the save-race regression test. While armed via
 * DEVEDIT_RACE_SRC / DEVEDIT_RACE_DST, the next fsync() first renames SRC
 * over DST, simulating another program replacing the save target mid-save
 * (after the initial stat, before the pre-rename recheck). Inert unless
 * armed; fires at most once per arming. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int fsync(int fd)
{
    int (*real_fsync)(int) = dlsym(RTLD_NEXT, "fsync");
    const char *src = getenv("DEVEDIT_RACE_SRC");
    const char *dst = getenv("DEVEDIT_RACE_DST");
    if (src != NULL && dst != NULL) {
        unsetenv("DEVEDIT_RACE_SRC");
        rename(src, dst);
    }
    return real_fsync(fd);
}
