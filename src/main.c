#include "watchdog.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile sig_atomic_t stop_signal;
static volatile sig_atomic_t signal_write_fd = -1;

struct run {
    struct config config;
    struct rotating_log events, output;
    struct policy policy;
    char started_at[32];
    unsigned long attempts;
    long clk_tck;
    int signal_fd;
};

static void remember_signal(int sig)
{
    int saved = errno;
    if (sig != SIGCHLD && !stop_signal)
        stop_signal = sig;

    if (signal_write_fd >= 0) {
        const char byte = 1;
        ssize_t written;
        do {
            written = write((int)signal_write_fd, &byte, sizeof byte);
        } while (written < 0 && errno == EINTR);
        /* A full pipe already has a wakeup pending. */
    }
    errno = saved;
}

int install_signal_handlers(int write_fd)
{
    struct sigaction action = { .sa_handler = remember_signal };
    sigemptyset(&action.sa_mask);
    sigaddset(&action.sa_mask, SIGINT);
    sigaddset(&action.sa_mask, SIGTERM);
    sigaddset(&action.sa_mask, SIGCHLD);
    signal_write_fd = write_fd;
    if (sigaction(SIGINT, &action, NULL) < 0 || sigaction(SIGTERM, &action, NULL) < 0)
        return -1;

    action.sa_flags = SA_NOCLDSTOP;
    if (sigaction(SIGCHLD, &action, NULL) < 0)
        return -1;
    return sigprocmask(SIG_UNBLOCK, &action.sa_mask, NULL);
}

static int read_signal_pipe(struct pollfd *wake)
{
    if (!wake->revents)
        return 0;
    if (wake->revents & (POLLERR | POLLHUP | POLLNVAL)) {
        errno = EIO;
        return -1;
    }
    char bytes[256];
    ssize_t count;
    do {
        count = read(wake->fd, bytes, sizeof bytes);
    } while (count < 0 && errno == EINTR);
    if (count == 0) {
        errno = EPIPE;
        return -1;
    }
    return count < 0 && errno != EAGAIN ? -1 : 0;
}

static int poll_until(struct pollfd *fds, nfds_t count, int64_t deadline)
{
    int timeout = -1;
    if (deadline >= 0) {
        int64_t now = monotonic_ms();
        if (now < 0)
            return -1;
        int64_t remaining = deadline - now;
        if (remaining <= 0)
            timeout = 0;
        else
            timeout = remaining > INT_MAX ? INT_MAX : (int)remaining;
    }
    return poll(fds, count, timeout);
}

int parse_cli(int argc, char **argv, struct config *cfg)
{
    if (argc < 5 || strcmp(argv[1], "--state-dir") || !argv[2][0] ||
        strcmp(argv[3], "--") || !argv[4][0]) {
        errno = EINVAL;
        return -1;
    }
    *cfg = (struct config){ argv[2], &argv[4] };
    return 0;
}

int lock_state_dir(const char *dir, int *dir_fd, int *lock_fd)
{
    if (mkdir(dir, 0700) < 0 && errno != EEXIST)
        return -1;
    *dir_fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (*dir_fd < 0)
        return -1;
    *lock_fd = open_regular(*dir_fd, "watchdog.lock", O_RDWR | O_CREAT);
    if (*lock_fd < 0)
        return -1;

    int status;
    do {
        status = flock(*lock_fd, LOCK_EX | LOCK_NB);
    } while (status < 0 && errno == EINTR && !stop_signal);
    return status < 0 && errno == EWOULDBLOCK ? 1 : status;
}

static int ensure_standard_fds(void)
{
    /* Reserve FDs 0 to 2 before creating pipes. */
    for (int fd = 0; fd <= STDERR_FILENO; ++fd) {
        if (fcntl(fd, F_GETFD) >= 0)
            continue;
        if (errno != EBADF)
            return -1;
        if (open("/dev/null", fd == STDIN_FILENO ? O_RDONLY : O_WRONLY) != fd)
            return -1;
    }
    return 0;
}

static int event(struct run *run, const char *fmt, ...)
{
    char line[768], stamp[32];
    wall_time_now(stamp);
    int offset = snprintf(line, sizeof line, "%s ", stamp);
    if (offset < 0)
        return -1;

    va_list ap;
    va_start(ap, fmt);
    int len = vsnprintf(line + offset, sizeof line - (size_t)offset - 1, fmt, ap);
    va_end(ap);
    if (len < 0 || (size_t)len >= sizeof line - (size_t)offset - 1) {
        errno = EOVERFLOW;
        return -1;
    }
    line[offset + len] = '\n';
    return write_rotating_log(&run->events, line, (size_t)(offset + len + 1));
}

static int read_startup(struct run *run, struct child *child, bool *startup_failed)
{
    struct exec_error error;
    int status = read_exec_status(child, &error);
    if (status < 0)
        return -1;
    if (status != 2)
        return 0;

    *startup_failed = true;
    fprintf(stderr, "watchdog: %s: %s (errno=%d)\n",
            exec_stage_name(error.stage), strerror(error.number), error.number);
    return event(run, "exec_error stage=%s errno=%d", exec_stage_name(error.stage),
                 error.number);
}

static int log_sample(struct run *run, pid_t pid, struct sample *previous,
                      bool *has_sample, bool *over_limit)
{
    struct sample current;
    if (read_proc_stat(pid, &current) < 0) {
        int saved = errno;
        if (saved == ENOENT || saved == ESRCH)
            return 0;
        return event(run, "sample_warning pid=%jd errno=%d", (intmax_t)pid, saved);
    }

    char cpu_text[32] = "N/A";
    double cpu;
    if (calc_cpu_pct(*has_sample ? previous : NULL, &current, run->clk_tck, &cpu) == 0)
        snprintf(cpu_text, sizeof cpu_text, "%.1f", cpu);
    *previous = current;
    *has_sample = true;
    *over_limit = rss_over_limit(current.rss_bytes);
    return event(run, "sample pid=%jd cpu_pct=%s rss_mib=%.2f", (intmax_t)pid,
                 cpu_text, (double)current.rss_bytes / MIB);
}

static int drain_after_exit(struct child *child, struct rotating_log *output)
{
    while (child->output_fd >= 0) {
        int result = drain_child_output(child->output_fd, output);
        if (result < 0)
            return -1;
        if (result == 1)
            break;

        struct pollfd pending = { .fd = child->output_fd, .events = POLLIN };
        int ready = poll(&pending, 1, 0);
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready < 0)
            return -1;
        if (!ready)
            break;
    }
    close_fd(&child->output_fd);
    return 0;
}

static void cleanup_child(struct child *child)
{
    if (child->pid > 0) {
        if (request_child_stop(child, SIGKILL) < 0)
            perror("watchdog: emergency SIGKILL");
        else {
            pid_t result;
            do {
                result = waitpid(child->pid, NULL, 0);
            } while (result < 0 && errno == EINTR);
            if (result < 0 && errno != ECHILD)
                perror("watchdog: emergency waitpid");
        }
        child->pid = 0;
    }
    close_fd(&child->output_fd);
    close_fd(&child->exec_fd);
}

static int monitor_child(struct run *run, struct child *child, struct failure *result)
{
    int64_t now = monotonic_ms();
    if (now < 0)
        return -1;
    int64_t sample_at = now + SAMPLE_MS, kill_at = 0;
    bool memory_stop = false, term_sent = false, kill_sent = false;
    bool has_sample = false, startup_failed = false;
    struct sample previous;
    pid_t pid = child->pid;

    for (;;) {
        int reaped = reap_child(child, &result->result);
        if (reaped < 0)
            return -1;
        if (reaped)
            break;

        now = monotonic_ms();
        if (now < 0)
            return -1;
        if (!term_sent && !stop_signal && child->exec_fd < 0 &&
            !startup_failed && now >= sample_at) {
            if (log_sample(run, pid, &previous, &has_sample, &memory_stop) < 0)
                return -1;
            sample_at = now + SAMPLE_MS;
        }
        if (!term_sent && (stop_signal || memory_stop)) {
            if (request_child_stop(child, SIGTERM) < 0 ||
                event(run, "stop_sent pid=%jd signal=SIGTERM cause=%s", (intmax_t)pid,
                      stop_signal ? "user" : "RSS_LIMIT") < 0)
                return -1;
            term_sent = true;
            kill_at = now + STOP_GRACE_MS;
        }
        if (term_sent && !kill_sent && now >= kill_at) {
            if (request_child_stop(child, SIGKILL) < 0 ||
                event(run, "stop_sent pid=%jd signal=SIGKILL", (intmax_t)pid) < 0)
                return -1;
            kill_sent = true;
        }

        struct pollfd fds[] = {
            { .fd = child->output_fd, .events = POLLIN },
            { .fd = child->exec_fd, .events = POLLIN },
            { .fd = run->signal_fd, .events = POLLIN }
        };
        int64_t deadline = -1;
        if (term_sent && !kill_sent)
            deadline = kill_at;
        else if (!term_sent && child->exec_fd < 0 && !startup_failed)
            deadline = sample_at;

        int ready = poll_until(fds, sizeof fds / sizeof fds[0], deadline);
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready < 0)
            return -1;
        if (read_signal_pipe(&fds[2]) < 0)
            return -1;
        if (stop_signal && !term_sent)
            continue;
        if ((fds[0].revents | fds[1].revents) & POLLNVAL) {
            errno = EBADF;
            return -1;
        }
        if (fds[0].revents) {
            int drained = drain_child_output(child->output_fd, &run->output);
            if (drained < 0)
                return -1;
            if (drained == 1)
                close_fd(&child->output_fd);
        }
        if (fds[1].revents && read_startup(run, child, &startup_failed) < 0)
            return -1;
    }

    result->time_ms = monotonic_ms();
    if (result->time_ms < 0)
        return -1;
    result->pid = pid;
    wall_time_now(result->wall_time);

    /* A child can exit before poll sees the exec result. */
    if (child->exec_fd >= 0 && read_startup(run, child, &startup_failed) < 0)
        return -1;
    if (drain_after_exit(child, &run->output) < 0 ||
        event(run, "reaped pid=%jd cause=%s code=%d", (intmax_t)pid,
              cause_name(result->result.cause), result->result.code) < 0)
        return -1;

    if (memory_stop)
        result->result.cause = RSS_LIMIT;
    return startup_failed ? 1 : 0;
}

static int wait_to_restart(int signal_fd)
{
    int64_t now = monotonic_ms();
    if (now < 0)
        return -1;
    int64_t deadline = now + RESTART_MS;
    while (!stop_signal && now < deadline) {
        struct pollfd wake = { .fd = signal_fd, .events = POLLIN };
        int ready = poll_until(&wake, 1, deadline);
        if (ready < 0 && errno != EINTR)
            return -1;
        if (ready > 0 && read_signal_pipe(&wake) < 0)
            return -1;
        now = monotonic_ms();
        if (now < 0)
            return -1;
    }
    return 0;
}

static int supervise(struct run *run)
{
    while (!stop_signal) {
        struct child child = { .output_fd = -1, .exec_fd = -1 };
        struct failure result;
        if (spawn_child(&run->config, &child) < 0 ||
            event(run, "child_start attempt=%lu pid=%jd", ++run->attempts,
                  (intmax_t)child.pid) < 0) {
            perror("watchdog: start child");
            cleanup_child(&child);
            return 4;
        }
        int monitored = monitor_child(run, &child, &result);
        if (monitored < 0)
            perror("watchdog: monitor child");
        cleanup_child(&child);
        if (monitored != 0)
            return 4;
        if (stop_signal)
            break;
        if (result.result.cause == EXIT_CODE && !result.result.code)
            return 0;

        enum decision decision = record_failure(&run->policy, &result);
        if (event(run, "failure pid=%jd cause=%s code=%d window_count=%zu",
                  (intmax_t)result.pid, cause_name(result.result.cause),
                  result.result.code, run->policy.count) < 0) {
            perror("watchdog: write failure event");
            return 4;
        }
        if (decision == BLOCK) {
            if (write_crash_report(run->events.dir_fd, &run->policy, run->started_at) < 0 ||
                event(run, "restart_blocked report=crash-report.txt") < 0) {
                perror("watchdog: write crash report");
                return 4;
            }
            return 3;
        }
        if (event(run, "restart_scheduled delay_ms=%d", RESTART_MS) < 0 ||
            wait_to_restart(run->signal_fd) < 0) {
            perror("watchdog: schedule restart");
            return 4;
        }
    }
    return 128 + stop_signal;
}

static int close_log(struct rotating_log *log)
{
    return log->fd >= 0 ? close(log->fd) : 0;
}

int main(int argc, char **argv)
{
    struct run run = {
        .events = { .fd = -1, .name = "watchdog.log" },
        .output = { .fd = -1, .name = "child.log" }
    };
    int dir_fd = -1, lock_fd = -1;
    int signal_fds[2] = {-1, -1};
    int code = 4;

    if (parse_cli(argc, argv, &run.config) < 0) {
        fprintf(stderr, "usage: %s --state-dir DIR -- PROGRAM [ARG ...]\n", argv[0]);
        return 2;
    }
    if (ensure_standard_fds() < 0 ||
        pipe2(signal_fds, O_CLOEXEC | O_NONBLOCK) < 0 ||
        install_signal_handlers(signal_fds[1]) < 0) {
        perror("watchdog: initialize");
        goto done;
    }
    run.signal_fd = signal_fds[0];
    int locked = lock_state_dir(run.config.state_dir, &dir_fd, &lock_fd);
    if (locked == 1) {
        fprintf(stderr, "watchdog: state directory already in use: %s\n", run.config.state_dir);
        code = 2;
        goto done;
    }
    if (locked < 0) {
        perror("watchdog: lock state directory");
        goto done;
    }

    run.events.dir_fd = run.output.dir_fd = dir_fd;
    run.clk_tck = sysconf(_SC_CLK_TCK);
    wall_time_now(run.started_at);
    if (run.clk_tck <= 0 || open_rotating_log(&run.events) < 0 ||
        open_rotating_log(&run.output) < 0 ||
        event(&run, "watchdog_start pid=%jd", (intmax_t)getpid()) < 0) {
        perror("watchdog: initialize logs and monitor");
        goto done;
    }
    code = supervise(&run);
    if (event(&run, "watchdog_exit code=%d", code) < 0) {
        perror("watchdog: write exit event");
        code = 4;
    }

done:
    if (close_log(&run.output) < 0) {
        perror("watchdog: close child log");
        code = 4;
    }
    if (close_log(&run.events) < 0) {
        perror("watchdog: close event log");
        code = 4;
    }
    close_fd(&dir_fd);
    close_fd(&lock_fd);
    signal_write_fd = -1;
    close_fd(&signal_fds[1]);
    close_fd(&signal_fds[0]);
    return code;
}
