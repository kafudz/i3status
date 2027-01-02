// vim:ts=4:sw=4:expandtab
#include <config.h>
#include <stdbool.h>
#include <ctype.h>
#include <glob.h>
#include <string.h>
#include <sys/types.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <signal.h>

#include "i3status.h"

/*
 * Returns whether the process whose PID is stored in the given buffer exists.
 *
 * kill() with signal 0 does not do anything: it will return ESRCH if the
 * process does not exist and 0 or EPERM (depending on the uid) if it exists.
 *
 * PIDs that are not positive are rejected up front, because kill() gives them
 * a special meaning (0: our own process group, -1: every process we may
 * signal), which would make a garbled or empty PID file look like a running
 * process.
 *
 */
static bool pid_buffer_runs(const char *pidbuf) {
    char *end = NULL;
    errno = 0;
    const long parsed = strtol(pidbuf, &end, 10);
    /* PID files usually end in a newline; allow surrounding whitespace but
     * reject empty files, trailing garbage and out-of-range values instead of
     * potentially signalling a completely different process. */
    while (isspace((unsigned char)*end))
        end++;
    if (end == pidbuf || *end != '\0' || errno == ERANGE || parsed <= 0)
        return false;

    const pid_t pid = (pid_t)parsed;
    /* The value must survive the conversion to pid_t unchanged. */
    if (pid <= 0 || (long)pid != parsed)
        return false;

    errno = 0;
    return (kill(pid, 0) == 0 || errno == EPERM);
}

/*
 * Checks if the PID in path is still valid by sending signal 0 (does not do
 * anything).
 *
 * If multiple files match the glob pattern, all of them will be checked until
 * the first running process is found.
 *
 */
bool process_runs(const char *path) {
    /* Room for a 64 bit PID and some whitespace. */
    char pidbuf[64];
    glob_t globbuf;
    memset(&globbuf, 0, sizeof(globbuf));

    if (path == NULL)
        return false;

    /* A failure must not take down the whole bar. It is reported once, as
     * this runs on every update. */
    static bool glob_failed = false;
    const int result = glob(path, GLOB_NOCHECK | GLOB_TILDE, NULL, &globbuf);
    if (result != 0) {
        if (!glob_failed && result != GLOB_NOMATCH)
            fprintf(stderr, "i3status: glob(\"%s\") failed: %s\n", path,
                    result == GLOB_NOSPACE ? "out of memory" : "read error");
        glob_failed = true;
        globfree(&globbuf);
        return false;
    }

    bool running = false;
    for (size_t i = 0; i < globbuf.gl_pathc && !running; i++) {
        /* A file we cannot read (e.g. a stale one) must not hide the others. */
        const ssize_t len = slurp_len(globbuf.gl_pathv[i], pidbuf, sizeof(pidbuf));
        /* A full buffer means the file may be longer than what was read, and a
         * NUL byte would hide the rest of it. Neither is a PID. */
        if (len < 0 || len >= (ssize_t)sizeof(pidbuf) - 1 || strlen(pidbuf) != (size_t)len)
            continue;
        running = pid_buffer_runs(pidbuf);
    }
    globfree(&globbuf);

    return running;
}
