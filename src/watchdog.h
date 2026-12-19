#ifndef WATCHDOG_H
#define WATCHDOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

enum {
    MIB = 1024 * 1024,
    SAMPLE_MS = 1000,
    RSS_LIMIT_BYTES = 128 * MIB,
    RESTART_MS = 1000,
    STOP_GRACE_MS = 3000,
    FAILURE_WINDOW_MS = 60000,
    FAILURE_LIMIT = 3
};

struct config { const char *state_dir; char **command; };
struct exec_error { int stage, number; };
struct child {
    pid_t pid;
    int output_fd, exec_fd;
    size_t exec_bytes;
    struct exec_error startup_error;
};

enum cause { EXIT_CODE, EXIT_SIGNAL, RSS_LIMIT };
struct child_exit { enum cause cause; int code; };
struct sample { uint64_t cpu_ticks, rss_bytes; int64_t time_ms; };
struct failure {
    int64_t time_ms;
    char wall_time[32];
    pid_t pid;
    struct child_exit result;
};

struct policy {
    struct failure events[FAILURE_LIMIT];
    size_t count;
};

enum decision { RESTART, BLOCK };
struct rotating_log { int dir_fd, fd; const char *name; size_t size; };

int parse_cli(int argc, char **argv, struct config *cfg);
int lock_state_dir(const char *dir, int *dir_fd, int *lock_fd);
int install_signal_handlers(int write_fd);

int spawn_child(const struct config *cfg, struct child *child);
int read_exec_status(struct child *child, struct exec_error *out);
const char *exec_stage_name(int stage);
int reap_child(struct child *child, struct child_exit *out);
int request_child_stop(struct child *child, int sig);
void close_fd(int *fd);

int64_t monotonic_ms(void);
int read_proc_stat(pid_t pid, struct sample *out);
int calc_cpu_pct(const struct sample *prev, const struct sample *cur, long clk_tck,
                 double *pct);
bool rss_over_limit(uint64_t rss_bytes);

enum decision record_failure(struct policy *p, const struct failure *event);
const char *cause_name(enum cause cause);
void wall_time_now(char text[32]);

int open_regular(int dir_fd, const char *name, int flags);
int open_rotating_log(struct rotating_log *log);
int write_rotating_log(struct rotating_log *log, const void *buf, size_t len);
int drain_child_output(int fd, struct rotating_log *log);
int write_all(int fd, const void *buf, size_t len);
int write_crash_report(int dir_fd, const struct policy *p, const char *started_at);

#endif
