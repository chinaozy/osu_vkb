pub mod tcp;
pub mod udp;
pub mod usb_aoa;
pub mod ws_http;

use std::os::fd::AsRawFd;

pub fn set_low_latency_ip_tos<T: AsRawFd>(sock: &T) {
    let tos: libc::c_int = libc::IPTOS_LOWDELAY as libc::c_int;
    unsafe {
        libc::setsockopt(
            sock.as_raw_fd(),
            libc::IPPROTO_IP,
            libc::IP_TOS,
            &tos as *const libc::c_int as *const libc::c_void,
            std::mem::size_of::<libc::c_int>() as libc::socklen_t,
        );
    }
}
