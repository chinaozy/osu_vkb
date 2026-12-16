#include "transport.hpp"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <sys/socket.h>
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

NativeEngine::NativeEngine() {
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
    LOGI("USB AOA fd=%d attached", fd);
    start_workers(TransportMode::UsbAoa, fd);
    return true;
}

void NativeEngine::start_workers(TransportMode mode, int fd) {
    tx_ring_.clear();
    io_fd_.store(fd, std::memory_order_release);
    mode_.store(static_cast<int32_t>(mode), std::memory_order_release);
    connected_.store(true, std::memory_order_release);
    last_rtt_us_.store(-1, std::memory_order_release);
    workers_running_.store(true, std::memory_order_release);

    sender_thread_ = std::thread(&NativeEngine::sender_loop, this);
    receiver_thread_ = std::thread(&NativeEngine::receiver_loop, this);

    // Send immediate ping for initial RTT measurement
    enqueue_frame(MsgType::Ping, sm_.mask(), monotonic_now_ns());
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
    if (event_fd_ >= 0) {
        uint64_t one = 1;
        ::write(event_fd_, &one, sizeof(one));
    }
    if (sender_thread_.joinable()) sender_thread_.join();
    if (receiver_thread_.joinable()) receiver_thread_.join();
}

void NativeEngine::disconnect() {
    if (io_fd_.load(std::memory_order_acquire) >= 0) {
        uint8_t buf[kFrameLen];
        uint32_t next_seq = seq_.fetch_add(1, std::memory_order_relaxed) + 1;
        uint32_t ts_us = static_cast<uint32_t>((monotonic_now_ns() / 1000ULL) & 0xFFFFFFFFULL);
        encode_frame(Frame{MsgType::ReleaseAll, 0, next_seq, ts_us}, buf);
        int fd = io_fd_.load(std::memory_order_acquire);
        if (fd >= 0) {
            write_all(fd, buf, kFrameLen);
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
        QueuedItem item{};
        bool sent_any = false;
        while (tx_ring_.pop(item)) {
            sent_any = true;
            int fd = io_fd_.load(std::memory_order_acquire);
            if (fd < 0) break;

            uint8_t wire[kFrameLen];
            encode_frame(item.frame, wire);
            if (!write_all(fd, wire, kFrameLen)) {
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

        uint64_t now_ns = monotonic_now_ns();
        if (now_ns - last_ping_ns >= 1000000000ULL) {
            last_ping_ns = now_ns;
            enqueue_frame(MsgType::Ping, sm_.mask(), now_ns);
            continue;
        }

        if (!sent_any && event_fd_ >= 0) {
            ::poll(&pfd, 1, 250);
            uint64_t val = 0;
            ::read(event_fd_, &val, sizeof(val));
        }
    }
}

void NativeEngine::receiver_loop() {
    uint8_t buf[128];
    struct pollfd pfd {
        -1, POLLIN, 0
    };

    while (workers_running_.load(std::memory_order_acquire)) {
        int fd = io_fd_.load(std::memory_order_acquire);
        if (fd < 0) break;
        pfd.fd = fd;
        int prc = ::poll(&pfd, 1, 250);
        if (prc <= 0) continue;

        ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n <= 0) {
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            connected_.store(false, std::memory_order_release);
            break;
        }

        for (ssize_t off = 0; off + static_cast<ssize_t>(kFrameLen) <= n; off += kFrameLen) {
            Frame f{};
            if (decode_frame(buf + off, static_cast<size_t>(n - off), f) &&
                f.msg_type == MsgType::Pong) {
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
