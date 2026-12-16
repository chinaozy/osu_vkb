use std::io;
use std::time::{Duration, Instant};

use crate::protocol::{Frame, MsgType};
use crate::vkb::VirtualKeyboard;

#[allow(dead_code)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum KeySlot {
    K1,
    K2,
}

#[allow(dead_code)]
impl KeySlot {
    fn other(self) -> Self {
        match self {
            Self::K1 => Self::K2,
            Self::K2 => Self::K1,
        }
    }
}

/// Reference osu! std 2-finger full-screen alternation state machine.
#[allow(dead_code)]
#[derive(Debug)]
pub struct OsuStateMachine {
    k1_ptr: Option<i32>,
    k2_ptr: Option<i32>,
    last_key: KeySlot,
    debounce_us: u64,
    k1_last_change_us: u64,
    k2_last_change_us: u64,
}

impl Default for OsuStateMachine {
    fn default() -> Self {
        Self::new(0)
    }
}

#[allow(dead_code)]
impl OsuStateMachine {
    pub fn new(debounce_us: u64) -> Self {
        Self {
            k1_ptr: None,
            k2_ptr: None,
            last_key: KeySlot::K2, // First tap hits K1
            debounce_us,
            k1_last_change_us: 0,
            k2_last_change_us: 0,
        }
    }

    pub fn mask(&self) -> u8 {
        (u8::from(self.k1_ptr.is_some())) | (u8::from(self.k2_ptr.is_some()) << 1)
    }

    pub fn on_pointer_down(&mut self, pointer_id: i32, now_us: u64) -> Option<u8> {
        if self.k1_ptr == Some(pointer_id) || self.k2_ptr == Some(pointer_id) {
            return None;
        }
        let target = match (self.k1_ptr, self.k2_ptr) {
            (None, None) => self.last_key.other(),
            (None, Some(_)) => KeySlot::K1,
            (Some(_), None) => KeySlot::K2,
            (Some(_), Some(_)) => return None, // Ignore 3rd+ finger
        };

        if self.debounce_us > 0 {
            let last = match target {
                KeySlot::K1 => self.k1_last_change_us,
                KeySlot::K2 => self.k2_last_change_us,
            };
            if last > 0 && now_us.saturating_sub(last) < self.debounce_us {
                return None;
            }
        }

        match target {
            KeySlot::K1 => {
                self.k1_ptr = Some(pointer_id);
                self.k1_last_change_us = now_us;
            }
            KeySlot::K2 => {
                self.k2_ptr = Some(pointer_id);
                self.k2_last_change_us = now_us;
            }
        }
        self.last_key = target;
        Some(self.mask())
    }

    pub fn on_pointer_up(&mut self, pointer_id: i32, now_us: u64) -> Option<u8> {
        if self.k1_ptr == Some(pointer_id) {
            self.k1_ptr = None;
            self.k1_last_change_us = now_us;
            return Some(self.mask());
        }
        if self.k2_ptr == Some(pointer_id) {
            self.k2_ptr = None;
            self.k2_last_change_us = now_us;
            return Some(self.mask());
        }
        None
    }

    pub fn reset(&mut self) -> u8 {
        self.k1_ptr = None;
        self.k2_ptr = None;
        0
    }
}

/// Thread-safe hardware key state dispatcher shared across all transports.
pub struct KeyStateDispatcher {
    vkb: Box<dyn VirtualKeyboard>,
    current_mask: u8,
    verbose: bool,
    last_udp_seq: Option<u32>,
    last_udp_activity: Option<Instant>,
    udp_owns_keys: bool,
    total_presses: u64,
}

impl KeyStateDispatcher {
    pub fn new(vkb: Box<dyn VirtualKeyboard>, verbose: bool) -> Self {
        Self {
            vkb,
            current_mask: 0,
            verbose,
            last_udp_seq: None,
            last_udp_activity: None,
            udp_owns_keys: false,
            total_presses: 0,
        }
    }

    #[allow(dead_code)]
    pub fn current_mask(&self) -> u8 {
        self.current_mask
    }

    #[allow(dead_code)]
    pub fn total_presses(&self) -> u64 {
        self.total_presses
    }

    pub fn apply_mask(&mut self, mask: u8, source: &str) -> io::Result<()> {
        let mask = mask & 0x03;
        if mask == self.current_mask {
            return Ok(());
        }
        let k1_rising = (mask & 1) != 0 && (self.current_mask & 1) == 0;
        let k2_rising = (mask & 2) != 0 && (self.current_mask & 2) == 0;
        if k1_rising {
            self.total_presses += 1;
        }
        if k2_rising {
            self.total_presses += 1;
        }

        self.vkb.set_keys((mask & 1) != 0, (mask & 2) != 0)?;
        self.current_mask = mask;
        if mask == 0 {
            self.udp_owns_keys = false;
        }
        if self.verbose {
            eprintln!(
                "[{}] state_mask=0b{:02b} (K1={}, K2={}) total_presses={}",
                source,
                mask,
                usize::from((mask & 1) != 0),
                usize::from((mask & 2) != 0),
                self.total_presses
            );
        }
        Ok(())
    }

    pub fn release_all(&mut self, source: &str) -> io::Result<()> {
        self.apply_mask(0, source)
    }

    pub fn handle_stream_frame(&mut self, frame: &Frame, source: &str) -> io::Result<Option<Frame>> {
        if source != "udp" && matches!(frame.msg_type, MsgType::KeyState | MsgType::ReleaseAll) {
            self.udp_owns_keys = false;
            self.last_udp_activity = None;
        }
        match frame.msg_type {
            MsgType::KeyState => {
                self.apply_mask(frame.state_mask, source)?;
                Ok(None)
            }
            MsgType::ReleaseAll => {
                self.release_all(source)?;
                Ok(None)
            }
            MsgType::Ping => Ok(Some(Frame::pong_from(frame))),
            MsgType::Pong => Ok(None),
        }
    }

    pub fn handle_udp_frame(&mut self, frame: &Frame, source: &str) -> io::Result<Option<Frame>> {
        let idle_long = self
            .last_udp_activity
            .map(|t| t.elapsed() >= Duration::from_secs(2))
            .unwrap_or(true);
        self.last_udp_activity = Some(Instant::now());

        if matches!(frame.msg_type, MsgType::KeyState | MsgType::ReleaseAll) {
            if let Some(prev) = self.last_udp_seq {
                // Allow wrap-around while rejecting stale packets; only allow seq==1 reset after idle/high prev
                let delta = frame.seq.wrapping_sub(prev);
                if delta == 0 || delta > 0x8000_0000 {
                    let is_client_restart = frame.seq == 1 && (idle_long || prev > 16);
                    if !is_client_restart {
                        return Ok(None);
                    }
                }
            }
            self.last_udp_seq = Some(frame.seq);
        }
        let res = self.handle_stream_frame(frame, source)?;
        match frame.msg_type {
            MsgType::KeyState => self.udp_owns_keys = self.current_mask != 0,
            MsgType::ReleaseAll => self.udp_owns_keys = false,
            _ => {}
        }
        Ok(res)
    }

    pub fn check_udp_watchdog(&mut self, timeout: Duration) -> io::Result<()> {
        if self.udp_owns_keys && self.current_mask != 0 {
            if let Some(last) = self.last_udp_activity {
                if last.elapsed() >= timeout {
                    self.udp_owns_keys = false;
                    self.last_udp_activity = None;
                    self.release_all("udp-watchdog")?;
                }
            }
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::{Arc, Mutex};

    #[test]
    fn single_finger_alternation() {
        let mut sm = OsuStateMachine::new(0);
        assert_eq!(sm.on_pointer_down(0, 1000), Some(0b01)); // K1
        assert_eq!(sm.on_pointer_up(0, 2000), Some(0b00));
        assert_eq!(sm.on_pointer_down(0, 3000), Some(0b10)); // K2
        assert_eq!(sm.on_pointer_up(0, 4000), Some(0b00));
        assert_eq!(sm.on_pointer_down(5, 5000), Some(0b01)); // K1
        assert_eq!(sm.on_pointer_up(5, 6000), Some(0b00));
    }

    #[test]
    fn two_finger_chord_and_third_ignored() {
        let mut sm = OsuStateMachine::new(0);
        assert_eq!(sm.on_pointer_down(1, 1000), Some(0b01)); // K1 held
        assert_eq!(sm.on_pointer_down(2, 1500), Some(0b11)); // K2 pressed while K1 held
        assert_eq!(sm.on_pointer_down(3, 1800), None); // 3rd finger strictly ignored
        assert_eq!(sm.on_pointer_up(3, 1900), None); // 3rd finger release ignored
        assert_eq!(sm.on_pointer_up(1, 2000), Some(0b10)); // K1 released, K2 still held
        assert_eq!(sm.on_pointer_down(4, 2500), Some(0b11)); // New finger takes free K1
        assert_eq!(sm.reset(), 0);
        assert_eq!(sm.mask(), 0);
    }

    #[test]
    fn debounce_blocks_rapid_retrigger() {
        let mut sm = OsuStateMachine::new(5_000); // 5ms
        assert_eq!(sm.on_pointer_down(1, 10_000), Some(0b01)); // K1
        assert_eq!(sm.on_pointer_up(1, 11_000), Some(0b00));
        assert_eq!(sm.on_pointer_down(1, 12_000), Some(0b10)); // K2 (not debounced)
        assert_eq!(sm.on_pointer_up(1, 13_000), Some(0b00));
        // K1 last changed at 11_000; 14_000 - 11_000 = 3_000 < 5_000 -> blocked
        assert_eq!(sm.on_pointer_down(1, 14_000), None);
        // After 5ms (17_000 - 11_000 = 6_000) -> allowed
        assert_eq!(sm.on_pointer_down(1, 17_000), Some(0b01));
    }

    struct MockVkb {
        log: Arc<Mutex<Vec<(bool, bool)>>>,
    }

    impl VirtualKeyboard for MockVkb {
        fn set_keys(&mut self, k1_down: bool, k2_down: bool) -> io::Result<()> {
            self.log.lock().unwrap().push((k1_down, k2_down));
            Ok(())
        }
    }

    #[test]
    fn dispatcher_filters_udp_out_of_order() {
        let log = Arc::new(Mutex::new(Vec::new()));
        let mut disp = KeyStateDispatcher::new(Box::new(MockVkb { log: log.clone() }), false);

        disp.handle_udp_frame(
            &Frame {
                msg_type: MsgType::KeyState,
                state_mask: 0x01,
                seq: 3,
                timestamp_us: 1,
            },
            "udp",
        )
        .unwrap();
        // Stale packet seq=2 must be ignored
        disp.handle_udp_frame(
            &Frame {
                msg_type: MsgType::KeyState,
                state_mask: 0x00,
                seq: 2,
                timestamp_us: 1,
            },
            "udp",
        )
        .unwrap();
        assert_eq!(disp.current_mask(), 0x01);
        assert_eq!(*log.lock().unwrap(), vec![(true, false)]);
    }

    #[test]
    fn udp_watchdog_does_not_interrupt_tcp_or_usb_hold() {
        let log = Arc::new(Mutex::new(Vec::new()));
        let mut disp = KeyStateDispatcher::new(Box::new(MockVkb { log: log.clone() }), false);

        // Prior UDP activity leaves last_udp_activity populated, then releases
        disp.handle_udp_frame(
            &Frame {
                msg_type: MsgType::KeyState,
                state_mask: 0x01,
                seq: 1,
                timestamp_us: 1,
            },
            "udp",
        )
        .unwrap();
        disp.handle_udp_frame(
            &Frame {
                msg_type: MsgType::ReleaseAll,
                state_mask: 0x00,
                seq: 2,
                timestamp_us: 2,
            },
            "udp",
        )
        .unwrap();

        // Switch to USB AOA (or TCP) long hold; watchdog must NOT release it
        disp.handle_stream_frame(
            &Frame {
                msg_type: MsgType::KeyState,
                state_mask: 0x01,
                seq: 1,
                timestamp_us: 3,
            },
            "usb-aoa",
        )
        .unwrap();
        disp.check_udp_watchdog(Duration::ZERO).unwrap();
        assert_eq!(disp.current_mask(), 0x01);

        // Even if a stray UDP PING refreshes last_udp_activity while TCP holds a key,
        // watchdog must NOT claim ownership or release TCP's key
        disp.handle_udp_frame(
            &Frame {
                msg_type: MsgType::Ping,
                state_mask: 0x00,
                seq: 3,
                timestamp_us: 4,
            },
            "udp",
        )
        .unwrap();
        disp.check_udp_watchdog(Duration::ZERO).unwrap();
        assert_eq!(disp.current_mask(), 0x01);

        // Switch back to UDP hold; watchdog SHOULD release when timed out
        disp.handle_udp_frame(
            &Frame {
                msg_type: MsgType::KeyState,
                state_mask: 0x02,
                seq: 4,
                timestamp_us: 5,
            },
            "udp",
        )
        .unwrap();
        disp.check_udp_watchdog(Duration::ZERO).unwrap();
        assert_eq!(disp.current_mask(), 0x00);
    }
}
