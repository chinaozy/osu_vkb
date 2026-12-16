#pragma once

#include <array>
#include <cstdint>
#include <cstring>

namespace osuvkb {

constexpr uint16_t kMagic = 0x564B;
constexpr size_t kFrameLen = 12;

enum class MsgType : uint8_t {
    KeyState = 0x01,
    Ping = 0x02,
    Pong = 0x03,
    ReleaseAll = 0x04,
};

struct Frame {
    MsgType msg_type = MsgType::KeyState;
    uint8_t state_mask = 0;
    uint32_t seq = 0;
    uint32_t timestamp_us = 0;
};

inline void encode_frame(const Frame& f, uint8_t out[kFrameLen]) noexcept {
    out[0] = static_cast<uint8_t>(kMagic & 0xFF);
    out[1] = static_cast<uint8_t>((kMagic >> 8) & 0xFF);
    out[2] = static_cast<uint8_t>(f.msg_type);
    out[3] = static_cast<uint8_t>(f.state_mask & 0x03);
    std::memcpy(out + 4, &f.seq, 4);
    std::memcpy(out + 8, &f.timestamp_us, 4);
}

inline bool decode_frame(const uint8_t* data, size_t len, Frame& out) noexcept {
    if (len < kFrameLen) {
        return false;
    }
    if (data[0] != static_cast<uint8_t>(kMagic & 0xFF) ||
        data[1] != static_cast<uint8_t>((kMagic >> 8) & 0xFF)) {
        return false;
    }
    uint8_t mt = data[2];
    if (mt < 0x01 || mt > 0x04) {
        return false;
    }
    out.msg_type = static_cast<MsgType>(mt);
    out.state_mask = static_cast<uint8_t>(data[3] & 0x03);
    std::memcpy(&out.seq, data + 4, 4);
    std::memcpy(&out.timestamp_us, data + 8, 4);
    return true;
}

}  // namespace osuvkb
