// vim:ts=4:sw=4:expandtab
#include <config.h>
#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <yajl/yajl_gen.h>
#include <yajl/yajl_version.h>
#include "i3status.h"

#define MAX_DECIMALS 4
#define STRING_SIZE ((sizeof "1023. TiB") + MAX_DECIMALS)

#define BINARY_BASE 1024UL

#if defined(__linux__)
static const char *const iec_symbols[] = {"B", "KiB", "MiB", "GiB", "TiB"};
#define MAX_EXPONENT ((sizeof iec_symbols / sizeof *iec_symbols) - 1)
#endif

#if defined(__linux__)
/*
 * Prints the given amount of bytes in a human readable manner.
 *
 */
static int print_bytes_human(char *outwalk, size_t size, uint64_t bytes, const char *unit, const int decimals) {
    double base = bytes;
    size_t exponent = 0;
    while (base >= BINARY_BASE && exponent < MAX_EXPONENT) {
        if (strcasecmp(unit, iec_symbols[exponent]) == 0) {
            break;
        }

        base /= BINARY_BASE;
        exponent += 1;
    }
    /* A negative precision would be ignored by printf and give six decimals,
     * which no longer fits the (small) output buffers. */
    int prec = decimals > MAX_DECIMALS ? MAX_DECIMALS : decimals;
    if (prec < 0)
        prec = 0;
    return snprintf(outwalk, size, "%.*f %s", prec, base, iec_symbols[exponent]);
}

static int print_percentage(char *outwalk, float percent) {
    return snprintf(outwalk, STRING_SIZE, "%.1f%s", percent, pct_mark);
}

static double percentage_of(uint64_t part, uint64_t total) {
    return total == 0 ? 0.0 : 100.0 * (double)part / (double)total;
}
#endif

#if defined(__linux__)
/*
 * Convert a string to its absolute representation based on the total
 * memory of `mem_total`.
 *
 * The string can contain any percentage values, which then return a
 * the value of `mem_amount` in relation to `mem_total`.
 * Alternatively an absolute value can be given, suffixed with an iec
 * symbol.
 *
 */
static uint64_t memory_absolute(const char *mem_amount, const uint64_t mem_total) {
    char *endptr;
    /* A double cannot wrap around, unlike an integer with a large suffix. */
    double amount = (double)strtoull(mem_amount, &endptr, 10);

    while (endptr[0] != '\0' && isspace((unsigned char)endptr[0]))
        endptr++;

    if (strchr(mem_amount, '-') != NULL) {
        fprintf(stderr, "i3status: ignoring negative memory threshold \"%s\"\n", mem_amount);
        return 0;
    }

    switch (endptr[0]) {
        case 'T':
        case 't':
            amount *= BINARY_BASE;
            /* fall-through */
        case 'G':
        case 'g':
            amount *= BINARY_BASE;
            /* fall-through */
        case 'M':
        case 'm':
            amount *= BINARY_BASE;
            /* fall-through */
        case 'K':
        case 'k':
            amount *= BINARY_BASE;
            break;
        case '%':
            amount = (double)mem_total * amount / 100;
            break;
    }

    return amount >= (double)UINT64_MAX ? UINT64_MAX : (uint64_t)amount;
}
#endif

void print_memory(memory_ctx_t *ctx) {
    char *outwalk = ctx->buf;

#if defined(__linux__)
    const char *selected_format = (ctx->format != NULL) ? ctx->format : "";
    const char *output_color = NULL;

    int unread_fields = 6;
    uint64_t ram_total = 0;
    uint64_t ram_free = 0;
    uint64_t ram_available = 0;
    uint64_t ram_buffers = 0;
    uint64_t ram_cached = 0;
    uint64_t ram_shared = 0;

    FILE *file = fopen("/proc/meminfo", "r");
    if (!file) {
        goto error;
    }
    for (char line[128]; fgets(line, sizeof line, file);) {
        if (BEGINS_WITH(line, "MemTotal:")) {
            ram_total = strtoull(line + strlen("MemTotal:"), NULL, 10);
        } else if (BEGINS_WITH(line, "MemFree:")) {
            ram_free = strtoull(line + strlen("MemFree:"), NULL, 10);
        } else if (BEGINS_WITH(line, "MemAvailable:")) {
            ram_available = strtoull(line + strlen("MemAvailable:"), NULL, 10);
        } else if (BEGINS_WITH(line, "Buffers:")) {
            ram_buffers = strtoull(line + strlen("Buffers:"), NULL, 10);
        } else if (BEGINS_WITH(line, "Cached:")) {
            ram_cached = strtoull(line + strlen("Cached:"), NULL, 10);
        } else if (BEGINS_WITH(line, "Shmem:")) {
            ram_shared = strtoull(line + strlen("Shmem:"), NULL, 10);
        } else {
            continue;
        }
        if (--unread_fields == 0) {
            break;
        }
    }
    fclose(file);

    if (unread_fields > 0) {
        goto error;
    }

    // Values are in kB, convert them to B.
    ram_total *= 1024;
    ram_free *= 1024;
    ram_available *= 1024;
    ram_buffers *= 1024;
    ram_cached *= 1024;
    ram_shared *= 1024;

    if (ctx->memory_used_method == NULL)
        die("memory_used_method must not be empty");
    uint64_t ram_used;
    if (BEGINS_WITH(ctx->memory_used_method, "memavailable")) {
        ram_used = ram_total > ram_available ? ram_total - ram_available : 0;
    } else if (BEGINS_WITH(ctx->memory_used_method, "classical")) {
        const uint64_t ram_unused = ram_free + ram_buffers + ram_cached;
        ram_used = ram_total > ram_unused ? ram_total - ram_unused : 0;
    } else {
        die("Unexpected value: memory_used_method = %s", ctx->memory_used_method);
    }

    if (ctx->threshold_degraded) {
        const uint64_t threshold = memory_absolute(ctx->threshold_degraded, ram_total);
        if (ram_available < threshold) {
            output_color = "color_degraded";
        }
    }

    if (ctx->threshold_critical) {
        const uint64_t threshold = memory_absolute(ctx->threshold_critical, ram_total);
        if (ram_available < threshold) {
            output_color = "color_bad";
        }
    }

    if (output_color) {
        START_COLOR(output_color);

        if (ctx->format_degraded)
            selected_format = ctx->format_degraded;
    }

    char string_ram_total[STRING_SIZE];
    char string_ram_used[STRING_SIZE];
    char string_ram_free[STRING_SIZE];
    char string_ram_available[STRING_SIZE];
    char string_ram_shared[STRING_SIZE];
    char string_percentage_free[STRING_SIZE];
    char string_percentage_available[STRING_SIZE];
    char string_percentage_used[STRING_SIZE];
    char string_percentage_shared[STRING_SIZE];

    print_bytes_human(string_ram_total, sizeof(string_ram_total), ram_total, ctx->unit, ctx->decimals);
    print_bytes_human(string_ram_used, sizeof(string_ram_used), ram_used, ctx->unit, ctx->decimals);
    print_bytes_human(string_ram_free, sizeof(string_ram_free), ram_free, ctx->unit, ctx->decimals);
    print_bytes_human(string_ram_available, sizeof(string_ram_available), ram_available, ctx->unit, ctx->decimals);
    print_bytes_human(string_ram_shared, sizeof(string_ram_shared), ram_shared, ctx->unit, ctx->decimals);
    print_percentage(string_percentage_free, percentage_of(ram_free, ram_total));
    print_percentage(string_percentage_available, percentage_of(ram_available, ram_total));
    print_percentage(string_percentage_used, percentage_of(ram_used, ram_total));
    print_percentage(string_percentage_shared, percentage_of(ram_shared, ram_total));

    placeholder_t placeholders[] = {
        {.name = "%total", .value = string_ram_total},
        {.name = "%used", .value = string_ram_used},
        {.name = "%free", .value = string_ram_free},
        {.name = "%available", .value = string_ram_available},
        {.name = "%shared", .value = string_ram_shared},
        {.name = "%percentage_free", .value = string_percentage_free},
        {.name = "%percentage_available", .value = string_percentage_available},
        {.name = "%percentage_used", .value = string_percentage_used},
        {.name = "%percentage_shared", .value = string_percentage_shared}};

    const size_t num = sizeof(placeholders) / sizeof(placeholder_t);
    char *formatted = format_placeholders(selected_format, &placeholders[0], num);
    OUTPUT_FORMATTED;
    free(formatted);

    if (output_color)
        END_COLOR;

    OUTPUT_FULL_TEXT(ctx->buf);

    return;
error:
    OUTPUT_FULL_TEXT("can't read memory");
    fputs("i3status: Cannot read system memory using /proc/meminfo\n", stderr);
#else
    OUTPUT_FULL_TEXT("");
    fputs("i3status: Memory status information is not supported on this system\n", stderr);
#endif
}
