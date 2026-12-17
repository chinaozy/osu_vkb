use std::collections::HashSet;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::task::{Context, Poll, Wake, Waker};
use std::thread::{self, Thread};
use std::time::Duration;

use nusb::transfer::{Control, ControlType, Direction, EndpointType, Queue, Recipient, RequestBuffer};
use nusb::{Device, DeviceInfo};

use crate::protocol::{FrameDecoder, FRAME_LEN};
use crate::state::KeyStateDispatcher;

const GOOGLE_VID: u16 = 0x18D1;
const AOA_PID_ACCESSORY: u16 = 0x2D00;
const AOA_PID_ACCESSORY_ADB: u16 = 0x2D01;

const AOA_GET_PROTOCOL: u8 = 51;
const AOA_SEND_STRING: u8 = 52;
const AOA_START_ACCESSORY: u8 = 53;

const AOA_STRINGS: [(u16, &[u8]); 6] = [
    (0, b"osu_vkb\0"),
    (1, b"osu-vkb-receiver\0"),
    (2, b"Low-latency osu! std virtual 2-key keyboard\0"),
    (3, b"1.0\0"),
    (4, b"https://github.com/osu-vkb/osu_vkb\0"),
    (5, b"OSU-VKB-0001\0"),
];

const CANDIDATE_ANDROID_VIDS: &[u16] = &[
    0x18D1, // Google
    0x04E8, // Samsung
    0x22B8, // Motorola
    0x2717, // Xiaomi
    0x2A70, // OnePlus
    0x0BB4, // HTC
    0x12D1, // Huawei
    0x1004, // LG
    0x0FCE, // Sony
    0x2D95, // Vivo
    0x2AE5, // Fairphone / OPPO
    0x22D9, // OPPO
];

struct ThreadWaker(Thread);

impl Wake for ThreadWaker {
    fn wake(self: Arc<Self>) {
        self.0.unpark();
    }
    fn wake_by_ref(self: &Arc<Self>) {
        self.0.unpark();
    }
}

fn poll_in_queue(
    queue: &mut Queue<RequestBuffer>,
    running: &AtomicBool,
) -> Option<nusb::transfer::Completion<Vec<u8>>> {
    let waker = Waker::from(Arc::new(ThreadWaker(thread::current())));
    let mut cx = Context::from_waker(&waker);
    while running.load(Ordering::Relaxed) {
        match queue.poll_next(&mut cx) {
            Poll::Ready(completion) => return Some(completion),
            Poll::Pending => thread::park_timeout(Duration::from_millis(150)),
        }
    }
    None
}

fn poll_out_queue(
    queue: &mut Queue<Vec<u8>>,
    running: &AtomicBool,
) -> Option<nusb::transfer::Completion<nusb::transfer::ResponseBuffer>> {
    let waker = Waker::from(Arc::new(ThreadWaker(thread::current())));
    let mut cx = Context::from_waker(&waker);
    while running.load(Ordering::Relaxed) {
        match queue.poll_next(&mut cx) {
            Poll::Ready(completion) => return Some(completion),
            Poll::Pending => thread::park_timeout(Duration::from_millis(150)),
        }
    }
    None
}

fn has_hid_keyboard_interface(dev: &Device) -> bool {
    let Ok(cfg) = dev.active_configuration() else {
        return false;
    };
    for iface in cfg.interfaces() {
        for alt in iface.alt_settings() {
            if alt.class() == 0x03 && alt.subclass() == 0x01 && alt.protocol() == 0x01 {
                return true;
            }
        }
    }
    false
}

fn is_aoa_device(info: &DeviceInfo) -> bool {
    info.vendor_id() == GOOGLE_VID
        && matches!(
            info.product_id(),
            AOA_PID_ACCESSORY | AOA_PID_ACCESSORY_ADB
        )
}

fn try_switch_to_aoa(dev: &Device) -> Result<(), String> {
    let mut proto_buf = [0u8; 2];
    let n = dev
        .control_in_blocking(
            Control {
                control_type: ControlType::Vendor,
                recipient: Recipient::Device,
                request: AOA_GET_PROTOCOL,
                value: 0,
                index: 0,
            },
            &mut proto_buf,
            Duration::from_millis(500),
        )
        .map_err(|e| format!("AOA_GET_PROTOCOL failed: {e}"))?;

    if n < 2 {
        return Err("AOA_GET_PROTOCOL short response".to_string());
    }
    let version = u16::from_le_bytes(proto_buf);
    if version < 1 {
        return Err(format!("Unsupported AOA version: {version}"));
    }

    for &(index, payload) in &AOA_STRINGS {
        dev.control_out_blocking(
            Control {
                control_type: ControlType::Vendor,
                recipient: Recipient::Device,
                request: AOA_SEND_STRING,
                value: 0,
                index,
            },
            payload,
            Duration::from_millis(500),
        )
        .map_err(|e| format!("AOA_SEND_STRING[{index}] failed: {e}"))?;
    }

    dev.control_out_blocking(
        Control {
            control_type: ControlType::Vendor,
            recipient: Recipient::Device,
            request: AOA_START_ACCESSORY,
            value: 0,
            index: 0,
        },
        &[],
        Duration::from_millis(500),
    )
    .map_err(|e| format!("AOA_START_ACCESSORY failed: {e}"))?;

    Ok(())
}

fn find_bulk_endpoints(dev: &Device) -> Option<(u8, u8, u8)> {
    let cfg = dev.active_configuration().ok()?;
    let mut fallback: Option<(u8, u8, u8)> = None;
    for iface in cfg.interfaces() {
        let iface_num = iface.interface_number();
        if let Some(alt) = iface.alt_settings().next() {
            // Standard Android Open Accessory Bulk interface is Vendor Specific (0xFF/0xFF/0x00)
            // Distinct from ADB (0xFF/0x42/0x01) and HID (0x03/0x01/0x01)
            let is_aoa_class =
                alt.class() == 0xFF && alt.subclass() == 0xFF && alt.protocol() == 0x00;
            let mut ep_in = None;
            let mut ep_out = None;
            for ep in alt.endpoints() {
                if ep.transfer_type() == EndpointType::Bulk {
                    match ep.direction() {
                        Direction::In if ep_in.is_none() => ep_in = Some(ep.address()),
                        Direction::Out if ep_out.is_none() => ep_out = Some(ep.address()),
                        _ => {}
                    }
                }
            }
            if let (Some(i), Some(o)) = (ep_in, ep_out) {
                if is_aoa_class {
                    return Some((iface_num, i, o));
                }
                if iface_num == 0 && fallback.is_none() {
                    fallback = Some((iface_num, i, o));
                }
            }
        }
    }
    fallback
}

fn run_aoa_session(
    info: &DeviceInfo,
    dispatcher: &Arc<Mutex<KeyStateDispatcher>>,
    running: &AtomicBool,
) {
    let dev = match info.open() {
        Ok(d) => d,
        Err(e) => {
            eprintln!("[usb-aoa] failed to open AOA device: {e}");
            return;
        }
    };

    let (iface_num, ep_in, ep_out) = match find_bulk_endpoints(&dev) {
        Some(eps) => eps,
        None => {
            eprintln!("[usb-aoa] missing AOA bulk IN/OUT endpoints");
            return;
        }
    };

    let iface = match dev.claim_interface(iface_num) {
        Ok(i) => i,
        Err(e) => {
            eprintln!("[usb-aoa] failed to claim interface {iface_num}: {e}");
            return;
        }
    };

    eprintln!(
        "[usb-aoa] connected {:04x}:{:04x} (iface={iface_num}, ep_in=0x{ep_in:02x}, ep_out=0x{ep_out:02x})",
        info.vendor_id(),
        info.product_id()
    );

    let mut in_queue = iface.bulk_in_queue(ep_in);
    let mut out_queue = iface.bulk_out_queue(ep_out);
    // Keep 4 URB buffers queued for minimum USB frame latency
    for _ in 0..4 {
        in_queue.submit(RequestBuffer::new(64));
    }

    let mut decoder = FrameDecoder::new();
    let mut replies = Vec::new();

    while running.load(Ordering::Relaxed) {
        let Some(completion) = poll_in_queue(&mut in_queue, running) else {
            break;
        };
        if let Err(e) = completion.status {
            eprintln!("[usb-aoa] bulk IN ended: {e}");
            break;
        }

        let buf = completion.data;
        if !buf.is_empty() {
            replies.clear();
            {
                let mut guard = dispatcher.lock().unwrap();
                decoder.push_and_drain(&buf, |frame| {
                    if let Ok(Some(pong)) = guard.handle_stream_frame(&frame, "usb-aoa") {
                        replies.push(pong);
                    }
                });
            }
            for pong in &replies {
                out_queue.submit(pong.encode().to_vec());
                let _ = poll_out_queue(&mut out_queue, running);
            }
        }

        let mut reuse = buf;
        reuse.clear();
        in_queue.submit(RequestBuffer::reuse(reuse, FRAME_LEN.max(64)));
    }

    in_queue.cancel_all();
    out_queue.cancel_all();
    if let Ok(mut guard) = dispatcher.lock() {
        let _ = guard.release_all("usb-aoa-disconnect");
    }
    eprintln!("[usb-aoa] disconnected");
}

pub fn spawn_usb_aoa_daemon(
    dispatcher: Arc<Mutex<KeyStateDispatcher>>,
    running: Arc<AtomicBool>,
    auto_switch: bool,
) -> thread::JoinHandle<()> {
    thread::spawn(move || {
        let mut probed_non_aoa: HashSet<(u8, u8)> = HashSet::new();

        while running.load(Ordering::Relaxed) {
            let devices: Vec<DeviceInfo> = match nusb::list_devices() {
                Ok(iter) => iter.collect(),
                Err(e) => {
                    eprintln!("[usb-aoa] list_devices error: {e}");
                    thread::sleep(Duration::from_secs(1));
                    continue;
                }
            };

            if let Some(aoa_dev) = devices.iter().find(|d| is_aoa_device(d)) {
                run_aoa_session(aoa_dev, &dispatcher, &running);
                probed_non_aoa.clear();
                // Allow time for phone-side mode switches (e.g. AOA -> Root HID) to finish binding
                // all USB functions before auto-switch probes the re-enumerated device.
                thread::sleep(Duration::from_millis(1500));
                continue;
            }

            if auto_switch {
                for dev in &devices {
                    let key = (dev.bus_number(), dev.device_address());
                    if probed_non_aoa.contains(&key) {
                        continue;
                    }
                    if !CANDIDATE_ANDROID_VIDS.contains(&dev.vendor_id()) {
                        continue;
                    }
                    probed_non_aoa.insert(key);
                    if let Ok(opened) = dev.open() {
                        if has_hid_keyboard_interface(&opened) {
                            eprintln!(
                                "[usb-aoa] skipping {:04x}:{:04x}: Root HID keyboard interface active",
                                dev.vendor_id(),
                                dev.product_id()
                            );
                            continue;
                        }
                        match try_switch_to_aoa(&opened) {
                            Ok(()) => {
                                eprintln!(
                                    "[usb-aoa] switched {:04x}:{:04x} to AOA mode",
                                    dev.vendor_id(),
                                    dev.product_id()
                                );
                                thread::sleep(Duration::from_millis(800));
                                break;
                            }
                            Err(e) => {
                                eprintln!(
                                    "[usb-aoa] probe {:04x}:{:04x}: {e}",
                                    dev.vendor_id(),
                                    dev.product_id()
                                );
                            }
                        }
                    }
                }
            }

            thread::sleep(Duration::from_millis(750));
        }
    })
}
