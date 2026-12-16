use std::net::UdpSocket;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::Duration;

use crate::protocol::{Frame, FRAME_LEN};
use crate::state::KeyStateDispatcher;
use crate::transport::set_low_latency_ip_tos;

pub fn spawn_udp_server(
    port: u16,
    dispatcher: Arc<Mutex<KeyStateDispatcher>>,
    running: Arc<AtomicBool>,
) -> std::io::Result<thread::JoinHandle<()>> {
    let socket = UdpSocket::bind(("0.0.0.0", port))?;
    socket.set_read_timeout(Some(Duration::from_millis(200)))?;
    set_low_latency_ip_tos(&socket);

    Ok(thread::spawn(move || {
        let mut buf = [0u8; 256];
        let watchdog_timeout = Duration::from_secs(3);

        while running.load(Ordering::Relaxed) {
            match socket.recv_from(&mut buf) {
                Ok((n, src)) if n >= FRAME_LEN => {
                    if let Some(frame) = Frame::decode(&buf[..n]) {
                        let reply = {
                            let mut guard = dispatcher.lock().unwrap();
                            guard.handle_udp_frame(&frame, "udp").ok().flatten()
                        };
                        if let Some(pong) = reply {
                            let _ = socket.send_to(&pong.encode(), src);
                        }
                    }
                }
                Ok(_) => {}
                Err(e)
                    if e.kind() == std::io::ErrorKind::WouldBlock
                        || e.kind() == std::io::ErrorKind::TimedOut =>
                {
                    if let Ok(mut guard) = dispatcher.lock() {
                        let _ = guard.check_udp_watchdog(watchdog_timeout);
                    }
                }
                Err(e) => {
                    eprintln!("[udp] recv error: {e}");
                    thread::sleep(Duration::from_millis(50));
                }
            }
        }
    }))
}
