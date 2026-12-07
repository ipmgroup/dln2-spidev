#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Check that an HT-RA62 (SX1262) answers on a DLN2 SPI bus.

RST is Pico GP20. SPI is the first /dev/spidevN.0 node, mode 0, 100 kHz.
GetStatus is 0xC0. After reset the chip is in STDBY_RC (mode 2) and the
LoRa sync word at 0x0740 is 0x1424. Exit status is 0 only when both match.

SPI uses the same /dev/spidev ioctls as the C test (SPI_IOC_MESSAGE).
"""

import array
import ctypes
import errno
import fcntl
import os
import struct
import sys
import time

RST_OFFSET = 20
SPEED_HZ = 100000

GPIO_GET_CHIPINFO_IOCTL = 0x8044B401
GPIO_V2_GET_LINE_IOCTL = 0xC250B407
GPIO_V2_LINE_SET_VALUES_IOCTL = 0xC010B40F
GPIO_V2_LINE_FLAG_OUTPUT = 1 << 3
GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES = 2

SPI_IOC_MESSAGE_1 = 0x40206B00
SPI_IOC_WR_MODE = 0x40016B01
SPI_IOC_WR_BITS_PER_WORD = 0x40016B03
SPI_IOC_WR_MAX_SPEED_HZ = 0x40046B04

GPIO_REQ_SIZE = 592
GPIO_REQ_FD_OFFSET = 588


class SpiIocTransfer(ctypes.Structure):
    _fields_ = [
        ("tx_buf", ctypes.c_uint64),
        ("rx_buf", ctypes.c_uint64),
        ("len", ctypes.c_uint32),
        ("speed_hz", ctypes.c_uint32),
        ("delay_usecs", ctypes.c_uint16),
        ("bits_per_word", ctypes.c_uint8),
        ("cs_change", ctypes.c_uint8),
        ("tx_nbits", ctypes.c_uint8),
        ("rx_nbits", ctypes.c_uint8),
        ("word_delay_usecs", ctypes.c_uint8),
        ("pad", ctypes.c_uint8),
    ]


def die(what, err=None):
    if err is None:
        err = OSError(ctypes.get_errno(), os.strerror(ctypes.get_errno()))
    text = getattr(err, "strerror", None) or str(err)
    print(f"{what}: {text}", file=sys.stderr)
    sys.exit(1)


def ioctl_buf(fd, request, buf):
    fcntl.ioctl(fd, request, buf, True)


def find_dln2_gpio():
    denied = False
    for i in range(16):
        path = f"/dev/gpiochip{i}"
        try:
            fd = os.open(path, os.O_RDONLY)
        except OSError as err:
            if err.errno == errno.EACCES:
                denied = True
            continue
        info = bytearray(68)
        try:
            ioctl_buf(fd, GPIO_GET_CHIPINFO_IOCTL, info)
        except OSError:
            os.close(fd)
            continue
        name = info[0:32].split(b"\0", 1)[0].decode("ascii", "replace")
        label = info[32:64].split(b"\0", 1)[0].decode("ascii", "replace")
        lines = struct.unpack_from("<I", info, 64)[0]
        print(f"gpiochip{i} name={name} label={label} lines={lines}")
        if lines > RST_OFFSET and ("dln2" in label or "dln2" in name):
            return fd
        os.close(fd)
    if denied:
        print("permission denied opening /dev/gpiochip*", file=sys.stderr)
    print(f"no dln2 gpiochip with line {RST_OFFSET}", file=sys.stderr)
    sys.exit(1)


def request_rst(chipfd):
    req = bytearray(GPIO_REQ_SIZE)
    struct.pack_into("<I", req, 0, RST_OFFSET)
    consumer = b"sx1262-rst"
    req[256:256 + len(consumer)] = consumer
    struct.pack_into("<Q", req, 288, GPIO_V2_LINE_FLAG_OUTPUT)
    struct.pack_into("<I", req, 296, 1)
    struct.pack_into("<IIQ", req, 320, GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES, 0, 1)
    struct.pack_into("<Q", req, 336, 1)
    struct.pack_into("<I", req, 560, 1)
    try:
        ioctl_buf(chipfd, GPIO_V2_GET_LINE_IOCTL, req)
    except OSError as err:
        die("GPIO_V2_GET_LINE", err)
    return struct.unpack_from("<i", req, GPIO_REQ_FD_OFFSET)[0]


def set_rst(fd, high):
    vals = struct.pack("<QQ", 1 if high else 0, 1)
    buf = bytearray(vals)
    try:
        ioctl_buf(fd, GPIO_V2_LINE_SET_VALUES_IOCTL, buf)
    except OSError as err:
        die("GPIO_V2_LINE_SET_VALUES", err)


def open_spidev():
    fd = -1
    path = ""
    for i in range(8):
        path = f"/dev/spidev{i}.0"
        try:
            fd = os.open(path, os.O_RDWR)
            break
        except OSError:
            fd = -1
    if fd < 0:
        die("open spidev")
    print(f"spi {path}")
    mode = array.array("B", [0])
    bpw = array.array("B", [8])
    speed = array.array("I", [SPEED_HZ])
    try:
        fcntl.ioctl(fd, SPI_IOC_WR_MODE, mode, True)
        fcntl.ioctl(fd, SPI_IOC_WR_BITS_PER_WORD, bpw, True)
        fcntl.ioctl(fd, SPI_IOC_WR_MAX_SPEED_HZ, speed, True)
    except OSError as err:
        die("SPI_IOC_WR_MODE", err)
    return fd


def xfer(fd, tx):
    tx_buf = ctypes.create_string_buffer(bytes(tx))
    rx_buf = ctypes.create_string_buffer(len(tx))
    tr = SpiIocTransfer()
    tr.tx_buf = ctypes.addressof(tx_buf)
    tr.rx_buf = ctypes.addressof(rx_buf)
    tr.len = len(tx)
    tr.speed_hz = SPEED_HZ
    tr.bits_per_word = 8
    try:
        fcntl.ioctl(fd, SPI_IOC_MESSAGE_1, tr)
    except OSError as err:
        die("SPI_IOC_MESSAGE", err)
    rx = rx_buf.raw
    print("  tx" + "".join(f" {b:02x}" for b in tx))
    print("  rx" + "".join(f" {b:02x}" for b in rx))
    return rx


def main():
    if ctypes.sizeof(SpiIocTransfer) != 32:
        print("spi_ioc_transfer size is wrong", file=sys.stderr)
        return 1
    chip = find_dln2_gpio()
    rst = request_rst(chip)
    print(f"RST GP{RST_OFFSET} low")
    set_rst(rst, 0)
    time.sleep(0.005)
    print(f"RST GP{RST_OFFSET} high")
    set_rst(rst, 1)
    time.sleep(0.020)

    spi = open_spidev()
    print("GetStatus")
    rx = xfer(spi, bytes([0xC0, 0x00]))
    chip_mode = (rx[1] >> 4) & 7
    print(f"  status=0x{rx[1]:02x} mode={chip_mode} (expect mode 2, STDBY_RC)")

    print("ReadRegister sync word 0x0740")
    rx = xfer(spi, bytes([0x1D, 0x07, 0x40, 0x00, 0x00, 0x00]))
    sync = (rx[4] << 8) | rx[5]
    print(f"  sync=0x{sync:04x} (expect 0x1424)")

    os.close(spi)
    os.close(rst)
    os.close(chip)

    if chip_mode == 2 and sync == 0x1424:
        print("SX1262 present")
        return 0
    print("SX1262 not detected", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
