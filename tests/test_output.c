/* Unit tests for the helpers which truncate output. */
#include <config.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "i3status.h"

cfg_t *cfg, *cfg_general, *cfg_section;
output_format_t output_format = O_NONE;
markup_format_t markup_format = M_NONE;
char *pct_mark = "%";

static int failed = 0;

static void check(const char *name, const char *got, const char *expected) {
    if (strcmp(got, expected) == 0)
        return;
    printf("%s: expected \"%s\", got \"%s\"\n", name, expected, got);
    failed = 1;
}

int main(void) {
    char buffer[8];

    /* "é" is two bytes, so only three of them fit into seven. */
    maybe_escape_markup("\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9", buffer, sizeof(buffer));
    check("plain", buffer, "\xc3\xa9\xc3\xa9\xc3\xa9");

    markup_format = M_PANGO;
    maybe_escape_markup("ab\xc3\xa9\xc3\xa9\xc3\xa9", buffer, sizeof(buffer));
    check("pango", buffer, "ab\xc3\xa9\xc3\xa9");
    maybe_escape_markup("abcd&", buffer, sizeof(buffer));
    check("entity", buffer, "abcd");

    return failed;
}
