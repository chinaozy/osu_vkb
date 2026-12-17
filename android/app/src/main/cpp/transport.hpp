#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

#include "osu_state_machine.hpp"
#include "protocol.hpp"

namespace osuvkb {

enum class TransportMode : int32_t {
    Disconnected = 0,
    Tcp = 1,
    Udp = 2,
    UsbAoa = 3,
    RootHid = 4,
};

struct QueuedItem {
    Frame frame;
    uint64_t enqueue_ns;
};

template <size_t Capacity>
class SpscRing {
    static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be power of two");

public:
    bool push(const QueuedItem& item) noexcept {
        const size_t head = head_.load(std::memory_order_relaxed);
        const size_t next = (head + 1) & (Capacity - 1);
        if (next == tail_.load(std::memory_order_acquire)) {
            return false;
        }
        buf_[head] = item;
        head_.store(next, std::memory_order_release);
        return true;
    }

    bool pop(QueuedItem& out) noexcept {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) {
            return false;
        }
        out = buf_[tail];
        tail_.store((tail + 1) & (Capacity - 1), std::memory_order_release);
        return true;
    }

    void clear() noexcept {
        tail_.store(head_.load(std::memory_order_acquire), std::memory_order_release);
    }

private:
    QueuedItem buf_[Capacity]{};
    alignas(64) std::atomic<size_t> head_{0};
    alignas(64) std::atomic<size_t> tail_{0};
};

class NativeEngine {
public:
    NativeEngine();
    ~NativeEngine();

    int32_t on_touch(int32_t action_masked, int32_t pointer_id, uint64_t event_time_ns);
    void reset_keys();
    void set_debounce_us(uint64_t debounce_us);

    bool connect_tcp(const std::string& host, int32_t port);
    bool connect_udp(const std::string& host, int32_t port);
    bool attach_usb_fd(int32_t fd);
    bool open_hid_device(const std::string& dev_path, const std::string& helper_path, const std::string& udc_state_path);
    void set_hid_keys(uint8_t k1_usage, uint8_t k2_usage);
    void disconnect();
    void disconnect_quiet();

    /**
     * Fills out[6]:
     * [0] mode (0=Disconnected, 1=TCP, 2=UDP, 3=USB, 4=RootHID)
     * [1] connected (0/1)
     * [2] last_rtt_us (-1 if unknown)
     * [3] last_touch_to_send_us
     * [4] total_presses
     * [5] current_mask
     */
    void get_stats(int64_t out[6]) const noexcept;

private:
    void enqueue_frame(MsgType msg_type, uint8_t mask, uint64_t now_ns);
    void start_workers(TransportMode mode, int fd, int helper_pid = -1);
    void stop_workers();
    void sender_loop();
    void receiver_loop();

    OsuStateMachine sm_;
    SpscRing<256> tx_ring_;

    int event_fd_ = -1;
    std::atomic<int> io_fd_{-1};
    std::atomic<int> udc_state_fd_{-1};
    std::atomic<int> helper_pid_{-1};
    std::atomic<bool> workers_running_{false};
    std::atomic<bool> connected_{false};
    std::atomic<int32_t> mode_{static_cast<int32_t>(TransportMode::Disconnected)};
    std::atomic<uint32_t> seq_{0};
    std::atomic<uint8_t> hid_k1_usage_{0x1D}; // HID Usage Z
    std::atomic<uint8_t> hid_k2_usage_{0x1B}; // HID Usage X

    std::atomic<int64_t> last_rtt_us_{-1};
    std::atomic<uint64_t> last_pong_ns_{0};
    std::atomic<int64_t> last_send_latency_us_{0};
    std::atomic<int64_t> total_presses_{0};
    std::atomic<int64_t> tx_frames_{0};

    std::thread sender_thread_;
    std::thread receiver_thread_;
};

}  // namespace osuvkb
