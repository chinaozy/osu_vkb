use std::fs::{File, OpenOptions};
use std::io;
use std::os::fd::AsRawFd;
use std::os::unix::fs::OpenOptionsExt;

use super::VirtualKeyboard;

const UINPUT_MAX_NAME_SIZE: usize = 80;

// Linux <linux/uinput.h> & <linux/input-event-codes.h> ioctl definitions for x86_64/aarch64
const EV_SYN: u16 = 0x00;
const EV_KEY: u16 = 0x01;
const SYN_REPORT: u16 = 0x00;
const BUS_USB: u16 = 0x03;

// ioctl request codes on Linux
const UI_DEV_CREATE: libc::c_ulong = 0x5501;
const UI_DEV_DESTROY: libc::c_ulong = 0x5502;
const UI_DEV_SETUP: libc::c_ulong = 0x405C_5503; // _IOW('U', 3, struct uinput_setup[92 bytes])
const UI_SET_EVBIT: libc::c_ulong = 0x4004_5564; // _IOW('U', 100, int)
const UI_SET_KEYBIT: libc::c_ulong = 0x4004_5565; // _IOW('U', 101, int)

#[repr(C)]
struct InputId {
    bustype: u16,
    vendor: u16,
    product: u16,
    version: u16,
}

#[repr(C)]
struct UinputSetup {
    id: InputId,
    name: [u8; UINPUT_MAX_NAME_SIZE],
    ff_effects_max: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct InputEvent {
    time: libc::timeval,
    type_: u16,
    code: u16,
    value: i32,
}

fn ioctl_int(fd: i32, req: libc::c_ulong, val: libc::c_int) -> io::Result<()> {
    let rc = unsafe { libc::ioctl(fd, req, val) };
    if rc < 0 {
        Err(io::Error::last_os_error())
    } else {
        Ok(())
    }
}

pub struct LinuxUinputKeyboard {
    file: File,
    k1_code: u16,
    k2_code: u16,
    k1_down: bool,
    k2_down: bool,
}

impl LinuxUinputKeyboard {
    pub fn create(k1_code: u16, k2_code: u16) -> io::Result<Self> {
        let file = OpenOptions::new()
            .write(true)
            .custom_flags(libc::O_NONBLOCK)
            .open("/dev/uinput")?;

        let fd = file.as_raw_fd();
        ioctl_int(fd, UI_SET_EVBIT, EV_KEY as libc::c_int)?;
        ioctl_int(fd, UI_SET_KEYBIT, k1_code as libc::c_int)?;
        ioctl_int(fd, UI_SET_KEYBIT, k2_code as libc::c_int)?;

        let mut name = [0u8; UINPUT_MAX_NAME_SIZE];
        let label = b"osu-vkb Virtual Keyboard";
        name[..label.len()].copy_from_slice(label);

        let setup = UinputSetup {
            id: InputId {
                bustype: BUS_USB,
                vendor: 0x564B,
                product: 0x0001,
                version: 1,
            },
            name,
            ff_effects_max: 0,
        };

        let rc = unsafe { libc::ioctl(fd, UI_DEV_SETUP, &setup as *const UinputSetup) };
        if rc < 0 {
            return Err(io::Error::last_os_error());
        }
        let rc = unsafe { libc::ioctl(fd, UI_DEV_CREATE) };
        if rc < 0 {
            return Err(io::Error::last_os_error());
        }

        Ok(Self {
            file,
            k1_code,
            k2_code,
            k1_down: false,
            k2_down: false,
        })
    }

    fn make_ev(type_: u16, code: u16, value: i32) -> InputEvent {
        InputEvent {
            time: libc::timeval {
                tv_sec: 0,
                tv_usec: 0,
            },
            type_,
            code,
            value,
        }
    }
}

impl VirtualKeyboard for LinuxUinputKeyboard {
    fn set_keys(&mut self, k1_down: bool, k2_down: bool) -> io::Result<()> {
        let mut events = [Self::make_ev(0, 0, 0); 3];
        let mut count = 0usize;

        if k1_down != self.k1_down {
            events[count] = Self::make_ev(EV_KEY, self.k1_code, i32::from(k1_down));
            count += 1;
        }
        if k2_down != self.k2_down {
            events[count] = Self::make_ev(EV_KEY, self.k2_code, i32::from(k2_down));
            count += 1;
        }
        if count == 0 {
            return Ok(());
        }

        events[count] = Self::make_ev(EV_SYN, SYN_REPORT, 0);
        count += 1;

        let byte_len = count * std::mem::size_of::<InputEvent>();
        let ptr = events.as_ptr() as *const libc::c_void;
        let written = unsafe { libc::write(self.file.as_raw_fd(), ptr, byte_len) };
        if written < 0 {
            return Err(io::Error::last_os_error());
        }
        if written as usize != byte_len {
            return Err(io::Error::new(
                io::ErrorKind::WriteZero,
                "Partial write to /dev/uinput",
            ));
        }

        self.k1_down = k1_down;
        self.k2_down = k2_down;
        Ok(())
    }
}

impl Drop for LinuxUinputKeyboard {
    fn drop(&mut self) {
        let _ = self.set_keys(false, false);
        unsafe {
            libc::ioctl(self.file.as_raw_fd(), UI_DEV_DESTROY);
        }
    }
}
