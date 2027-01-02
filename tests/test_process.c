/* A glob() failure must not be fatal. */
#include <config.h>
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "i3status.h"

static int fake_glob(const char *pattern, int flags, int (*errfunc)(const char *, int), glob_t *result) {
    (void)pattern;
    (void)flags;
    (void)errfunc;
    (void)result;
    return GLOB_NOSPACE;
}
#define glob(...) fake_glob(__VA_ARGS__)
#include "../src/process_runs.c"

cfg_t *cfg, *cfg_general, *cfg_section;
output_format_t output_format = O_NONE;
markup_format_t markup_format = M_NONE;
char *pct_mark = "%";

int main(void) {
    return (process_runs("/nonexistent") || process_runs("/nonexistent")) ? 1 : 0;
}
