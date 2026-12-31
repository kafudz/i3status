/* Checks the ddate module on fixed dates. */
#include <config.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "i3status.h"

cfg_t *cfg, *cfg_general, *cfg_section;
output_format_t output_format = O_NONE;
markup_format_t markup_format = M_NONE;
char *pct_mark = "%";

/* The test runs with TZ=UTC, so there is nothing to switch. */
void set_timezone(const char *tz) {
    (void)tz;
}

int main(void) {
    static const struct {
        time_t time;
        const char *expected;
    } cases[] = {
        {1798675200, "SO, Afm 73|"},    /* 2026-12-31 */
        {1709164800, "St. Tib's Day|"}, /* 2024-02-29 */
        {1709251200, "SO, Chs 60|"},    /* 2024-03-01 */
    };
    int failed = 0;
    setenv("TZ", "UTC", 1);
    tzset();

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char buf[128];
        /* print_ddate() writes to stdout, so capture that. */
        if (freopen("ddate.out", "w+", stdout) == NULL)
            return 1;
        ddate_ctx_t ctx = {.buf = buf, .buflen = sizeof(buf), .format = "%{%a, %b %d%}|", .t = cases[i].time};
        print_ddate(&ctx);
        fflush(stdout);
        rewind(stdout);
        char got[128] = "";
        if (fgets(got, sizeof(got), stdout) == NULL || strcmp(got, cases[i].expected) != 0) {
            fprintf(stderr, "case %zu: expected \"%s\", got \"%s\"\n", i, cases[i].expected, got);
            failed = 1;
        }
    }
    remove("ddate.out");
    return failed;
}
