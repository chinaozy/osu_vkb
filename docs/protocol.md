# osu_vkb Wire Protocol & State Machine Specification

## 1. Overview

`osu_vkb` uses a fixed **12-byte little-endian** binary frame across all transports:
- **USB AOA (Android Open Accessory)**: Bulk IN / Bulk OUT endpoints
- **ADB Wired TCP**: Raw TCP with `TCP_NODELAY` & `IPTOS_LOWDELAY` (default port `29290`)
- **LAN UDP**: Raw UDP with `IPTOS_LOWDELAY` (default port `29291`)
- **WebSocket**: Binary WebSocket frames at `/ws` (default HTTP/WS port `29292`)

Sending the full 2-bit `state_mask` in every `KEY_STATE` frame instead of incremental press/release events guarantees self-healing state under UDP packet loss and eliminates stuck keys.

---

## 2. Binary Frame Layout (12 bytes, Little-Endian)

| Offset | Size | Type | Field | Description |
|---|---|---|---|---|
| `0` | 2 | `u16` | `magic` | `0x564B` (wire bytes `[0x4B, 0x56]`, ASCII `"KV"` reversed) |
| `2` | 1 | `u8` | `msg_type` | `0x01` = `KEY_STATE`, `0x02` = `PING`, `0x03` = `PONG`, `0x04` = `RELEASE_ALL` |
| `3` | 1 | `u8` | `state_mask` | `bit 0` (0x01) = K1 pressed, `bit 1` (0x02) = K2 pressed, bits 2..7 = 0 |
| `4` | 4 | `u32` | `seq` | Monotonically increasing sequence number per session |
| `8` | 4 | `u32` | `timestamp_us` | Client monotonic timestamp in microseconds (truncated to `u32`), echoed verbatim in `PONG` |

### Message Types
- `0x01` (`KEY_STATE`): Updates virtual keyboard keys according to `state_mask`.
- `0x02` (`PING`): Keep-alive and RTT probe; receiver immediately responds with `0x03` (`PONG`) copying `seq` and `timestamp_us`.
- `0x03` (`PONG`): Receiver-to-client echo for RTT calculation.
- `0x04` (`RELEASE_ALL`): Forces `state_mask = 0x00` (all keys released). Sent on focus loss, pause, settings open, or clean disconnect.

### Reliability & Watchdog Rules
- **Stream Transports (TCP / USB AOA)**: `FrameDecoder` scans for magic `[0x4B, 0x56]` to re-synchronize if needed. Disconnection immediately releases all keys.
- **Datagram Transport (UDP)**: Packets with `seq <= last_seq` (with wrap-around handling) are dropped as stale/out-of-order. If any key remains pressed and no packet arrives for **3 seconds**, the receiver watchdog forces `state_mask = 0`.
- **WebSocket**: Binary frames of 12 bytes; socket close/error releases all keys.

---

## 3. osu! std Full-Screen 2-Finger Alternation State Machine

State:
- `k1_pointer: Option<i32>` (initially `None`)
- `k2_pointer: Option<i32>` (initially `None`)
- `last_key: Key` (initially `K2`, so the very first tap triggers `K1`)
- `debounce_us: u64` (default `0`, zero software debounce)

Transitions:
1. **`on_pointer_down(id, now_us)`**:
   - If `id` is already bound to `K1` or `K2`: ignore.
   - If both `K1` and `K2` are free: choose `target = !last_key` (strict `K1 -> K2 -> K1 -> K2` alternation on single-finger taps).
   - Else if exactly one key is free: choose that free key (allows holding `K1` with finger 1 while tapping `K2` with finger 2).
   - Else (both `K1` and `K2` occupied): **strictly ignore** 3rd and subsequent fingers.
   - If `debounce_us > 0` and `(now_us - last_change_us[target]) < debounce_us`: ignore.
   - Bind `id` to `target`, set `last_key = target`, record `last_change_us[target] = now_us`, emit `KEY_STATE(state_mask)`.
2. **`on_pointer_up(id, now_us)` / `on_pointer_cancel(id, now_us)`**:
   - Find which key (`K1` or `K2`) is bound to `id`. If none (e.g., an ignored 3rd finger), ignore.
   - Release that key (`None`), update `last_change_us[key] = now_us`, emit `KEY_STATE(state_mask)`.
3. **`reset()`**:
   - Clear `k1_pointer = None`, `k2_pointer = None`, emit `RELEASE_ALL` (`state_mask = 0`).

---

## 4. USB AOA (Android Open Accessory) Handshake

- **Accessory Identification Strings** (AOA control request `52`):
  - Manufacturer (`0`): `"osu_vkb"`
  - Model (`1`): `"osu-vkb-receiver"`
  - Description (`2`): `"Low-latency osu! std virtual 2-key keyboard"`
  - Version (`3`): `"1.0"`
  - URI (`4`): `"https://github.com/osu-vkb/osu_vkb"`
  - Serial (`5`): `"OSU-VKB-0001"`
- **AOA PIDs**: `0x18D1:0x2D00` (Accessory) and `0x18D1:0x2D01` (Accessory + ADB).
- Once switched to AOA mode, Interface `0` Bulk IN / Bulk OUT endpoints carry raw 12-byte frames directly.
