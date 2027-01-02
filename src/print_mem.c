// vim:ts=4:sw=4:expandtab
#include <config.h>
#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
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
 * Converts a threshold to bytes. Accepted are a number, optionally with a
 * decimal point, followed by nothing (bytes), a percent sign (of 'mem_total')
 * or an iec symbol such as K, MiB or GB. Returns false for anything else.
 * The decimal point is not locale dependent.
 */
bool parse_memory_threshold(const char *str, uint64_t mem_total, uint64_t *result) {
    static const char digits[] = "0123456789";
    const char *walk = str + strspn(str, " \t");

    size_t len = strspn(walk, digits);
    if (len == 0)
        return false;

    /* A double cannot wrap around, unlike an integer with a large suffix. */
    double amount = 0;
    for (; len > 0; len--)
        amount = amount * 10 + (*walk++ - '0');
    if (*walk == '.') {
        walk++;
        double scale = 1;
        for (len = strspn(walk, digits); len > 0; len--)
            amount += (*walk++ - '0') * (scale /= 10);
    }
    walk += strspn(walk, " \t");

    static const char symbols[] = "KMGT";
    const char *symbol = (*walk != '\0') ? strchr(symbols, toupper((unsigned char)*walk)) : NULL;
    if (*walk == '%') {
        amount = (double)mem_total * amount / 100;
        walk++;
    } else if (symbol != NULL) {
        for (ptrdiff_t i = 0; i <= symbol - symbols; i++)
            amount *= BINARY_BASE;
        walk++;
        if (*walk == 'i' || *walk == 'I')
            walk++;
        if (*walk == 'b' || *walk == 'B')
            walk++;
    } else if (*walk == 'b' || *walk == 'B') {
        walk++;
    }
    if (walk[strspn(walk, " \t")] != '\0')
        return false;

    *result = amount >= (double)UINT64_MAX ? UINT64_MAX : (uint64_t)amount;
    return true;
}

/*
 * Reads the values (converted to bytes) from a file in the format of
 * /proc/meminfo. Returns false if one is missing or malformed.
 */
bool read_meminfo(FILE *file, struct meminfo *info) {
    const struct {
        const char *name;
        uint64_t *value;
    } fields[] = {
        {"MemTotal:", &info->total},
        {"MemFree:", &info->free},
        {"MemAvailable:", &info->available},
        {"Buffers:", &info->buffers},
        {"Cached:", &info->cached},
        {"Shmem:", &info->shared},
    };
    const unsigned int all = (1U << (sizeof(fields) / sizeof(fields[0]))) - 1;
    unsigned int found = 0;

    for (char line[128]; found != all && fgets(line, sizeof line, file);) {
        for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
            if (!BEGINS_WITH(line, fields[i].name))
                continue;
            const char *walk = line + strlen(fields[i].name);
            walk += strspn(walk, " \t");
            /* strtoull() would silently accept a sign or an empty value. */
            if (!isdigit((unsigned char)*walk))
                return false;
            char *end;
            errno = 0;
            const unsigned long long kib = strtoull(walk, &end, 10);
            if (errno != 0 || kib > UINT64_MAX / 1024 || (*end != ' ' && *end != '\n'))
                return false;
            *fields[i].value = (uint64_t)kib * 1024;
            found |= 1U << i;
        }
    }
    return found == all && info->total > 0;
}

/* Subtracts without wrapping around below zero. */
static uint64_t minus(uint64_t a, uint64_t b) {
    return a > b ? a - b : 0;
}
#endif

void print_memory(memory_ctx_t *ctx) {
    char *outwalk = ctx->buf;

#if defined(__linux__)
    const char *selected_format = (ctx->format != NULL) ? ctx->format : "";
    const char *output_color = NULL;

    struct meminfo info = {0};
    FILE *file = fopen("/proc/meminfo", "r");
    if (!file) {
        goto error;
    }
    const bool valid = read_meminfo(file, &info);
    fclose(file);
    if (!valid) {
        goto error;
    }
    const uint64_t ram_total = info.total;
    const uint64_t ram_free = info.free;
    const uint64_t ram_available = info.available;
    const uint64_t ram_shared = info.shared;

    if (ctx->memory_used_method == NULL)
        die("memory_used_method must not be empty");
    uint64_t ram_used;
    if (BEGINS_WITH(ctx->memory_used_method, "memavailable")) {
        ram_used = minus(ram_total, ram_available);
    } else if (BEGINS_WITH(ctx->memory_used_method, "classical")) {
        ram_used = minus(minus(minus(ram_total, ram_free), info.buffers), info.cached);
    } else {
        die("Unexpected value: memory_used_method = %s", ctx->memory_used_method);
    }

    uint64_t degraded;
    if (ctx->threshold_degraded && parse_memory_threshold(ctx->threshold_degraded, ram_total, &degraded)) {
        if (ram_available < degraded) {
            output_color = "color_degraded";
        }
    }

    uint64_t critical;
    if (ctx->threshold_critical && parse_memory_threshold(ctx->threshold_critical, ram_total, &critical)) {
        if (ram_available < critical) {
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
