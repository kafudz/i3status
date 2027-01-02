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

    markup_format = M_PANGO;
    char large[64];
    maybe_escape_markup("&<>'\"", large, sizeof(large));
    check("all entities", large, "&amp;&lt;&gt;&apos;&quot;");
    maybe_escape_markup("\x01\x1f\t", large, sizeof(large));
    check("control bytes", large, "&#x1;&#x1f;\t");
    maybe_escape_markup("ab\xffz\x80", large, sizeof(large));
    check("invalid UTF-8 is preserved", large, "ab\xffz\x80");
    maybe_escape_markup("abc&", buffer, sizeof(buffer));
    check("entity one byte too long", buffer, "abc");
    maybe_escape_markup("ab&", buffer, sizeof(buffer));
    check("entity at the end", buffer, "ab&amp;");

    for (int mode = 0; mode < 2; mode++) {
        markup_format = mode ? M_PANGO : M_NONE;
        char tiny[2] = {'x', 'x'};
        maybe_escape_markup("a", tiny, 0);
        if (tiny[0] != 'x') {
            printf("size 0 was written to\n");
            failed = 1;
        }
        maybe_escape_markup("a", tiny, 1);
        check("size 1", tiny, "");
        maybe_escape_markup("ab", tiny, 2);
        check("size 2", tiny, "a");
        /* Two, three and four byte characters crossing the end. */
        maybe_escape_markup("abcdef\xc3\xa9", buffer, sizeof(buffer));
        check("two bytes", buffer, "abcdef");
        maybe_escape_markup("abcde\xe2\x82\xac", buffer, sizeof(buffer));
        check("three bytes", buffer, "abcde");
        maybe_escape_markup("abcd\xf0\x9f\x98\x80", buffer, sizeof(buffer));
        check("four bytes", buffer, "abcd");
    }

    return failed;
}
