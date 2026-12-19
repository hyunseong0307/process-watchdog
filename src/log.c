#include "watchdog.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

int open_regular(int dir_fd, const char *name, int flags)
{
    int fd = openat(dir_fd, name, flags | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (fd < 0)
        return -1;
    struct stat st;
    if (fstat(fd, &st) < 0) {
        close_fd(&fd);
        return -1;
    }
    if (!S_ISREG(st.st_mode)) {
        errno = EINVAL;
        close_fd(&fd);
        return -1;
    }
    return fd;
}

int open_rotating_log(struct rotating_log *log)
{
    struct stat st;
    int fd = open_regular(log->dir_fd, log->name, O_WRONLY | O_CREAT | O_APPEND);
    if (fd < 0)
        return -1;
    if (fstat(fd, &st) < 0) {
        close_fd(&fd);
        return -1;
    }
    log->fd = fd;
    log->size = st.st_size >= MIB ? MIB : (size_t)st.st_size;
    return 0;
}

int write_all(int fd, const void *buf, size_t len)
{
    const char *bytes = buf;
    while (len) {
        ssize_t n = write(fd, bytes, len);
        if (n > 0) {
            bytes += n;
            len -= (size_t)n;
        } else if (n == 0) {
            errno = EIO;
            return -1;
        } else if (errno != EINTR) {
            return -1;
        }
    }
    return 0;
}

static int rotate_log(struct rotating_log *log)
{
    char previous[64], older[64];
    snprintf(previous, sizeof previous, "%s.1", log->name);
    snprintf(older, sizeof older, "%s.2", log->name);

    int fd = log->fd;
    log->fd = -1;
    if (close(fd) < 0)
        return -1;
    if (renameat(log->dir_fd, previous, log->dir_fd, older) < 0 && errno != ENOENT)
        return -1;
    if (renameat(log->dir_fd, log->name, log->dir_fd, previous) < 0)
        return -1;
    return open_rotating_log(log);
}

int write_rotating_log(struct rotating_log *log, const void *buf, size_t len)
{
    const char *bytes = buf;
    while (len) {
        if (log->size >= MIB && rotate_log(log) < 0)
            return -1;
        size_t room = MIB - log->size;
        size_t chunk = len < room ? len : room;
        if (write_all(log->fd, bytes, chunk) < 0)
            return -1;
        bytes += chunk;
        log->size += chunk;
        len -= chunk;
    }
    return 0;
}

int drain_child_output(int fd, struct rotating_log *log)
{
    char buf[8192];
    /* Read at most 64 KiB before checking timers again. */
    for (size_t i = 0; i < 8;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n > 0) {
            ++i;
            if (write_rotating_log(log, buf, (size_t)n) < 0)
                return -1;
        } else if (n == 0) {
            return 1;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;
        } else if (errno != EINTR) {
            return -1;
        }
    }
    return 0;
}

int write_crash_report(int dir_fd, const struct policy *p, const char *started_at)
{
    char tmp[96], line[256];
    int fd = -1;
    for (unsigned attempt = 0; attempt < 100 && fd < 0; ++attempt) {
        snprintf(tmp, sizeof tmp, ".crash-report.%jd.%u.tmp", (intmax_t)getpid(), attempt);
        fd = open_regular(dir_fd, tmp, O_WRONLY | O_CREAT | O_EXCL);
        if (fd < 0 && errno != EEXIST)
            return -1;
    }
    if (fd < 0)
        return -1;

    int n = snprintf(line, sizeof line, "Process Watchdog crash report\n"
                     "run_started=%s\nwindow_s=%d threshold=%d failures=%zu\n",
                     started_at, FAILURE_WINDOW_MS / 1000, FAILURE_LIMIT, p->count);
    if (n < 0 || (size_t)n >= sizeof line || write_all(fd, line, (size_t)n) < 0)
        goto failed;
    for (size_t i = 0; i < p->count; ++i) {
        const struct failure *event = &p->events[i];
        n = snprintf(line, sizeof line, "time=%s pid=%jd cause=%s code=%d\n",
                     event->wall_time, (intmax_t)event->pid,
                     cause_name(event->result.cause), event->result.code);
        if (n < 0 || (size_t)n >= sizeof line || write_all(fd, line, (size_t)n) < 0)
            goto failed;
    }

    int sync_result;
    do {
        sync_result = fsync(fd);
    } while (sync_result < 0 && errno == EINTR);
    if (sync_result < 0)
        goto failed;
    int result = close(fd);
    fd = -1;
    if (result == 0 && renameat(dir_fd, tmp, dir_fd, "crash-report.txt") == 0)
        return 0;

failed:
    {
        int saved = errno;
        close_fd(&fd);
        (void)unlinkat(dir_fd, tmp, 0);
        errno = saved;
        return -1;
    }
}
