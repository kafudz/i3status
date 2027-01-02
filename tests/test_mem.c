/* Unit tests for parsing memory thresholds and /proc/meminfo. */
#include <config.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "i3status.h"

cfg_t *cfg, *cfg_general, *cfg_section;
output_format_t output_format = O_NONE;
markup_format_t markup_format = M_NONE;
char *pct_mark = "%";

static int failed = 0;

static void threshold(const char *str, bool valid, uint64_t expected) {
    uint64_t got = 0;
    const bool ok = parse_memory_threshold(str, 1000, &got);
    if (ok == valid && (!valid || got == expected))
        return;
    printf("threshold \"%s\": valid=%d value=%" PRIu64 "\n", str, ok, got);
    failed = 1;
}

static void meminfo(const char *name, const char *total, bool valid) {
    char text[256];
    snprintf(text, sizeof(text),
             "MemTotal: %s\nMemFree: 2 kB\nMemAvailable: 3 kB\nBuffers: 4 kB\nCached: 5 kB\nShmem: 6 kB\n",
             total);
    FILE *file = fmemopen(text, strlen(text), "r");
    struct meminfo info = {0};
    const bool ok = file != NULL && read_meminfo(file, &info);
    if (file != NULL)
        fclose(file);
    if (ok == valid && (!valid || info.total == 1024))
        return;
    printf("meminfo %s: valid=%d\n", name, ok);
    failed = 1;
}

int main(void) {
    threshold("100", true, 100);
    threshold("100 B", true, 100);
    threshold("2k", true, 2048);
    threshold("1.5G", true, 1610612736);
    threshold("1 GiB", true, 1073741824);
    threshold("1MB", true, 1048576);
    threshold("10%", true, 100);
    threshold(" 10 % ", true, 100);
    threshold("99999999999999999999T", true, UINT64_MAX);
    threshold("", false, 0);
    threshold("abc", false, 0);
    threshold("10X", false, 0);
    threshold("10%x", false, 0);
    threshold("-1G", false, 0);
    threshold("1,5G", false, 0);

    meminfo("valid", "1 kB", true);
    meminfo("negative", "-1 kB", false);
    meminfo("empty", "", false);
    meminfo("not a number", "lots", false);
    meminfo("overflow", "99999999999999999999 kB", false);
    meminfo("too large in bytes", "18446744073709551615 kB", false);
    meminfo("zero", "0 kB", false);

    return failed;
}
