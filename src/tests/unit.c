#include "watchdog.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

ssize_t __real_write(int fd, const void *buf, size_t len);
int __real_renameat(int old_dir, const char *old, int new_dir, const char *new_name);
static int write_step;
static int inject_rename;

ssize_t __wrap_write(int fd, const void *buf, size_t len)
{
    if (write_step == 1) {
        ++write_step;
        return __real_write(fd, buf, len > 2 ? 2 : len);
    }
    if (write_step == 2) {
        write_step = 0;
        errno = EINTR;
        return -1;
    }
    return __real_write(fd, buf, len);
}

int __wrap_renameat(int old_dir, const char *old, int new_dir, const char *new_name)
{
    if (inject_rename && !strcmp(new_name, "crash-report.txt")) {
        errno = EACCES;
        return -1;
    }
    return __real_renameat(old_dir, old, new_dir, new_name);
}

static void check_boundaries(void)
{
    for (int last = 60000; last <= 61000; last += 1000) {
        struct policy p = {0};
        struct failure f = {0};
        assert(record_failure(&p, &f) == RESTART);
        f.time_ms = 30000;
        assert(record_failure(&p, &f) == RESTART);
        f.time_ms = last;
        assert(record_failure(&p, &f) == (last == 60000 ? BLOCK : RESTART));
        assert(p.count == (last == 60000 ? 3u : 2u));
    }
    assert(!rss_over_limit(RSS_LIMIT_BYTES));
    assert(rss_over_limit(RSS_LIMIT_BYTES + 1u));
}

static void check_io(int dir)
{
    int fds[2];
    char bytes[8];
    assert(pipe(fds) == 0);
    write_step = 1;
    assert(write_all(fds[1], "abcde", 5) == 0 && write_step == 0);
    assert(close(fds[1]) == 0);
    assert(read(fds[0], bytes, sizeof bytes) == 5 && !memcmp(bytes, "abcde", 5));
    assert(close(fds[0]) == 0);

    int original = openat(dir, "crash-report.txt", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    assert(original >= 0);
    assert(write_all(original, "previous", 8) == 0 && close(original) == 0);
    struct policy p = {0};
    inject_rename = 1;
    assert(write_crash_report(dir, &p, "fixture") == -1 && errno == EACCES);
    original = openat(dir, "crash-report.txt", O_RDONLY);
    assert(original >= 0 && read(original, bytes, sizeof bytes) == 8);
    assert(!memcmp(bytes, "previous", 8) && close(original) == 0);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    if (!strcmp(argv[1], "boundaries")) {
        check_boundaries();
    } else {
        int dir = open(argv[1], O_DIRECTORY | O_RDONLY);
        assert(dir >= 0);
        check_io(dir);
        assert(close(dir) == 0);
    }
    puts("ok");
    return 0;
}
