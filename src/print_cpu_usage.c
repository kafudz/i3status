// vim:ts=4:sw=4:expandtab
#include <config.h>
#if defined(__linux__)
#include <sys/sysinfo.h>
#endif
#include <ctype.h>
#include <stdlib.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <yajl/yajl_gen.h>
#include <yajl/yajl_version.h>
#include <errno.h>

#if defined(__FreeBSD__) || defined(__OpenBSD__)
#include <sys/param.h>
#include <sys/types.h>
#include <sys/sysctl.h>
#if defined(__OpenBSD__)
#include <sys/sched.h>
#else
#include <sys/dkstat.h>
#endif
#endif

#if defined(__DragonFly__)
#include <sys/param.h>
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/resource.h>
#endif

#if defined(__NetBSD__)
#include <sys/param.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <sys/sched.h>
#endif

#include "i3status.h"

struct cpu_usage {
#if defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)
    long user;
    long nice;
    long system;
    long idle;
#if defined(__OpenBSD__)
    long spin;
#endif
    long total;
#else
    /* The counters in /proc/stat are unsigned long values that keep growing
     * for as long as the machine is up, and they get summed over all CPUs.
     * That overflows a plain int after a couple of weeks of uptime. */
    long long user;
    long long nice;
    long long system;
    long long idle;
    long long total;
    /* Whether /proc/stat had a line for this CPU. Offline CPUs have none. */
    bool present;
#endif
};

#if defined(__linux__)
/* Upper bounds which no real system reaches. They keep the array size and the
 * sums over all CPUs from overflowing on malformed input. */
#define MAX_CPUS 65536
#define MAX_TICKS (1LL << 43)

/* Number of entries in prev_cpus and curr_cpus. */
static int cpu_count = 0;
static struct cpu_usage *prev_cpus = NULL;
static struct cpu_usage *curr_cpus = NULL;
static bool have_sample = false;
#else
static struct cpu_usage prev_all;
#endif

#if defined(__linux__)
/* Grows both arrays to hold at least 'count' CPUs. They never shrink, so the
 * values of the previous sample survive CPU hotplug. */
static void reserve_cpus(int count) {
    if (count <= cpu_count)
        return;

    struct cpu_usage *prev = realloc(prev_cpus, count * sizeof(struct cpu_usage));
    struct cpu_usage *curr = realloc(curr_cpus, count * sizeof(struct cpu_usage));
    if (prev == NULL || curr == NULL)
        die("Error: out of memory (realloc())\n");

    memset(prev + cpu_count, 0, (count - cpu_count) * sizeof(struct cpu_usage));
    memset(curr + cpu_count, 0, (count - cpu_count) * sizeof(struct cpu_usage));
    prev_cpus = prev;
    curr_cpus = curr;
    cpu_count = count;
}

static bool valid_ticks(long long ticks) {
    return ticks >= 0 && ticks <= MAX_TICKS;
}

/* Fills curr_cpus from the file at 'path'. Returns false if it cannot be read
 * or is malformed. */
static bool read_proc_stat(const char *path) {
    FILE *f = fopen(path, "r");
    if (f == NULL) {
        fprintf(stderr, "i3status: open %s: %s\n", path, strerror(errno));
        return false;
    }

    char line[4096];
    int found = 0;
    bool ok = false;

    /* The first line holds the aggregate over all CPUs, which we compute
     * ourselves. */
    if (fgets(line, sizeof(line), f) == NULL || !BEGINS_WITH(line, "cpu "))
        goto out;

    memset(curr_cpus, 0, cpu_count * sizeof(struct cpu_usage));

    /* One line per online CPU follows. The numbers can have gaps. */
    while (fgets(line, sizeof(line), f) != NULL && BEGINS_WITH(line, "cpu")) {
        int idx;
        /* Kernels older than 2.6.11 report fewer than eight counters, so only
         * the first four are required. guest time is not read because it is
         * already part of user time. */
        long long user, nice, system, idle;
        long long iowait = 0, irq = 0, softirq = 0, steal = 0;
        if (!isdigit((unsigned char)line[3]) ||
            sscanf(line, "cpu%d %lld %lld %lld %lld %lld %lld %lld %lld", &idx, &user, &nice, &system, &idle,
                   &iowait, &irq, &softirq, &steal) < 5 ||
            idx < 0 || idx >= MAX_CPUS ||
            !valid_ticks(user) || !valid_ticks(nice) || !valid_ticks(system) || !valid_ticks(idle) ||
            !valid_ticks(iowait) || !valid_ticks(irq) || !valid_ticks(softirq) || !valid_ticks(steal))
            goto out;

        reserve_cpus(idx + 1);
        curr_cpus[idx].user = user;
        curr_cpus[idx].nice = nice;
        curr_cpus[idx].system = system;
        /* Waiting for I/O is idle time. Stolen time counts as busy, since it
         * was not available to this system. */
        curr_cpus[idx].idle = idle + iowait;
        curr_cpus[idx].total = user + nice + system + idle + iowait + irq + softirq + steal;
        curr_cpus[idx].present = true;
        found++;
    }
    ok = (found > 0 && !ferror(f));

out:
    fclose(f);
    return ok;
}

/* Ticks which passed on one CPU since the previous sample. Both are zero if
 * there is nothing valid to compare against: the CPU is offline, has just come
 * online or its counters went backwards. */
static void cpu_delta(int idx, long long *idle, long long *total) {
    const struct cpu_usage *curr = &curr_cpus[idx];
    const struct cpu_usage *prev = &prev_cpus[idx];
    *idle = 0;
    *total = 0;

    /* The very first sample is compared against zero, i.e. since boot. */
    if (!curr->present || (have_sample && !prev->present) || curr->total < prev->total)
        return;

    *total = curr->total - prev->total;
    *idle = curr->idle - prev->idle;
    /* The idle counter alone can step backwards slightly. */
    if (*idle < 0)
        *idle = 0;
    if (*idle > *total)
        *idle = *total;
}
#endif

/* Rounded percentage of non-idle time, always within 0 to 100. */
static int usage_percent(long long idle, long long total) {
    if (total <= 0 || idle >= total)
        return 0;
    if (idle < 0)
        idle = 0;
    return (int)(100.0 * (double)(total - idle) / (double)total + 0.5);
}

/* Append a single character without ever leaving the output buffer. */
static char *append_char(char *outwalk, char *buf, size_t buflen, char c) {
    if ((size_t)(outwalk - buf) + 1 >= buflen)
        return outwalk;
    *outwalk++ = c;
    *outwalk = '\0';
    return outwalk;
}

/* snprintf() into the remaining output buffer, clamping the returned length
 * when the formatted text was truncated. */
static char *append_format(char *outwalk, char *buf, size_t buflen, const char *format, ...) {
    if (outwalk >= buf + buflen)
        return outwalk;

    const size_t avail = (size_t)(buf + buflen - outwalk);
    va_list ap;
    va_start(ap, format);
    const int n = vsnprintf(outwalk, avail, format, ap);
    va_end(ap);
    if (n < 0)
        return outwalk;

    size_t written = (size_t)n;
    if (written >= avail)
        written = avail - 1;
    return outwalk + written;
}

/*
 * Reads the CPU utilization from /proc/stat and returns the usage as a
 * percentage.
 *
 */
void print_cpu_usage(cpu_usage_ctx_t *ctx) {
    const char *selected_format = (ctx->format != NULL) ? ctx->format : "";
    const char *walk;
    char *outwalk = ctx->buf;
    int diff_usage;
    bool colorful_output = false;

#if defined(__linux__)

    const int configured = get_nprocs_conf();
    if (configured <= 0 || ctx->path == NULL)
        goto error;
    reserve_cpus(configured < MAX_CPUS ? configured : MAX_CPUS);
    if (!read_proc_stat(ctx->path))
        goto error;

    long long all_idle = 0, all_total = 0;
    for (int cpu_idx = 0; cpu_idx < cpu_count; cpu_idx++) {
        long long idle, total;
        cpu_delta(cpu_idx, &idle, &total);
        all_idle += idle;
        all_total += total;
    }
    diff_usage = usage_percent(all_idle, all_total);
#elif defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)

    struct cpu_usage curr_all;
    memset(&curr_all, 0, sizeof(curr_all));

#if defined(__FreeBSD__) || defined(__DragonFly__) || defined(__NetBSD__)
    size_t size;
    long cp_time[CPUSTATES];
    size = sizeof cp_time;
    if (sysctlbyname("kern.cp_time", &cp_time, &size, NULL, 0) < 0)
        goto error;
#else
    /* This information is taken from the boot cpu, any other cpus are currently ignored. */
    long cp_time[CPUSTATES];
    int mib[2];
    size_t size = sizeof(cp_time);

    mib[0] = CTL_KERN;
    mib[1] = KERN_CPTIME;

    if (sysctl(mib, 2, cp_time, &size, NULL, 0))
        goto error;
#endif

    curr_all.user = cp_time[CP_USER];
    curr_all.nice = cp_time[CP_NICE];
    curr_all.system = cp_time[CP_SYS];
#if defined(__DragonFly__)
    curr_all.system += cp_time[CP_INTR];
#endif
    curr_all.idle = cp_time[CP_IDLE];
#if defined(__OpenBSD__)
    curr_all.spin = cp_time[CP_SPIN];
    curr_all.total = curr_all.user + curr_all.nice + curr_all.system + curr_all.idle + curr_all.spin;
#else
    curr_all.total = curr_all.user + curr_all.nice + curr_all.system + curr_all.idle;
#endif
    diff_usage = usage_percent((long long)curr_all.idle - prev_all.idle, (long long)curr_all.total - prev_all.total);
    prev_all = curr_all;
#else
    goto error;
#endif

    if (diff_usage >= ctx->max_threshold) {
        START_COLOR("color_bad");
        colorful_output = true;
        if (ctx->format_above_threshold != NULL)
            selected_format = ctx->format_above_threshold;
    } else if (diff_usage >= ctx->degraded_threshold) {
        START_COLOR("color_degraded");
        colorful_output = true;
        if (ctx->format_above_degraded_threshold != NULL)
            selected_format = ctx->format_above_degraded_threshold;
    }

    for (walk = selected_format; *walk != '\0'; walk++) {
        if (*walk != '%') {
            outwalk = append_char(outwalk, ctx->buf, ctx->buflen, *walk);

        } else if (BEGINS_WITH(walk + 1, "usage")) {
            outwalk = append_format(outwalk, ctx->buf, ctx->buflen, "%02d%s", diff_usage, pct_mark);
            walk += strlen("usage");
        }
#if defined(__linux__)
        else if (BEGINS_WITH(walk + 1, "cpu")) {
            int number = -1;
            int length = strlen("cpu");
            sscanf(walk + 1, "cpu%d%n", &number, &length);
            if (number < 0) {
                /* Not a number at all (-1), or a negative one: either way it
                 * must never be used as an index. */
                fprintf(stderr, "i3status: provided CPU number cannot be parsed\n");
            } else if (number >= cpu_count) {
                fprintf(stderr, "i3status: provided CPU number '%d' above detected number of CPU %d\n", number, cpu_count);
            } else {
                long long idle, total;
                cpu_delta(number, &idle, &total);
                outwalk = append_format(outwalk, ctx->buf, ctx->buflen, "%02d%s", usage_percent(idle, total), pct_mark);
            }
            walk += length;
        }
#endif
        else {
            outwalk = append_char(outwalk, ctx->buf, ctx->buflen, '%');
        }
    }

#if defined(__linux__)
    struct cpu_usage *temp_cpus = prev_cpus;
    prev_cpus = curr_cpus;
    curr_cpus = temp_cpus;
    have_sample = true;
#endif

    if (colorful_output)
        END_COLOR;

    OUTPUT_FULL_TEXT(ctx->buf);
    return;
error:
    OUTPUT_FULL_TEXT("cant read cpu usage");
    (void)fputs("i3status: Cannot read CPU usage\n", stderr);
}
