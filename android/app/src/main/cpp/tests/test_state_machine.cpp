#include <cassert>
#include <cstdio>

#include "osu_state_machine.hpp"
#include "protocol.hpp"

using namespace osuvkb;

static void test_protocol_roundtrip() {
    Frame in{MsgType::KeyState, 0x03, 1234, 987654321u};
    uint8_t buf[kFrameLen]{};
    encode_frame(in, buf);
    assert(buf[0] == 0x4B && buf[1] == 0x56);

    Frame out{};
    assert(decode_frame(buf, kFrameLen, out));
    assert(out.msg_type == in.msg_type);
    assert(out.state_mask == in.state_mask);
    assert(out.seq == in.seq);
    assert(out.timestamp_us == in.timestamp_us);
}

static void test_single_finger_alternation() {
    OsuStateMachine sm(0);
    assert(sm.mask() == 0);

    assert(sm.on_pointer_down(0, 1000) && sm.mask() == 0b01); // K1
    assert(!sm.on_pointer_down(0, 1100));                        // duplicate pointer ignored
    assert(sm.on_pointer_up(0, 2000) && sm.mask() == 0b00);

    assert(sm.on_pointer_down(0, 3000) && sm.mask() == 0b10); // K2
    assert(sm.on_pointer_up(0, 4000) && sm.mask() == 0b00);

    assert(sm.on_pointer_down(7, 5000) && sm.mask() == 0b01); // K1 again
    assert(sm.on_pointer_up(7, 6000) && sm.mask() == 0b00);
}

static void test_two_finger_chord_and_third_ignored() {
    OsuStateMachine sm(0);
    assert(sm.on_pointer_down(1, 1000) && sm.mask() == 0b01);
    assert(sm.on_pointer_down(2, 1500) && sm.mask() == 0b11);
    assert(!sm.on_pointer_down(3, 1800) && sm.mask() == 0b11); // 3rd ignored
    assert(!sm.on_pointer_up(3, 1900) && sm.mask() == 0b11);   // 3rd up ignored
    assert(sm.on_pointer_up(1, 2000) && sm.mask() == 0b10);
    assert(sm.on_pointer_down(4, 2500) && sm.mask() == 0b11);
    assert(sm.reset() && sm.mask() == 0b00);
}

static void test_debounce() {
    OsuStateMachine sm(5000);
    assert(sm.on_pointer_down(1, 10000) && sm.mask() == 0b01);
    assert(sm.on_pointer_up(1, 11000) && sm.mask() == 0b00);
    assert(sm.on_pointer_down(1, 12000) && sm.mask() == 0b10); // K2 free
    assert(sm.on_pointer_up(1, 13000) && sm.mask() == 0b00);
    assert(!sm.on_pointer_down(1, 14000)); // K1 debounced (14000-11000 < 5000)
    assert(sm.on_pointer_down(1, 17000) && sm.mask() == 0b01);
}

int main() {
    test_protocol_roundtrip();
    test_single_finger_alternation();
    test_two_finger_chord_and_third_ignored();
    test_debounce();
    std::printf("All C++ osu_vkb protocol & state machine tests passed!\n");
    return 0;
}
