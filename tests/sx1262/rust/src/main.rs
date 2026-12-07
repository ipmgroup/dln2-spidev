// SPDX-License-Identifier: GPL-2.0
//
// Check that an HT-RA62 (SX1262) answers on a DLN2 SPI bus.
//
// RST is Pico GP20. SPI is the first /dev/spidevN.0 node, mode 0, 100 kHz,
// spoken through the spidev crate. GetStatus is 0xC0. After reset the chip
// is in STDBY_RC (mode 2) and the LoRa sync word at 0x0740 is 0x1424.
// Exit status is 0 only when both match.

use spidev::{SpiModeFlags, Spidev, SpidevOptions, SpidevTransfer};
use std::ffi::CString;
use std::io::Error;
use std::os::fd::RawFd;
use std::process::ExitCode;

const RST_OFFSET: u32 = 20;
const SPEED_HZ: u32 = 100_000;

const GPIO_GET_CHIPINFO_IOCTL: libc::c_ulong = 0x8044_b401;
const GPIO_V2_GET_LINE_IOCTL: libc::c_ulong = 0xc250_b407;
const GPIO_V2_LINE_SET_VALUES_IOCTL: libc::c_ulong = 0xc010_b40f;
const GPIO_V2_LINE_FLAG_OUTPUT: u64 = 1 << 3;
const GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES: u32 = 2;

const GPIO_REQ_SIZE: usize = 592;
const GPIO_REQ_FD_OFFSET: usize = 588;

fn die(what: &str) -> ! {
    let err = Error::last_os_error();
    eprintln!("{what}: {err}");
    std::process::exit(1);
}

fn put_u32(buf: &mut [u8], off: usize, value: u32) {
    buf[off..off + 4].copy_from_slice(&value.to_le_bytes());
}

fn put_u64(buf: &mut [u8], off: usize, value: u64) {
    buf[off..off + 8].copy_from_slice(&value.to_le_bytes());
}

fn c_string(bytes: &[u8]) -> String {
    let end = bytes.iter().position(|b| *b == 0).unwrap_or(bytes.len());
    String::from_utf8_lossy(&bytes[..end]).into_owned()
}

fn find_dln2_gpio() -> RawFd {
    let mut denied = false;
    for i in 0..16 {
        let path = format!("/dev/gpiochip{i}");
        let c_path = CString::new(path).unwrap();
        let fd = unsafe { libc::open(c_path.as_ptr(), libc::O_RDONLY) };
        if fd < 0 {
            if Error::last_os_error().kind() == std::io::ErrorKind::PermissionDenied {
                denied = true;
            }
            continue;
        }
        let mut info = [0u8; 68];
        let rc = unsafe { libc::ioctl(fd, GPIO_GET_CHIPINFO_IOCTL, info.as_mut_ptr()) };
        if rc < 0 {
            unsafe { libc::close(fd) };
            continue;
        }
        let name = c_string(&info[0..32]);
        let label = c_string(&info[32..64]);
        let lines = u32::from_le_bytes(info[64..68].try_into().unwrap());
        println!("gpiochip{i} name={name} label={label} lines={lines}");
        if lines > RST_OFFSET && (label.contains("dln2") || name.contains("dln2")) {
            return fd;
        }
        unsafe { libc::close(fd) };
    }
    if denied {
        eprintln!("permission denied opening /dev/gpiochip*");
    }
    eprintln!("no dln2 gpiochip with line {RST_OFFSET}");
    std::process::exit(1);
}

fn request_rst(chipfd: RawFd) -> RawFd {
    let mut req = [0u8; GPIO_REQ_SIZE];
    put_u32(&mut req, 0, RST_OFFSET);
    let consumer = b"sx1262-rst";
    req[256..256 + consumer.len()].copy_from_slice(consumer);
    put_u64(&mut req, 288, GPIO_V2_LINE_FLAG_OUTPUT);
    put_u32(&mut req, 296, 1);
    put_u32(&mut req, 320, GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES);
    put_u64(&mut req, 328, 1);
    put_u64(&mut req, 336, 1);
    put_u32(&mut req, 560, 1);
    let rc = unsafe { libc::ioctl(chipfd, GPIO_V2_GET_LINE_IOCTL, req.as_mut_ptr()) };
    if rc < 0 {
        die("GPIO_V2_GET_LINE");
    }
    i32::from_le_bytes(req[GPIO_REQ_FD_OFFSET..GPIO_REQ_FD_OFFSET + 4].try_into().unwrap())
}

fn set_rst(fd: RawFd, high: bool) {
    let mut vals = [0u8; 16];
    put_u64(&mut vals, 0, if high { 1 } else { 0 });
    put_u64(&mut vals, 8, 1);
    let rc = unsafe { libc::ioctl(fd, GPIO_V2_LINE_SET_VALUES_IOCTL, vals.as_mut_ptr()) };
    if rc < 0 {
        die("GPIO_V2_LINE_SET_VALUES");
    }
}

fn open_spidev() -> Spidev {
    for i in 0..8 {
        let path = format!("/dev/spidev{i}.0");
        let mut spi = match Spidev::open(&path) {
            Ok(spi) => spi,
            Err(_) => continue,
        };
        let options = SpidevOptions::new()
            .bits_per_word(8)
            .max_speed_hz(SPEED_HZ)
            .mode(SpiModeFlags::SPI_MODE_0)
            .build();
        if spi.configure(&options).is_err() {
            die("SPI_IOC_WR_MODE");
        }
        println!("spi {path}");
        return spi;
    }
    die("open spidev");
}

fn xfer(spi: &Spidev, tx: &[u8]) -> Vec<u8> {
    let mut rx = vec![0u8; tx.len()];
    let mut transfer = SpidevTransfer::read_write(tx, &mut rx);
    if spi.transfer(&mut transfer).is_err() {
        die("SPI_IOC_MESSAGE");
    }
    print!("  tx");
    for byte in tx {
        print!(" {byte:02x}");
    }
    println!();
    print!("  rx");
    for byte in &rx {
        print!(" {byte:02x}");
    }
    println!();
    rx
}

fn main() -> ExitCode {
    let chip = find_dln2_gpio();
    let rst = request_rst(chip);
    println!("RST GP{RST_OFFSET} low");
    set_rst(rst, false);
    std::thread::sleep(std::time::Duration::from_millis(5));
    println!("RST GP{RST_OFFSET} high");
    set_rst(rst, true);
    std::thread::sleep(std::time::Duration::from_millis(20));

    let spi = open_spidev();
    println!("GetStatus");
    let rx = xfer(&spi, &[0xc0, 0x00]);
    let chip_mode = (rx[1] >> 4) & 7;
    println!(
        "  status=0x{:02x} mode={chip_mode} (expect mode 2, STDBY_RC)",
        rx[1]
    );

    println!("ReadRegister sync word 0x0740");
    let rx = xfer(&spi, &[0x1d, 0x07, 0x40, 0x00, 0x00, 0x00]);
    let sync = ((rx[4] as u16) << 8) | rx[5] as u16;
    println!("  sync=0x{sync:04x} (expect 0x1424)");

    drop(spi);
    unsafe {
        libc::close(rst);
        libc::close(chip);
    }

    if chip_mode == 2 && sync == 0x1424 {
        println!("SX1262 present");
        return ExitCode::SUCCESS;
    }
    eprintln!("SX1262 not detected");
    ExitCode::from(1)
}
