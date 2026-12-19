#include "watchdog.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

enum exec_stage { GROUP = 1, SIGNALS, REDIRECT, EXECUTE };

void close_fd(int *fd)
{
    if (*fd >= 0) {
        int saved = errno;
        close(*fd);
        *fd = -1;
        errno = saved;
    }
}

static int make_pipe(int fds[2])
{
    if (pipe2(fds, O_CLOEXEC) < 0)
        return -1;
    if (fcntl(fds[0], F_SETFL, O_NONBLOCK) == 0)
        return 0;
    close_fd(&fds[0]);
    close_fd(&fds[1]);
    return -1;
}

const char *exec_stage_name(int stage)
{
    switch (stage) {
    case GROUP: return "setpgid";
    case SIGNALS: return "signal setup";
    case REDIRECT: return "redirect";
    case EXECUTE: return "execvp";
    default: return "unknown stage";
    }
}

static void fail_exec(int fd, int stage)
{
    const struct exec_error error = { .stage = stage, .number = errno };
    (void)write_all(fd, &error, sizeof error);
    _exit(127);
}

static void exec_child(const struct config *cfg, int output[2], int exec_status[2],
                       sigset_t old_mask)
{
    close_fd(&output[0]);
    close_fd(&exec_status[0]);
    if (setpgid(0, 0) < 0)
        fail_exec(exec_status[1], GROUP);

    struct sigaction action = { .sa_handler = SIG_DFL };
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) < 0 || sigaction(SIGTERM, &action, NULL) < 0)
        fail_exec(exec_status[1], SIGNALS);
    sigdelset(&old_mask, SIGINT);
    sigdelset(&old_mask, SIGTERM);
    if (sigprocmask(SIG_SETMASK, &old_mask, NULL) < 0)
        fail_exec(exec_status[1], SIGNALS);

    int input_fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (input_fd < 0 || dup2(input_fd, STDIN_FILENO) < 0 ||
        dup2(output[1], STDOUT_FILENO) < 0 || dup2(output[1], STDERR_FILENO) < 0)
        fail_exec(exec_status[1], REDIRECT);
    close_fd(&input_fd);
    close_fd(&output[1]);
    execvp(cfg->command[0], cfg->command);
    fail_exec(exec_status[1], EXECUTE);
}

int spawn_child(const struct config *cfg, struct child *child)
{
    int output[2] = {-1, -1};
    int exec_status[2] = {-1, -1};
    sigset_t blocked, old_mask;

    sigemptyset(&blocked);
    sigaddset(&blocked, SIGINT);
    sigaddset(&blocked, SIGTERM);
    if (make_pipe(output) < 0 || make_pipe(exec_status) < 0 ||
        sigprocmask(SIG_BLOCK, &blocked, &old_mask) < 0)
        goto failed;

    pid_t pid = fork();
    int fork_errno = errno;
    if (pid == 0)
        exec_child(cfg, output, exec_status, old_mask);

    if (pid > 0) {
        close_fd(&output[1]);
        close_fd(&exec_status[1]);
        *child = (struct child){ .pid = pid, .output_fd = output[0], .exec_fd = exec_status[0] };
    }
    if (sigprocmask(SIG_SETMASK, &old_mask, NULL) < 0 && pid > 0)
        return -1;  /* The caller reaps the child. */
    if (pid > 0)
        return 0;
    errno = fork_errno;

failed:
    close_fd(&output[0]);
    close_fd(&output[1]);
    close_fd(&exec_status[0]);
    close_fd(&exec_status[1]);
    return -1;
}

int read_exec_status(struct child *child, struct exec_error *out)
{
    char *bytes = (char *)&child->startup_error;
    while (child->exec_bytes < sizeof *out) {
        ssize_t n = read(child->exec_fd, bytes + child->exec_bytes,
                         sizeof *out - child->exec_bytes);
        if (n > 0) {
            child->exec_bytes += (size_t)n;
        } else if (n == 0) {
            close_fd(&child->exec_fd);
            if (child->exec_bytes == 0)
                return 1;
            errno = EIO;
            return -1;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;
        } else if (errno != EINTR) {
            return -1;
        }
    }
    *out = child->startup_error;
    close_fd(&child->exec_fd);
    return 2;
}

int reap_child(struct child *child, struct child_exit *out)
{
    int status;
    pid_t result;
    do {
        result = waitpid(child->pid, &status, WNOHANG);
    } while (result < 0 && errno == EINTR);
    if (result <= 0) {
        if (result < 0 && errno == ECHILD)
            child->pid = 0;
        return (int)result;
    }
    child->pid = 0;
    if (WIFEXITED(status))
        *out = (struct child_exit){ EXIT_CODE, WEXITSTATUS(status) };
    else if (WIFSIGNALED(status))
        *out = (struct child_exit){ EXIT_SIGNAL, WTERMSIG(status) };
    else {
        errno = EIO;
        return -1;
    }
    return 1;
}

int request_child_stop(struct child *child, int sig)
{
    if (child->pid <= 0)
        return 1;
    if (kill(child->pid, sig) == 0)
        return 0;
    return errno == ESRCH ? 1 : -1;
}
