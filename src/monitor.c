#include "watchdog.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int64_t monotonic_ms(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
        return -1;
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int read_stat(pid_t pid, char *buf, size_t cap)
{
    char path[64];
    snprintf(path, sizeof path, "/proc/%jd/stat", (intmax_t)pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    size_t used = 0;
    while (used < cap - 1) {
        ssize_t n = read(fd, buf + used, cap - 1 - used);
        if (n > 0)
            used += (size_t)n;
        else if (n == 0) {
            buf[used] = '\0';
            return close(fd);
        } else if (errno != EINTR) {
            close_fd(&fd);
            return -1;
        }
    }
    close_fd(&fd);
    errno = EOVERFLOW;
    return -1;
}

int read_proc_stat(pid_t pid, struct sample *out)
{
    char buf[4096];
    uint64_t user = 0, system = 0, rss_pages = 0;
    if (read_stat(pid, buf, sizeof buf) < 0)
        return -1;
    char *after_name = strrchr(buf, ')');
    if (after_name == NULL) {
        errno = EINVAL;
        return -1;
    }
    char *rest = NULL;
    char *token = strtok_r(after_name + 1, " \n", &rest);
    for (int field = 3; field <= 24; ++field) {
        if (token == NULL) {
            errno = EINVAL;
            return -1;
        }
        if (field == 14 || field == 15 || field == 24) {
            errno = 0;
            char *end = NULL;
            uintmax_t value = strtoumax(token, &end, 10);
            if (errno || end == token || *end || *token == '-' || value > UINT64_MAX) {
                errno = EINVAL;
                return -1;
            }
            if (field == 14)
                user = (uint64_t)value;
            else if (field == 15)
                system = (uint64_t)value;
            else
                rss_pages = (uint64_t)value;
        }
        token = strtok_r(NULL, " \n", &rest);
    }
    long page_size = sysconf(_SC_PAGESIZE);
    int64_t now = monotonic_ms();
    if (now < 0)
        return -1;
    if (page_size <= 0 || rss_pages > UINT64_MAX / (uint64_t)page_size ||
        user > UINT64_MAX - system) {
        errno = EOVERFLOW;
        return -1;
    }
    *out = (struct sample){ user + system, rss_pages * (uint64_t)page_size, now };
    return 0;
}

int calc_cpu_pct(const struct sample *prev, const struct sample *cur, long clk_tck,
                 double *pct)
{
    if (!prev || cur->time_ms <= prev->time_ms || cur->cpu_ticks < prev->cpu_ticks ||
        clk_tck <= 0)
        return 1;
    *pct = (double)(cur->cpu_ticks - prev->cpu_ticks) / (double)clk_tck /
           ((double)(cur->time_ms - prev->time_ms) / 1000.0) * 100.0;
    return 0;
}

bool rss_over_limit(uint64_t rss_bytes)
{
    return rss_bytes > RSS_LIMIT_BYTES;
}
