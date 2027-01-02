// vim:ts=4:sw=4:expandtab
#include <config.h>
#include <sys/types.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <glob.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/stat.h>

#include "i3status.h"

#define exit_if_null(pointer, ...) \
    {                              \
        if (pointer == NULL)       \
            die(__VA_ARGS__);      \
    }

/*
 * Reads up to (size - 1) bytes from filename into the destination buffer and
 * NUL-terminates it. Returns the number of bytes, or -1 on failure. The
 * destination is left untouched if nothing could be read at all, and is empty
 * if reading failed later.
 *
 */
ssize_t slurp_len(const char *filename, char *destination, int size) {
    /* We need at least one byte for the trailing 0 byte */
    if (size < 1)
        return -1;

    /* O_NONBLOCK: a FIFO without a writer must not stall the whole bar. */
    const int fd = open(filename, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
    if (fd == -1)
        return -1;

    ssize_t used = 0;
    while (used < size - 1) {
        const ssize_t n = read(fd, destination + used, size - 1 - used);
        if (n > 0) {
            used += n;
        } else if (n == 0) {
            break;
        } else if (errno != EINTR) {
            if (used > 0)
                destination[0] = '\0';
            used = -1;
            break;
        }
    }
    if (used >= 0)
        destination[used] = '\0';
    (void)close(fd);

    return used;
}

/*
 * Like slurp_len(), for callers which do not need the length.
 */
bool slurp(const char *filename, char *destination, int size) {
    return slurp_len(filename, destination, size) >= 0;
}

/*
 * Returns how many of the first 'len' bytes of 'str' can be kept without
 * ending in the middle of a UTF-8 character.
 */
size_t utf8_truncate_len(const char *str, size_t len) {
    size_t start = len;
    /* Step back over continuation bytes to the last lead byte. */
    while (start > 0 && len - start < 3 && ((unsigned char)str[start - 1] & 0xC0) == 0x80)
        start--;
    if (start == 0)
        return len;

    const unsigned char lead = (unsigned char)str[start - 1];
    const size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3
                                       : lead >= 0xC0   ? 2
                                                        : 1;
    return (len - (start - 1) < need) ? start - 1 : len;
}

/*
 * Exits unless 'format', which comes from the configuration, is safe to pass to
 * printf() with arguments of the given types: 'f' for double, 'd' for int and
 * 's' for a string. It may use fewer arguments than there are.
 */
const char *check_printf_format(const char *option, const char *format, const char *types) {
    const char *walk = format;
    while (walk != NULL && (walk = strchr(walk, '%')) != NULL) {
        walk++;
        if (*walk == '%') {
            walk++;
            continue;
        }
        walk += strspn(walk, "-+ #0'");
        const size_t width = strspn(walk, "0123456789");
        walk += width;
        size_t precision = 0;
        if (*walk == '.') {
            walk++;
            precision = strspn(walk, "0123456789");
            walk += precision;
        }

        const char *allowed = *types == 'f' ? "fFeEgGaA" : *types == 'd' ? "diouxXc"
                                                       : *types == 's'   ? "s"
                                                                         : "";
        if (width > 3 || precision > 3 || *walk == '\0' || strchr(allowed, *walk) == NULL)
            die("i3status: invalid %s: \"%s\"\n", option, format);
        types++;
        walk++;
    }
    return format;
}

/*
 * This function resolves ~ in pathnames.
 * It may resolve wildcards in the first part of the path, but if no match
 * or multiple matches are found, it just returns a copy of path as given.
 *
 */
char *resolve_tilde(const char *path) {
    glob_t globbuf;
    char *head, *result = NULL;
    const char *tail;

    if (path == NULL)
        return NULL;

    memset(&globbuf, 0, sizeof(globbuf));

    tail = strchr(path, '/');
    head = strndup(path, tail ? (size_t)(tail - path) : strlen(path));
    if (head == NULL)
        die("Error: out of memory (strndup())\n");

    int res = glob(head, GLOB_TILDE, NULL, &globbuf);
    free(head);

    /* no match, an error, or many wildcard matches: keep the path as given */
    if (res != 0 || globbuf.gl_pathc != 1) {
        result = sstrdup(path);
    } else {
        head = globbuf.gl_pathv[0];
        result = scalloc(strlen(head) + (tail ? strlen(tail) : 0) + 1);
        strcpy(result, head);
        if (tail) {
            strcat(result, tail);
        }
    }
    globfree(&globbuf);

    return result;
}

char *sstrdup(const char *str) {
    if (str == NULL) {
        return NULL;
    }
    char *result = strdup(str);
    exit_if_null(result, "Error: out of memory (strdup())\n");
    return result;
}

void *scalloc(size_t size) {
    void *result = calloc(size, 1);
    exit_if_null(result, "Error: out of memory (calloc(%zu))\n", size);
    return result;
}

/*
 * Skip the given character for exactly 'amount' times, returns
 * a pointer to the first non-'character' character in 'input'.
 *
 */
char *skip_character(char *input, char character, int amount) {
    char *walk;
    if (input == NULL)
        return NULL;
    size_t len = strlen(input);
    int blanks = 0;

    for (walk = input; ((size_t)(walk - input) < len) && (blanks < amount); walk++)
        if (*walk == character)
            blanks++;

    return (walk == input ? walk : walk - 1);
}

/*
 * Write errormessage to statusbar and exit
 *
 */
void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    (void)vfprintf(stderr, fmt, ap);
    va_end(ap);

    exit(EXIT_FAILURE);
}
