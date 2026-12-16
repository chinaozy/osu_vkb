#pragma once

#include <cstdint>

namespace osuvkb {

enum class KeySlot : uint8_t {
    K1 = 0,
    K2 = 1,
};

/**
 * Zero-allocation osu! std full-screen 2-finger alternation state machine.
 * Mirrors receiver/src/state.rs and web/app.js 1:1.
 */
class OsuStateMachine {
public:
    explicit OsuStateMachine(uint64_t debounce_us = 0) noexcept
        : debounce_us_(debounce_us) {}

    void set_debounce_us(uint64_t debounce_us) noexcept {
        debounce_us_ = debounce_us;
    }

    uint64_t debounce_us() const noexcept {
        return debounce_us_;
    }

    uint8_t mask() const noexcept {
        return static_cast<uint8_t>((k1_active_ ? 1 : 0) | (k2_active_ ? 2 : 0));
    }

    /**
     * Returns true if state_mask changed.
     */
    bool on_pointer_down(int32_t pointer_id, uint64_t now_us) noexcept {
        if ((k1_active_ && k1_ptr_ == pointer_id) ||
            (k2_active_ && k2_ptr_ == pointer_id)) {
            return false;
        }

        KeySlot target;
        if (!k1_active_ && !k2_active_) {
            target = (last_key_ == KeySlot::K1) ? KeySlot::K2 : KeySlot::K1;
        } else if (!k1_active_) {
            target = KeySlot::K1;
        } else if (!k2_active_) {
            target = KeySlot::K2;
        } else {
            // Strictly ignore 3rd+ finger
            return false;
        }

        if (debounce_us_ > 0) {
            uint64_t last_change = (target == KeySlot::K1) ? k1_last_change_us_ : k2_last_change_us_;
            if (last_change > 0 && now_us >= last_change && (now_us - last_change) < debounce_us_) {
                return false;
            }
        }

        if (target == KeySlot::K1) {
            k1_active_ = true;
            k1_ptr_ = pointer_id;
            k1_last_change_us_ = now_us;
        } else {
            k2_active_ = true;
            k2_ptr_ = pointer_id;
            k2_last_change_us_ = now_us;
        }
        last_key_ = target;
        return true;
    }

    /**
     * Returns true if state_mask changed.
     */
    bool on_pointer_up(int32_t pointer_id, uint64_t now_us) noexcept {
        if (k1_active_ && k1_ptr_ == pointer_id) {
            k1_active_ = false;
            k1_ptr_ = -1;
            k1_last_change_us_ = now_us;
            return true;
        }
        if (k2_active_ && k2_ptr_ == pointer_id) {
            k2_active_ = false;
            k2_ptr_ = -1;
            k2_last_change_us_ = now_us;
            return true;
        }
        return false;
    }

    bool reset() noexcept {
        bool changed = k1_active_ || k2_active_;
        k1_active_ = false;
        k2_active_ = false;
        k1_ptr_ = -1;
        k2_ptr_ = -1;
        return changed;
    }

private:
    bool k1_active_ = false;
    bool k2_active_ = false;
    int32_t k1_ptr_ = -1;
    int32_t k2_ptr_ = -1;
    KeySlot last_key_ = KeySlot::K2; // First tap triggers K1 (Z)
    uint64_t debounce_us_ = 0;
    uint64_t k1_last_change_us_ = 0;
    uint64_t k2_last_change_us_ = 0;
};

}  // namespace osuvkb
