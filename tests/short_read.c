/* Preloaded to make every read() return one byte at most, with an interrupted
 * call before each one, as the kernel is allowed to do. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <sys/syscall.h>
#include <unistd.h>

ssize_t read(int fd, void *buf, size_t count) {
    static int interrupt = 0;
    interrupt = !interrupt;
    if (interrupt) {
        errno = EINTR;
        return -1;
    }
    return syscall(SYS_read, fd, buf, count > 0 ? 1 : 0);
}
