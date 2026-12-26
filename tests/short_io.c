/* Linked only into the Lab 3 short-I/O test binaries via GNU ld --wrap. */
#include <unistd.h>

ssize_t __real_read(int fd, void *buf, size_t count);
ssize_t __real_write(int fd, const void *buf, size_t count);

ssize_t __wrap_read(int fd, void *buf, size_t count) {
    return __real_read(fd, buf, count > 31 ? 31 : count);
}

ssize_t __wrap_write(int fd, const void *buf, size_t count) {
    return __real_write(fd, buf, count > 17 ? 17 : count);
}
