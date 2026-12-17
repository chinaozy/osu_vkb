#include "transport.hpp"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <android/log.h>

#define LOG_TAG "OsuVkbNative"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)

namespace osuvkb {

namespace {

constexpr int32_t kActionDown = 0;
constexpr int32_t kActionUp = 1;
constexpr int32_t kActionCancel = 3;
constexpr int32_t kActionPointerDown = 5;
constexpr int32_t kActionPointerUp = 6;

uint64_t monotonic_now_ns() noexcept {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
}

bool is_udc_connected(int state_fd) noexcept {
    if (state_fd < 0) return true;
    char buf[32]{};
    ssize_t n = ::pread(state_fd, buf, sizeof(buf) - 1, 0);
    if (n <= 0) return false;
    return ::strncmp(buf, "configured", 10) == 0 || ::strncmp(buf, "suspended", 9) == 0;
}

void set_low_delay_tos(int sock) noexcept {
    int tos = 0x10; // IPTOS_LOWDELAY
    setsockopt(sock, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));
}

bool write_all(int fd, const uint8_t* data, size_t len) noexcept {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = ::write(fd, data + sent, len - sent);
        if (n > 0) {
            sent += static_cast<size_t>(n);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

bool write_all_nonblock(int fd, const uint8_t* data, size_t len, int timeout_ms) noexcept {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = ::write(fd, data + sent, len - sent);
        if (n > 0) {
            sent += static_cast<size_t>(n);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd {
                fd, POLLOUT, 0
            };
            int prc = ::poll(&pfd, 1, timeout_ms);
            if (prc <= 0 || (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) {
                return false;
            }
        } else {
            return false;
        }
    }
    return true;
}

int connect_socket(const std::string& host, int32_t port, bool is_udp) {
    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = is_udp ? SOCK_DGRAM : SOCK_STREAM;

    struct addrinfo* res = nullptr;
    std::string port_str = std::to_string(port);
    if (getaddrinfo(host.c_str(), port_str.c_str(), &hints, &res) != 0 || !res) {
        return -1;
    }

    int sock = -1;
    for (struct addrinfo* p = res; p != nullptr; p = p->ai_next) {
        int s = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (s < 0) continue;

        if (!is_udp) {
            int one = 1;
            setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
            struct timeval tv {2, 0};
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        }
        set_low_delay_tos(s);

        if (::connect(s, p->ai_addr, p->ai_addrlen) == 0) {
            sock = s;
            break;
        }
        ::close(s);
    }
    freeaddrinfo(res);
    return sock;
}

}  // namespace

int wakeup_signal() noexcept {
    return SIGRTMIN + 2;
}

void on_wakeup_signal(int /*sig*/) noexcept {}

NativeEngine::NativeEngine() {
    ::signal(SIGPIPE, SIG_IGN);
    struct sigaction sa {};
    sa.sa_handler = on_wakeup_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; // Do NOT set SA_RESTART so blocking acc_read() wakes with EINTR
    ::sigaction(wakeup_signal(), &sa, nullptr);
    event_fd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
}

NativeEngine::~NativeEngine() {
    disconnect();
    if (event_fd_ >= 0) {
        ::close(event_fd_);
        event_fd_ = -1;
    }
}

void NativeEngine::enqueue_frame(MsgType msg_type, uint8_t mask, uint64_t now_ns) {
    uint32_t next_seq = seq_.fetch_add(1, std::memory_order_relaxed) + 1;
    uint32_t ts_us = static_cast<uint32_t>((now_ns / 1000ULL) & 0xFFFFFFFFULL);
    QueuedItem item{
        Frame{msg_type, mask, next_seq, ts_us},
        now_ns,
    };
    tx_ring_.push(item);
    if (event_fd_ >= 0) {
        uint64_t one = 1;
        ::write(event_fd_, &one, sizeof(one));
    }
}

int32_t NativeEngine::on_touch(int32_t action_masked, int32_t pointer_id, uint64_t /*event_time_ns*/) {
    const uint64_t now_ns = monotonic_now_ns();
    const uint64_t now_us = now_ns / 1000ULL;
    const uint8_t prev_mask = sm_.mask();
    bool changed = false;

    if (action_masked == kActionDown || action_masked == kActionPointerDown) {
        changed = sm_.on_pointer_down(pointer_id, now_us);
        if (changed) {
            uint8_t next_mask = sm_.mask();
            if ((next_mask & 1) && !(prev_mask & 1)) {
                total_presses_.fetch_add(1, std::memory_order_relaxed);
            }
            if ((next_mask & 2) && !(prev_mask & 2)) {
                total_presses_.fetch_add(1, std::memory_order_relaxed);
            }
        }
    } else if (action_masked == kActionUp || action_masked == kActionPointerUp) {
        changed = sm_.on_pointer_up(pointer_id, now_us);
    } else if (action_masked == kActionCancel) {
        changed = sm_.reset();
    }

    const uint8_t mask = sm_.mask();
    if (changed) {
        enqueue_frame(action_masked == kActionCancel ? MsgType::ReleaseAll : MsgType::KeyState,
                      mask, now_ns);
    }
    return static_cast<int32_t>(mask);
}

void NativeEngine::reset_keys() {
    sm_.reset();
    enqueue_frame(MsgType::ReleaseAll, 0, monotonic_now_ns());
}

void NativeEngine::set_debounce_us(uint64_t debounce_us) {
    sm_.set_debounce_us(debounce_us);
}

bool NativeEngine::connect_tcp(const std::string& host, int32_t port) {
    disconnect();
    int sock = connect_socket(host, port, false);
    if (sock < 0) {
        LOGW("TCP connect failed to %s:%d (errno=%d)", host.c_str(), port, errno);
        return false;
    }
    LOGI("TCP connected to %s:%d (TCP_NODELAY)", host.c_str(), port);
    start_workers(TransportMode::Tcp, sock);
    return true;
}

bool NativeEngine::connect_udp(const std::string& host, int32_t port) {
    disconnect();
    int sock = connect_socket(host, port, true);
    if (sock < 0) {
        LOGW("UDP connect failed to %s:%d (errno=%d)", host.c_str(), port, errno);
        return false;
    }
    LOGI("UDP ready for %s:%d", host.c_str(), port);
    start_workers(TransportMode::Udp, sock);
    return true;
}

bool NativeEngine::attach_usb_fd(int32_t fd) {
    if (fd < 0) return false;
    disconnect();
    int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    LOGI("USB AOA fd=%d attached", fd);
    start_workers(TransportMode::UsbAoa, fd);
    return true;
}

void NativeEngine::set_hid_keys(uint8_t k1_usage, uint8_t k2_usage) {
    hid_k1_usage_.store(k1_usage, std::memory_order_relaxed);
    hid_k2_usage_.store(k2_usage, std::memory_order_relaxed);
}

bool NativeEngine::open_hid_device(const std::string& dev_path,
                                   const std::string& helper_path,
                                   const std::string& udc_state_path) {
    if (dev_path.empty()) return false;
    disconnect();

    int state_fd = -1;
    if (!udc_state_path.empty()) {
        state_fd = ::open(udc_state_path.c_str(), O_RDONLY | O_CLOEXEC);
        if (state_fd >= 0 && !is_udc_connected(state_fd)) {
            ::close(state_fd);
            LOGW("Root HID aborted: UDC not connected (%s)", udc_state_path.c_str());
            return false;
        }
    }

    int direct_fd = ::open(dev_path.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (direct_fd >= 0) {
        udc_state_fd_.store(state_fd, std::memory_order_release);
        LOGI("Root HID ready (direct open %s fd=%d udc=%s)",
             dev_path.c_str(), direct_fd, udc_state_path.c_str());
        start_workers(TransportMode::RootHid, direct_fd, -1);
        return true;
    }
    if (state_fd >= 0) {
        ::close(state_fd);
        state_fd = -1;
    }

    if (helper_path.empty()) {
        LOGW("Root HID open failed for %s (errno=%d)", dev_path.c_str(), errno);
        return false;
    }

    int pipe_fds[2]{-1, -1};
    if (::pipe2(pipe_fds, O_CLOEXEC) != 0) {
        LOGW("Root HID pipe2 failed (errno=%d)", errno);
        return false;
    }

    std::string cmd = udc_state_path.empty()
        ? ("'" + helper_path + "' '" + dev_path + "'")
        : ("'" + helper_path + "' '" + dev_path + "' '" + udc_state_path + "'");
    pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipe_fds[0]);
        ::close(pipe_fds[1]);
        return false;
    }
    if (pid == 0) {
        ::dup2(pipe_fds[0], STDIN_FILENO);
        ::close(pipe_fds[0]);
        ::close(pipe_fds[1]);
        int devnull = ::open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            ::dup2(devnull, STDOUT_FILENO);
            ::dup2(devnull, STDERR_FILENO);
            ::close(devnull);
        }
        ::execlp("su", "su", "-c", cmd.c_str(), nullptr);
        _exit(127);
    }

    ::close(pipe_fds[0]);
    ::usleep(120000);
    int status = 0;
    pid_t res = ::waitpid(pid, &status, WNOHANG);
    if (res == pid) {
        ::close(pipe_fds[1]);
        LOGW("Root HID helper exited early for %s (status=%d)", dev_path.c_str(), status);
        return false;
    }

    LOGI("Root HID ready (su helper pid=%d dev=%s udc=%s)",
         static_cast<int>(pid), dev_path.c_str(), udc_state_path.c_str());
    start_workers(TransportMode::RootHid, pipe_fds[1], static_cast<int>(pid));
    return true;
}

void NativeEngine::start_workers(TransportMode mode, int fd, int helper_pid) {
    tx_ring_.clear();
    io_fd_.store(fd, std::memory_order_release);
    helper_pid_.store(helper_pid, std::memory_order_release);
    mode_.store(static_cast<int32_t>(mode), std::memory_order_release);
    last_pong_ns_.store(0, std::memory_order_release);
    // UDP has no handshake; wait for the first PONG before reporting CONNECTED
    connected_.store(mode != TransportMode::Udp, std::memory_order_release);
    last_rtt_us_.store(-1, std::memory_order_release);
    workers_running_.store(true, std::memory_order_release);

    sender_thread_ = std::thread(&NativeEngine::sender_loop, this);
    if (mode != TransportMode::RootHid) {
        receiver_thread_ = std::thread(&NativeEngine::receiver_loop, this);
        // Send immediate ping for initial RTT measurement
        enqueue_frame(MsgType::Ping, sm_.mask(), monotonic_now_ns());
    }
}

void NativeEngine::stop_workers() {
    workers_running_.store(false, std::memory_order_release);
    connected_.store(false, std::memory_order_release);
    mode_.store(static_cast<int32_t>(TransportMode::Disconnected), std::memory_order_release);

    int fd = io_fd_.exchange(-1, std::memory_order_acq_rel);
    if (fd >= 0) {
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
    }
    int sfd = udc_state_fd_.exchange(-1, std::memory_order_acq_rel);
    if (sfd >= 0) {
        ::close(sfd);
    }
    if (event_fd_ >= 0) {
        uint64_t one = 1;
        ::write(event_fd_, &one, sizeof(one));
    }
    if (sender_thread_.joinable()) sender_thread_.join();
    if (receiver_thread_.joinable()) {
        int sig = wakeup_signal();
        int kr = ::pthread_kill(receiver_thread_.native_handle(), sig);
        LOGI("Joining receiver_thread (pthread_kill sig=%d rc=%d)", sig, kr);
        receiver_thread_.join();
    }

    int pid = helper_pid_.exchange(-1, std::memory_order_acq_rel);
    if (pid > 0) {
        int status = 0;
        if (::waitpid(pid, &status, WNOHANG) == 0) {
            ::usleep(30000);
            if (::waitpid(pid, &status, WNOHANG) == 0) {
                ::kill(pid, SIGTERM);
                ::waitpid(pid, &status, 0);
            }
        }
    }
}

void NativeEngine::disconnect_quiet() {
    sm_.reset();
    stop_workers();
}

void NativeEngine::disconnect() {
    int cur_fd = io_fd_.load(std::memory_order_acquire);
    int cur_mode = mode_.load(std::memory_order_acquire);
    if (cur_fd >= 0) {
        if (cur_mode == static_cast<int32_t>(TransportMode::RootHid)) {
            int sfd = udc_state_fd_.load(std::memory_order_acquire);
            if (is_udc_connected(sfd)) {
                const uint8_t zero_report[8]{};
                ::write(cur_fd, zero_report, sizeof(zero_report));
            }
        } else if (cur_mode == static_cast<int32_t>(TransportMode::UsbAoa)) {
            uint8_t buf[kFrameLen];
            uint32_t next_seq = seq_.fetch_add(1, std::memory_order_relaxed) + 1;
            uint32_t ts_us = static_cast<uint32_t>((monotonic_now_ns() / 1000ULL) & 0xFFFFFFFFULL);
            encode_frame(Frame{MsgType::ReleaseAll, 0, next_seq, ts_us}, buf);
            ::write(cur_fd, buf, kFrameLen);
        } else {
            uint8_t buf[kFrameLen];
            uint32_t next_seq = seq_.fetch_add(1, std::memory_order_relaxed) + 1;
            uint32_t ts_us = static_cast<uint32_t>((monotonic_now_ns() / 1000ULL) & 0xFFFFFFFFULL);
            encode_frame(Frame{MsgType::ReleaseAll, 0, next_seq, ts_us}, buf);
            write_all(cur_fd, buf, kFrameLen);
        }
    }
    sm_.reset();
    stop_workers();
}

void NativeEngine::sender_loop() {
    setpriority(PRIO_PROCESS, 0, -16);

    uint64_t last_ping_ns = monotonic_now_ns();
    struct pollfd pfd {
        event_fd_, POLLIN, 0
    };

    while (workers_running_.load(std::memory_order_acquire)) {
        const bool is_hid = (mode_.load(std::memory_order_relaxed) == static_cast<int32_t>(TransportMode::RootHid));
        if (is_hid) {
            int pid = helper_pid_.load(std::memory_order_acquire);
            if (pid > 0) {
                int st = 0;
                if (::waitpid(pid, &st, WNOHANG) == pid) {
                    helper_pid_.store(-1, std::memory_order_release);
                    connected_.store(false, std::memory_order_release);
                    workers_running_.store(false, std::memory_order_release);
                    break;
                }
            } else {
                int sfd = udc_state_fd_.load(std::memory_order_acquire);
                if (!is_udc_connected(sfd)) {
                    connected_.store(false, std::memory_order_release);
                    workers_running_.store(false, std::memory_order_release);
                    break;
                }
            }
        }

        QueuedItem item{};
        bool sent_any = false;
        while (tx_ring_.pop(item)) {
            sent_any = true;
            int fd = io_fd_.load(std::memory_order_acquire);
            if (fd < 0) break;

            if (is_hid) {
                if (item.frame.msg_type != MsgType::KeyState &&
                    item.frame.msg_type != MsgType::ReleaseAll) {
                    continue;
                }
                int pid = helper_pid_.load(std::memory_order_acquire);
                if (pid <= 0 && !is_udc_connected(udc_state_fd_.load(std::memory_order_acquire))) {
                    connected_.store(false, std::memory_order_release);
                    workers_running_.store(false, std::memory_order_release);
                    break;
                }
                uint8_t report[8]{};
                int idx = 2;
                const uint8_t mask = (item.frame.msg_type == MsgType::ReleaseAll) ? 0 : item.frame.state_mask;
                if (mask & 0x01) report[idx++] = hid_k1_usage_.load(std::memory_order_relaxed);
                if (mask & 0x02) report[idx++] = hid_k2_usage_.load(std::memory_order_relaxed);
                ssize_t wr = (pid > 0)
                    ? (write_all(fd, report, sizeof(report)) ? static_cast<ssize_t>(sizeof(report)) : -1)
                    : ::write(fd, report, sizeof(report));
                if (wr < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                    LOGW("Root HID write failed (errno=%d)", errno);
                    connected_.store(false, std::memory_order_release);
                    workers_running_.store(false, std::memory_order_release);
                    break;
                }
                const uint64_t done_ns = monotonic_now_ns();
                int64_t lat_us = static_cast<int64_t>((done_ns - item.enqueue_ns) / 1000ULL);
                last_send_latency_us_.store(lat_us, std::memory_order_relaxed);
                int64_t count = tx_frames_.fetch_add(1, std::memory_order_relaxed) + 1;
                if (count <= 20 || (count % 50) == 0) {
                    LOGI("perf hid_frame=%lld touch_to_send_us=%lld mask=0x%x",
                         static_cast<long long>(count),
                         static_cast<long long>(lat_us),
                         mask);
                }
                continue;
            }

            uint8_t wire[kFrameLen];
            encode_frame(item.frame, wire);
            const bool is_usb_aoa =
                (mode_.load(std::memory_order_relaxed) == static_cast<int32_t>(TransportMode::UsbAoa));
            const bool write_ok = is_usb_aoa
                ? write_all_nonblock(fd, wire, kFrameLen, 200)
                : write_all(fd, wire, kFrameLen);
            if (!write_ok) {
                LOGW("Sender write failed (errno=%d)", errno);
                connected_.store(false, std::memory_order_release);
                workers_running_.store(false, std::memory_order_release);
                break;
            }
            const uint64_t done_ns = monotonic_now_ns();
            if (item.frame.msg_type == MsgType::KeyState || item.frame.msg_type == MsgType::ReleaseAll) {
                int64_t lat_us = static_cast<int64_t>((done_ns - item.enqueue_ns) / 1000ULL);
                last_send_latency_us_.store(lat_us, std::memory_order_relaxed);
                int64_t count = tx_frames_.fetch_add(1, std::memory_order_relaxed) + 1;
                if (count <= 20 || (count % 50) == 0) {
                    LOGI("perf tx_frame=%lld touch_to_send_us=%lld rtt_us=%lld mask=0x%x",
                         static_cast<long long>(count),
                         static_cast<long long>(lat_us),
                         static_cast<long long>(last_rtt_us_.load(std::memory_order_relaxed)),
                         item.frame.state_mask);
                }
            }
        }

        if (!workers_running_.load(std::memory_order_acquire)) break;

        if (!is_hid) {
            uint64_t now_ns = monotonic_now_ns();
            if (mode_.load(std::memory_order_relaxed) == static_cast<int32_t>(TransportMode::Udp) &&
                connected_.load(std::memory_order_relaxed)) {
                uint64_t lp = last_pong_ns_.load(std::memory_order_acquire);
                if (lp > 0 && (now_ns - lp) > 3500000000ULL) {
                    connected_.store(false, std::memory_order_release);
                }
            }
            if (now_ns - last_ping_ns >= 1000000000ULL) {
                last_ping_ns = now_ns;
                enqueue_frame(MsgType::Ping, sm_.mask(), now_ns);
                continue;
            }
        }

        if (!sent_any && event_fd_ >= 0) {
            ::poll(&pfd, 1, is_hid ? 100 : 250);
            uint64_t val = 0;
            ::read(event_fd_, &val, sizeof(val));
        }
    }
}

void NativeEngine::receiver_loop() {
    sigset_t unblock_set;
    sigemptyset(&unblock_set);
    sigaddset(&unblock_set, wakeup_signal());
    ::pthread_sigmask(SIG_UNBLOCK, &unblock_set, nullptr);

    uint8_t buf[128];
    struct pollfd pfd {
        -1, POLLIN, 0
    };

    while (workers_running_.load(std::memory_order_acquire)) {
        int fd = io_fd_.load(std::memory_order_acquire);
        if (fd < 0) break;
        const bool is_usb_aoa =
            (mode_.load(std::memory_order_relaxed) == static_cast<int32_t>(TransportMode::UsbAoa));
        if (!is_usb_aoa) {
            pfd.fd = fd;
            int prc = ::poll(&pfd, 1, 250);
            if (prc <= 0) continue;
        }

        ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n <= 0) {
            if (n < 0 && errno == EINTR) {
                if (!workers_running_.load(std::memory_order_acquire)) break;
                continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                if (is_usb_aoa) {
                    struct pollfd sleep_pfd {
                        -1, 0, 0
                    };
                    ::poll(&sleep_pfd, 0, 10);
                }
                continue;
            }
            connected_.store(false, std::memory_order_release);
            break;
        }

        for (ssize_t off = 0; off + static_cast<ssize_t>(kFrameLen) <= n; off += kFrameLen) {
            Frame f{};
            if (decode_frame(buf + off, static_cast<size_t>(n - off), f) &&
                f.msg_type == MsgType::Pong) {
                last_pong_ns_.store(monotonic_now_ns(), std::memory_order_release);
                connected_.store(true, std::memory_order_release);
                uint32_t now_us = static_cast<uint32_t>((monotonic_now_ns() / 1000ULL) & 0xFFFFFFFFULL);
                uint32_t rtt_us = now_us - f.timestamp_us;
                if (rtt_us < 5000000U) {
                    last_rtt_us_.store(static_cast<int64_t>(rtt_us), std::memory_order_relaxed);
                    LOGI("perf pong seq=%u rtt_us=%u", f.seq, rtt_us);
                }
            }
        }
    }
}

void NativeEngine::get_stats(int64_t out[6]) const noexcept {
    out[0] = mode_.load(std::memory_order_relaxed);
    out[1] = connected_.load(std::memory_order_relaxed) ? 1 : 0;
    out[2] = last_rtt_us_.load(std::memory_order_relaxed);
    out[3] = last_send_latency_us_.load(std::memory_order_relaxed);
    out[4] = total_presses_.load(std::memory_order_relaxed);
    out[5] = static_cast<int64_t>(sm_.mask());
}

}  // namespace osuvkb
