#include <poll.h>
#include <signal.h>
#include <unistd.h>

int __real_poll(struct pollfd *fds, nfds_t count, int timeout);

int __wrap_poll(struct pollfd *fds, nfds_t count, int timeout)
{
    static int injected;
    if (!injected && count == 3 && fds[0].fd < 0 && fds[1].fd < 0 && timeout > 0) {
        injected = 1;
        if (raise(SIGTERM) != 0)
            _exit(90);
        int ready = __real_poll(fds, count, 0);
        if (ready != 1 || !(fds[2].revents & POLLIN))
            _exit(91);
        const char message[] = "self-pipe ready before poll\n";
        if (write(STDERR_FILENO, message, sizeof message - 1) != (ssize_t)(sizeof message - 1))
            _exit(92);
        return ready;
    }
    return __real_poll(fds, count, timeout);
}
