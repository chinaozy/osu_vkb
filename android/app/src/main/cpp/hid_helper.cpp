#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

namespace {

bool is_udc_connected(int state_fd) noexcept {
    if (state_fd < 0) return true;
    char buf[32]{};
    ssize_t n = ::pread(state_fd, buf, sizeof(buf) - 1, 0);
    if (n <= 0) return false;
    return ::strncmp(buf, "configured", 10) == 0 || ::strncmp(buf, "suspended", 9) == 0;
}

bool read_exact(int fd, uint8_t* buf, size_t len) noexcept {
    size_t got = 0;
    while (got < len) {
        ssize_t n = ::read(fd, buf + got, len - got);
        if (n > 0) {
            got += static_cast<size_t>(n);
        } else if (n == 0) {
            return false;
        } else if (errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        return 2;
    }

    ::signal(SIGPIPE, SIG_IGN);
    ::setpriority(PRIO_PROCESS, 0, -16);

    int state_fd = -1;
    if (argc >= 3 && argv[2][0] != '\0') {
        state_fd = ::open(argv[2], O_RDONLY | O_CLOEXEC);
    }

    if (!is_udc_connected(state_fd)) {
        if (state_fd >= 0) ::close(state_fd);
        return 1;
    }

    int hid_fd = ::open(argv[1], O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (hid_fd < 0) {
        if (state_fd >= 0) ::close(state_fd);
        return 1;
    }

    struct pollfd pfds[2]{
        {STDIN_FILENO, POLLIN, 0},
        {hid_fd, POLLERR | POLLHUP, 0},
    };

    uint8_t report[8]{};
    bool clean_eof = false;

    while (true) {
        if (!is_udc_connected(state_fd)) {
            break;
        }

        int rc = ::poll(pfds, 2, 50);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rc == 0) {
            continue;
        }

        if (pfds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            break;
        }
        if (pfds[0].revents & (POLLHUP | POLLERR | POLLNVAL)) {
            if (!(pfds[0].revents & POLLIN)) {
                clean_eof = true;
                break;
            }
        }
        if (pfds[0].revents & POLLIN) {
            if (!read_exact(STDIN_FILENO, report, sizeof(report))) {
                clean_eof = true;
                break;
            }
            if (!is_udc_connected(state_fd)) {
                break;
            }
            ssize_t wr = ::write(hid_fd, report, sizeof(report));
            if (wr < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                break;
            }
        }
    }

    // Only send a release report on clean app shutdown while USB is still connected
    if (clean_eof && is_udc_connected(state_fd)) {
        const uint8_t release_all[8]{};
        ::write(hid_fd, release_all, sizeof(release_all));
    }

    ::close(hid_fd);
    if (state_fd >= 0) ::close(state_fd);
    return 0;
}
