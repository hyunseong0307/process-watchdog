#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int steady(void)
{
    char c;
    if (read(STDIN_FILENO, &c, 1) != 0)
        return 9;
    puts("worker stdout: start, stdin EOF");
    fprintf(stderr, "worker stderr: ready\n");
    fflush(stdout);
    for (int step = 0; step < 5; ++step) {
        struct timespec sleep_for = { .tv_sec = 1 };
        while (nanosleep(&sleep_for, &sleep_for) < 0 && errno == EINTR)
            ;
    }
    puts("worker stdout: complete");
    return 0;
}

static int once(const char *marker, int with_memory)
{
    int fd = open(marker, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0)
        return errno == EEXIST ? steady() : 9;
    if (close(fd) < 0)
        return 9;
    if (!with_memory) {
        fputs("worker: first attempt failed\n", stderr);
        return 7;
    }

    size_t length = 192u * 1024 * 1024;
    long page = sysconf(_SC_PAGESIZE);
    volatile unsigned char *mem = malloc(length);
    if (!mem || page <= 0) {
        free((void *)mem);
        return 9;
    }
    for (size_t i = 0; i < length; i += (size_t)page)
        mem[i] = 1;
    fputs("worker: 192 MiB resident, waiting for termination\n", stderr);
    for (;;)
        pause();
}

static int spam(size_t total)
{
    unsigned char buf[8192];
    for (size_t offset = 0; offset < total;) {
        size_t bytes = total - offset;
        if (bytes > sizeof buf)
            bytes = sizeof buf;
        for (size_t i = 0; i < bytes; ++i)
            buf[i] = (unsigned char)((offset + i) % 251);
        size_t done = 0;
        while (done < bytes) {
            ssize_t written = write(STDOUT_FILENO, buf + done, bytes - done);
            if (written > 0)
                done += (size_t)written;
            else if (written == 0 || errno != EINTR)
                return 9;
        }
        offset += bytes;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "steady"))
        return steady();
    if (argc == 3 && !strcmp(argv[1], "fail-once"))
        return once(argv[2], 0);
    if (argc == 3 && !strcmp(argv[1], "mem-once"))
        return once(argv[2], 1);
    if (argc == 2 && !strcmp(argv[1], "raise-term")) {
        raise(SIGTERM);
        return 9;
    }
    if (argc == 2 && !strcmp(argv[1], "quiet")) {
        if (close(STDOUT_FILENO) < 0 || close(STDERR_FILENO) < 0)
            return 9;
        for (;;)
            pause();
    }
    if (argc == 2 && !strcmp(argv[1], "stubborn")) {
        struct sigaction action = { .sa_handler = SIG_IGN };
        sigemptyset(&action.sa_mask);
        if (sigaction(SIGTERM, &action, NULL) < 0)
            return 9;
        fputs("worker stubborn: ready\n", stderr);
        for (;;)
            pause();
    }
    if (argc == 3 && (!strcmp(argv[1], "crash") || !strcmp(argv[1], "spam"))) {
        char *end;
        errno = 0;
        unsigned long n = strtoul(argv[2], &end, 10);
        if (errno || end == argv[2] || *end || argv[2][0] == '-')
            return 9;
        if (!strcmp(argv[1], "spam"))
            return n <= SIZE_MAX ? spam((size_t)n) : 9;
        return n <= 255 ? (int)n : 9;
    }
    fputs("usage: worker steady | fail-once MARKER | mem-once MARKER | "
          "crash CODE | stubborn | quiet | raise-term | spam BYTES\n", stderr);
    return 9;
}
