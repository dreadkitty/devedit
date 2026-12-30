/* LD_PRELOAD shim for the save-race regression tests. While armed via
 * DEVEDIT_RACE_DST (and optionally DEVEDIT_RACE_SRC / DEVEDIT_RACE_MODE), the
 * next fsync() mutates the save target before the real fsync runs, simulating
 * another program acting on the target mid-save - after the initial stat and
 * before the pre-rename recheck. Modes:
 *   replace (default): rename SRC over DST (different inode, same metadata)
 *   delete:            unlink DST
 *   symlink:           unlink DST, then symlink SRC -> DST
 * Inert unless armed; fires at most once per arming. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int fsync(int fd)
{
    int (*real_fsync)(int) = dlsym(RTLD_NEXT, "fsync");
    const char *dst = getenv("DEVEDIT_RACE_DST");
    if (dst != NULL) {
        const char *src = getenv("DEVEDIT_RACE_SRC");
        const char *mode = getenv("DEVEDIT_RACE_MODE");
        unsetenv("DEVEDIT_RACE_DST");
        unsetenv("DEVEDIT_RACE_SRC");
        unsetenv("DEVEDIT_RACE_MODE");
        if (mode == NULL || strcmp(mode, "replace") == 0) {
            if (src != NULL) rename(src, dst);
        } else if (strcmp(mode, "delete") == 0) {
            unlink(dst);
        } else if (strcmp(mode, "symlink") == 0) {
            if (src != NULL) { unlink(dst); symlink(src, dst); }
        }
    }
    return real_fsync(fd);
}
