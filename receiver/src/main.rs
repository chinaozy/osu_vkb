mod protocol;
mod state;
mod transport;
mod vkb;
mod web_assets;

use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::Duration;

use clap::Parser;

use crate::state::KeyStateDispatcher;
use crate::vkb::linux_uinput::LinuxUinputKeyboard;
use crate::vkb::{parse_key_code, DryRunKeyboard, VirtualKeyboard};

#[derive(Parser, Debug)]
#[command(
    name = "osu-vkb-receiver",
    version,
    about = "Low-latency osu! std virtual 2-key keyboard receiver (/dev/uinput + TCP/UDP/WebSocket/USB-AOA)"
)]
struct Args {
    /// Key 1 name or Linux KEY_* code (default: Z)
    #[arg(long, default_value = "Z")]
    k1: String,

    /// Key 2 name or Linux KEY_* code (default: X)
    #[arg(long, default_value = "X")]
    k2: String,

    /// Raw TCP port for wired ADB reverse (default: 29290)
    #[arg(long, default_value_t = 29290)]
    tcp_port: u16,

    /// Raw UDP port for wireless LAN (default: 29291)
    #[arg(long, default_value_t = 29291)]
    udp_port: u16,

    /// HTTP + WebSocket port for embedded Web client (default: 29292)
    #[arg(long, default_value_t = 29292)]
    web_port: u16,

    /// Disable native USB AOA host daemon
    #[arg(long)]
    no_usb_aoa: bool,

    /// Automatically probe candidate Android USB devices and switch them into AOA mode
    #[arg(long)]
    usb_aoa_auto_switch: bool,

    /// Do not open /dev/uinput (useful in CI/headless testing without uinput)
    #[arg(long)]
    dry_run: bool,

    /// Print every key state transition
    #[arg(long, short)]
    verbose: bool,
}

fn main() {
    let args = Args::parse();

    let k1_code = parse_key_code(&args.k1).unwrap_or_else(|e| {
        eprintln!("Invalid --k1: {e}");
        std::process::exit(2);
    });
    let k2_code = parse_key_code(&args.k2).unwrap_or_else(|e| {
        eprintln!("Invalid --k2: {e}");
        std::process::exit(2);
    });

    let vkb: Box<dyn VirtualKeyboard> = if args.dry_run {
        eprintln!("[vkb] dry-run mode enabled (no /dev/uinput device created)");
        Box::new(DryRunKeyboard)
    } else {
        match LinuxUinputKeyboard::create(k1_code, k2_code) {
            Ok(dev) => {
                eprintln!(
                    "[vkb] created /dev/uinput device 'osu-vkb Virtual Keyboard' (K1={} code={}, K2={} code={})",
                    args.k1, k1_code, args.k2, k2_code
                );
                Box::new(dev)
            }
            Err(e) => {
                eprintln!(
                    "[vkb] failed to open /dev/uinput: {e}\nHint: run sudo ./scripts/setup-udev.sh or use --dry-run."
                );
                std::process::exit(1);
            }
        }
    };

    let dispatcher = Arc::new(Mutex::new(KeyStateDispatcher::new(vkb, args.verbose)));
    let running = Arc::new(AtomicBool::new(true));

    {
        let running = Arc::clone(&running);
        let dispatcher = Arc::clone(&dispatcher);
        ctrlc::set_handler(move || {
            running.store(false, Ordering::SeqCst);
            if let Ok(mut guard) = dispatcher.lock() {
                let _ = guard.release_all("shutdown");
            }
        })
        .expect("Failed to register Ctrl-C handler");
    }

    let tcp_handle =
        transport::tcp::spawn_tcp_server(args.tcp_port, Arc::clone(&dispatcher), Arc::clone(&running))
            .expect("Failed to bind TCP server");
    let udp_handle =
        transport::udp::spawn_udp_server(args.udp_port, Arc::clone(&dispatcher), Arc::clone(&running))
            .expect("Failed to bind UDP server");
    let web_handle =
        transport::ws_http::spawn_web_server(args.web_port, Arc::clone(&dispatcher), Arc::clone(&running))
            .expect("Failed to bind Web/WS server");

    let usb_handle = if !args.no_usb_aoa {
        Some(transport::usb_aoa::spawn_usb_aoa_daemon(
            Arc::clone(&dispatcher),
            Arc::clone(&running),
            args.usb_aoa_auto_switch,
        ))
    } else {
        None
    };

    eprintln!(
        "osu-vkb-receiver listening:\n  - Wired ADB TCP : 0.0.0.0:{}\n  - Wireless UDP  : 0.0.0.0:{}\n  - Web / WS      : http://0.0.0.0:{}\n  - USB AOA       : {}",
        args.tcp_port,
        args.udp_port,
        args.web_port,
        if args.no_usb_aoa { "disabled" } else if args.usb_aoa_auto_switch { "enabled (auto-switch)" } else { "enabled (AOA VID/PID 18d1:2d00/2d01)" }
    );

    while running.load(Ordering::Relaxed) {
        thread::sleep(Duration::from_millis(200));
    }

    eprintln!("[main] shutting down...");
    let _ = tcp_handle.join();
    let _ = udp_handle.join();
    let _ = web_handle.join();
    if let Some(h) = usb_handle {
        let _ = h.join();
    }
    if let Ok(mut guard) = dispatcher.lock() {
        let _ = guard.release_all("exit");
    };
}
