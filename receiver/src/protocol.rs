pub const MAGIC: u16 = 0x564B;
pub const MAGIC_BYTES: [u8; 2] = MAGIC.to_le_bytes(); // [0x4B, 0x56]
pub const FRAME_LEN: usize = 12;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
pub enum MsgType {
    KeyState = 0x01,
    Ping = 0x02,
    Pong = 0x03,
    ReleaseAll = 0x04,
}

impl MsgType {
    pub fn from_u8(v: u8) -> Option<Self> {
        match v {
            0x01 => Some(Self::KeyState),
            0x02 => Some(Self::Ping),
            0x03 => Some(Self::Pong),
            0x04 => Some(Self::ReleaseAll),
            _ => None,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Frame {
    pub msg_type: MsgType,
    pub state_mask: u8,
    pub seq: u32,
    pub timestamp_us: u32,
}

impl Frame {
    pub fn encode(&self) -> [u8; FRAME_LEN] {
        let mut out = [0u8; FRAME_LEN];
        out[0..2].copy_from_slice(&MAGIC_BYTES);
        out[2] = self.msg_type as u8;
        out[3] = self.state_mask & 0x03;
        out[4..8].copy_from_slice(&self.seq.to_le_bytes());
        out[8..12].copy_from_slice(&self.timestamp_us.to_le_bytes());
        out
    }

    pub fn decode(bytes: &[u8]) -> Option<Self> {
        if bytes.len() < FRAME_LEN {
            return None;
        }
        if bytes[0..2] != MAGIC_BYTES {
            return None;
        }
        let msg_type = MsgType::from_u8(bytes[2])?;
        let state_mask = bytes[3] & 0x03;
        let seq = u32::from_le_bytes([bytes[4], bytes[5], bytes[6], bytes[7]]);
        let timestamp_us = u32::from_le_bytes([bytes[8], bytes[9], bytes[10], bytes[11]]);
        Some(Self {
            msg_type,
            state_mask,
            seq,
            timestamp_us,
        })
    }

    pub fn pong_from(ping: &Self) -> Self {
        Self {
            msg_type: MsgType::Pong,
            state_mask: 0,
            seq: ping.seq,
            timestamp_us: ping.timestamp_us,
        }
    }
}

/// Streaming decoder with magic-byte resynchronization for TCP / USB AOA.
#[derive(Debug, Default)]
pub struct FrameDecoder {
    buf: Vec<u8>,
}

impl FrameDecoder {
    pub fn new() -> Self {
        Self {
            buf: Vec::with_capacity(256),
        }
    }

    pub fn push_and_drain<F: FnMut(Frame)>(&mut self, data: &[u8], mut on_frame: F) {
        self.buf.extend_from_slice(data);
        loop {
            if self.buf.len() < FRAME_LEN {
                break;
            }
            if self.buf[0..2] != MAGIC_BYTES {
                if let Some(pos) = self.buf.windows(2).position(|w| w == MAGIC_BYTES) {
                    self.buf.drain(0..pos);
                } else {
                    let keep_last = if self.buf.last() == Some(&MAGIC_BYTES[0]) {
                        1
                    } else {
                        0
                    };
                    let drop_len = self.buf.len() - keep_last;
                    self.buf.drain(0..drop_len);
                    break;
                }
                if self.buf.len() < FRAME_LEN {
                    break;
                }
            }
            if let Some(frame) = Frame::decode(&self.buf[..FRAME_LEN]) {
                self.buf.drain(0..FRAME_LEN);
                on_frame(frame);
            } else {
                // Magic matched, invalid msg_type -> skip 2 bytes to resync
                self.buf.drain(0..2);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn roundtrip_encode_decode() {
        let frame = Frame {
            msg_type: MsgType::KeyState,
            state_mask: 0x03,
            seq: 42,
            timestamp_us: 123_456_789,
        };
        let bytes = frame.encode();
        assert_eq!(bytes[0..2], [0x4B, 0x56]);
        let decoded = Frame::decode(&bytes).expect("valid frame");
        assert_eq!(decoded, frame);
    }

    #[test]
    fn streaming_resync_and_split_frames() {
        let f1 = Frame {
            msg_type: MsgType::KeyState,
            state_mask: 0x01,
            seq: 1,
            timestamp_us: 100,
        }
        .encode();
        let f2 = Frame {
            msg_type: MsgType::Ping,
            state_mask: 0x00,
            seq: 2,
            timestamp_us: 200,
        }
        .encode();

        let mut payload = vec![0xFF, 0x00, 0x4B]; // garbage + partial magic
        payload.extend_from_slice(&f1);
        payload.extend_from_slice(&f2);

        let mut dec = FrameDecoder::new();
        let mut out = Vec::new();
        // Feed 3 bytes at a time to test fragmented reads
        for chunk in payload.chunks(3) {
            dec.push_and_drain(chunk, |f| out.push(f));
        }
        assert_eq!(out.len(), 2);
        assert_eq!(out[0].seq, 1);
        assert_eq!(out[0].state_mask, 0x01);
        assert_eq!(out[1].msg_type, MsgType::Ping);
        assert_eq!(out[1].seq, 2);
    }
}
