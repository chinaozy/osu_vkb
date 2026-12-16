use std::io::{BufRead, BufReader, Write};
use std::net::{TcpListener, TcpStream};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::Duration;

use tungstenite::handshake::server::{Request, Response};
use tungstenite::Message;

use crate::protocol::Frame;
use crate::state::KeyStateDispatcher;
use crate::transport::set_low_latency_ip_tos;
use crate::web_assets;

pub fn spawn_web_server(
    port: u16,
    dispatcher: Arc<Mutex<KeyStateDispatcher>>,
    running: Arc<AtomicBool>,
) -> std::io::Result<thread::JoinHandle<()>> {
    let listener = TcpListener::bind(("0.0.0.0", port))?;
    listener.set_nonblocking(true)?;

    Ok(thread::spawn(move || {
        while running.load(Ordering::Relaxed) {
            match listener.accept() {
                Ok((stream, _addr)) => {
                    let disp = Arc::clone(&dispatcher);
                    let run = Arc::clone(&running);
                    thread::spawn(move || handle_http_or_ws(stream, disp, run));
                }
                Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => {
                    thread::sleep(Duration::from_millis(20));
                }
                Err(e) => {
                    eprintln!("[web] accept error: {e}");
                    thread::sleep(Duration::from_millis(100));
                }
            }
        }
    }))
}

fn handle_http_or_ws(
    stream: TcpStream,
    dispatcher: Arc<Mutex<KeyStateDispatcher>>,
    running: Arc<AtomicBool>,
) {
    let _ = stream.set_nodelay(true);
    let _ = stream.set_nonblocking(false);
    let _ = stream.set_read_timeout(Some(Duration::from_secs(2)));
    set_low_latency_ip_tos(&stream);

    // Peek initial HTTP request line + headers to distinguish WebSocket upgrade vs static GET
    let mut peek_buf = [0u8; 2048];
    let n = match stream.peek(&mut peek_buf) {
        Ok(n) if n > 0 => n,
        _ => return,
    };
    let head = String::from_utf8_lossy(&peek_buf[..n]);
    let lower = head.to_ascii_lowercase();
    let is_ws = lower.contains("upgrade: websocket");

    if is_ws {
        handle_websocket(stream, dispatcher, running);
    } else {
        handle_static_http(stream);
    }
}

fn handle_static_http(mut stream: TcpStream) {
    let mut reader = BufReader::new(&stream);
    let mut request_line = String::new();
    if reader.read_line(&mut request_line).is_err() {
        return;
    }
    // Drain headers
    loop {
        let mut line = String::new();
        match reader.read_line(&mut line) {
            Ok(0) | Err(_) => break,
            Ok(_) if line == "\r\n" || line == "\n" => break,
            Ok(_) => {}
        }
    }

    let path = request_line
        .split_whitespace()
        .nth(1)
        .unwrap_or("/")
        .split('?')
        .next()
        .unwrap_or("/");

    let (status, content_type, body) = match path {
        "/" | "/index.html" => (
            "200 OK",
            "text/html; charset=utf-8",
            web_assets::INDEX_HTML.as_bytes(),
        ),
        "/style.css" => (
            "200 OK",
            "text/css; charset=utf-8",
            web_assets::STYLE_CSS.as_bytes(),
        ),
        "/app.js" => (
            "200 OK",
            "application/javascript; charset=utf-8",
            web_assets::APP_JS.as_bytes(),
        ),
        "/health" => ("200 OK", "text/plain; charset=utf-8", b"ok".as_slice()),
        _ => ("404 Not Found", "text/plain; charset=utf-8", b"Not Found".as_slice()),
    };

    let header = format!(
        "HTTP/1.1 {status}\r\nContent-Type: {content_type}\r\nContent-Length: {}\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n",
        body.len()
    );
    let _ = stream.write_all(header.as_bytes());
    let _ = stream.write_all(body);
    let _ = stream.flush();
}

fn handle_websocket(
    stream: TcpStream,
    dispatcher: Arc<Mutex<KeyStateDispatcher>>,
    running: Arc<AtomicBool>,
) {
    let peer = stream
        .peer_addr()
        .map(|a| a.to_string())
        .unwrap_or_else(|_| "unknown".to_string());
    let _ = stream.set_read_timeout(Some(Duration::from_millis(250)));

    let mut ws = match tungstenite::accept_hdr(stream, |_req: &Request, resp: Response| Ok(resp)) {
        Ok(ws) => ws,
        Err(e) => {
            eprintln!("[ws] handshake error from {peer}: {e}");
            return;
        }
    };

    eprintln!("[ws] client connected: {peer}");
    while running.load(Ordering::Relaxed) {
        match ws.read() {
            Ok(Message::Binary(data)) => {
                if let Some(frame) = Frame::decode(&data) {
                    let reply = {
                        let mut guard = dispatcher.lock().unwrap();
                        guard.handle_stream_frame(&frame, "ws").ok().flatten()
                    };
                    if let Some(pong) = reply {
                        if ws.send(Message::Binary(pong.encode().to_vec())).is_err() {
                            break;
                        }
                    }
                }
            }
            Ok(Message::Ping(payload)) => {
                if ws.send(Message::Pong(payload)).is_err() {
                    break;
                }
            }
            Ok(Message::Close(_)) => break,
            Ok(_) => {}
            Err(tungstenite::Error::Io(ref e))
                if e.kind() == std::io::ErrorKind::WouldBlock
                    || e.kind() == std::io::ErrorKind::TimedOut =>
            {
                continue;
            }
            Err(_) => break,
        }
    }

    if let Ok(mut guard) = dispatcher.lock() {
        let _ = guard.release_all("ws-disconnect");
    }
    eprintln!("[ws] client disconnected: {peer}");
}
