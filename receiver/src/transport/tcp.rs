use std::io::{Read, Write};
use std::net::{TcpListener, TcpStream};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::Duration;

use crate::protocol::FrameDecoder;
use crate::state::KeyStateDispatcher;
use crate::transport::set_low_latency_ip_tos;

pub fn spawn_tcp_server(
    port: u16,
    dispatcher: Arc<Mutex<KeyStateDispatcher>>,
    running: Arc<AtomicBool>,
) -> std::io::Result<thread::JoinHandle<()>> {
    let listener = TcpListener::bind(("0.0.0.0", port))?;
    listener.set_nonblocking(true)?;

    Ok(thread::spawn(move || {
        while running.load(Ordering::Relaxed) {
            match listener.accept() {
                Ok((stream, addr)) => {
                    let disp = Arc::clone(&dispatcher);
                    let run = Arc::clone(&running);
                    thread::spawn(move || handle_client(stream, addr.to_string(), disp, run));
                }
                Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => {
                    thread::sleep(Duration::from_millis(20));
                }
                Err(e) => {
                    eprintln!("[tcp] accept error: {e}");
                    thread::sleep(Duration::from_millis(100));
                }
            }
        }
    }))
}

fn handle_client(
    mut stream: TcpStream,
    peer: String,
    dispatcher: Arc<Mutex<KeyStateDispatcher>>,
    running: Arc<AtomicBool>,
) {
    let _ = stream.set_nodelay(true);
    let _ = stream.set_nonblocking(false);
    let _ = stream.set_read_timeout(Some(Duration::from_millis(250)));
    set_low_latency_ip_tos(&stream);

    eprintln!("[tcp] client connected: {peer}");
    let mut decoder = FrameDecoder::new();
    let mut buf = [0u8; 512];
    let mut replies = Vec::new();

    while running.load(Ordering::Relaxed) {
        match stream.read(&mut buf) {
            Ok(0) => break,
            Ok(n) => {
                replies.clear();
                {
                    let mut guard = dispatcher.lock().unwrap();
                    decoder.push_and_drain(&buf[..n], |frame| {
                        if let Ok(Some(pong)) = guard.handle_stream_frame(&frame, "tcp") {
                            replies.push(pong);
                        }
                    });
                }
                for pong in &replies {
                    if stream.write_all(&pong.encode()).is_err() {
                        break;
                    }
                }
            }
            Err(e)
                if e.kind() == std::io::ErrorKind::WouldBlock
                    || e.kind() == std::io::ErrorKind::TimedOut =>
            {
                continue;
            }
            Err(_) => break,
        }
    }

    if let Ok(mut guard) = dispatcher.lock() {
        let _ = guard.release_all("tcp-disconnect");
    }
    eprintln!("[tcp] client disconnected: {peer}");
}
