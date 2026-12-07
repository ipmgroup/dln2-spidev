# dln2-spidev

Kernel module that creates a `/dev/spidevB.C` node on the SPI controller of a DLN-2 USB adapter.

The in-tree `spi-dln2` driver registers a controller but does not describe a device on it. On x86 there is no device tree, so no `/dev/spidev*` node appears without this module. Linux 6.x/7.0 removed the name `spidev` from the `spidev` driver's id table, so a modalias alone is not enough: this module sets `driver_override=spidev` before registering the device.

Tested with a Raspberry Pi Pico running [pico-usb-io-board](https://github.com/notro/pico-usb-io-board) (USB id `1d50:6170`) and a Heltec HT-RA62 module (SX1262).

## Build requirements

The headers must match the running kernel:

```sh
sudo apt install build-essential cmake linux-headers-$(uname -r) python3 cargo
```

`linux-headers-$(uname -r)` provides `/lib/modules/$(uname -r)/build`. CMake cannot find the kernel build tree without it.

## Build

The build uses CMake and a separate directory. Binaries are not written into the repository root: `dln2-spidev.ko` is `build/module/dln2-spidev.ko`, the C test is `build/sx1262_status`, and the Rust test is `build/sx1262-rust/release/sx1262_status`. Configuring inside the source tree is rejected. `cargo` is optional; without it CMake still builds the module and the C test.

```sh
cmake -S . -B build
cmake --build build
```

Another kernel, or another headers directory:

```sh
cmake -S . -B build -DKERNEL_DIR=/lib/modules/OTHER-VERSION/build
cmake --build build
```

Clean:

```sh
cmake --build build --target clean
rm -rf build
```

`clean` removes the test and `build/module`. `rm -rf build` removes the whole build directory.

## Install

Run `cmake --install` as root. It does four things:

1. `modules_install` copies `dln2-spidev.ko` from `build/module/` into `/lib/modules/$(uname -r)/updates/` (or the neighbouring extra/updates directory the kernel chooses).
2. Copies `dln2-spidev.conf` to `/etc/modprobe.d/dln2-spidev.conf`. That file contains `softdep spi-dln2 post: dln2-spidev`, so modprobe loads this module after `spi-dln2`.
3. Copies `udev/99-dln2-pico.rules` to `/etc/udev/rules.d/99-dln2-pico.rules`.
4. Runs `depmod -a` and reloads the udev rules.

```sh
sudo cmake --install build
```

After a kernel upgrade, recreate `build` against the new headers and install again. `modules_install` targets the kernel the module was built for.

The kernel may log `module verification failed: signature and/or required key missing`. With Secure Boot off, an unsigned out-of-tree module still loads and taints the kernel. With Secure Boot on, the kernel refuses the module until it is signed with the machine key.

### Pico USB id

The in-tree `dln2` driver only matches Diolan `a257:2013`. The Pico USB I/O Board enumerates as OpenMoko `1d50:6170`, so the driver ignores it until that id is registered. On plug-in the udev rule runs:

```sh
modprobe dln2
echo 1d50 6170 > /sys/bus/usb/drivers/dln2/new_id
modprobe spi-dln2
modprobe gpio-dln2
```

`new_id` makes the already loaded `dln2` driver accept this USB id. Writing it again (the id is already known) is harmless: the rule hides the "file exists" error. The softdep in `/etc/modprobe.d/dln2-spidev.conf` then loads `dln2-spidev` after `spi-dln2`.

The same steps by hand, if the board was plugged in before the rule was installed:

```sh
sudo modprobe dln2
echo 1d50 6170 | sudo tee /sys/bus/usb/drivers/dln2/new_id
sudo modprobe spi-dln2 gpio-dln2 dln2-spidev
```

Check:

```sh
lsusb -d 1d50:6170
ls -l /dev/spidev*
ls /sys/bus/spi/devices
dmesg | grep dln2-spi
```

Expect a `/dev/spidev0.0` node and the line `added spidev as spi0.0`. `/sys/bus/spi/devices/spi0.0/driver` should point at the `spidev` driver.

The udev rule gives that `spidev` node and the board's gpiochip to the `plugdev` group, mode `0660`. On Debian and Ubuntu desktop users are already in `plugdev`; check with `id -nG`, otherwise add the user once and log in again:

```sh
sudo usermod -aG plugdev "$USER"
```

`spidevN` and `gpiochipN` are numbered in plug-in order. The rule also creates links named by the board's USB serial number, which stay the same:

```sh
ls -l /dev/dln2/
# spidev-E660583883589630 -> ../spidev0.0
# gpiochip-E660583883589630 -> ../gpiochip3
```

## Remove

```sh
sudo rmmod dln2_spidev
sudo rm -f /lib/modules/"$(uname -r)"/updates/dln2-spidev.ko \
           /etc/modprobe.d/dln2-spidev.conf \
           /etc/udev/rules.d/99-dln2-pico.rules
sudo depmod -a
sudo udevadm control --reload-rules
```

In `lsmod` the module name is `dln2_spidev` (the hyphen becomes an underscore). The `updates` directory may have a different name; if `rm` does not find the file, `modinfo dln2-spidev` prints the path.

## HT-RA62 (SX1262) test

Three programs in `tests/sx1262` do the same check. Each resets the chip on GP20, then reads `GetStatus` and the sync word from `/dev/spidevN.0`. The exit status is 0 only when the chip mode is STDBY_RC (2) and the sync word is `0x1424`. Those are the SX126x values immediately after reset.

| Program | How it talks to spidev |
|---|---|
| `build/sx1262_status` | C, `SPI_IOC_MESSAGE` |
| `tests/sx1262/sx1262_status.py` | Python, the same ioctls |
| `build/sx1262-rust/release/sx1262_status` | Rust `spidev` crate |

The C and Rust tests are built by `cmake --build build`. Run them as a user in the `plugdev` group (see above):

```sh
./build/sx1262_status
python3 tests/sx1262/sx1262_status.py
./build/sx1262-rust/release/sx1262_status
```

A successful run ends with `SX1262 present` and looks like this:

```text
GetStatus
  tx c0 00
  rx aa 2a
  status=0x2a mode=2 (expect mode 2, STDBY_RC)
ReadRegister sync word 0x0740
  tx 1d 07 40 00 00 00
  rx aa aa aa aa 14 24
  sync=0x1424 (expect 0x1424)
SX1262 present
```

`0x00` or `0xFF` on every MISO byte means the chip did not answer: no power, RST held low, or MISO and MOSI swapped.

### SPI clock

On this HT-RA62 the highest SCK with no byte errors is **5681818 Hz** (125 MHz / 22). At that clock, `GetStatus` and a 32-byte read from `0x0740` matched the reference on every one of 50 runs: status `aa 2a`, sync word `14 24`.

Linux clamps each transfer to the device's `max_speed_hz`, which defaults to 1 MHz. Raise it before requesting this clock:

```sh
sudo modprobe dln2-spidev max_speed_hz=5681818
```

### Wiring: Pico IO board to HT-RA62

The Pico is oriented with the USB connector at the top. The firmware SPI port is SPI0.

| Signal | Pico | HT-RA62 |
|---|---|---|
| 3.3 V | pin 36, `3V3` | pin 3, `3V3` |
| GND | pin 23, any `GND` | pin 2, 9, or 16, `GND` |
| SCK | pin 24, `GP18` | pin 12, `SCK` |
| MOSI | pin 25, `GP19` | pin 14, `MOSI` |
| MISO | pin 21, `GP16` | pin 13, `MISO` |
| CS | pin 22, `GP17` | pin 15, `NSS` |
| RST | pin 26, `GP20` | pin 4, `RST` |

Power the module only from pin 36. Do not connect pin 40 (`VBUS`, 5 V) to the module. `BUSY`, `DIO1`–`DIO3`, `TXEN`, and `RXEN` are not required for this test.

## Module parameters

Set at load time and not writable afterwards (`0444`):

| Parameter | Default | Meaning |
|---|---|---|
| `modalias` | `spidev` | device modalias string |
| `max_speed_hz` | `1000000` | maximum clock, Hz |
| `mode` | `0` | SPI mode 0–3 |
| `num_cs` | `1` | how many chip selects to expose, capped by the controller and by 8 |

Example:

```sh
sudo modprobe dln2-spidev max_speed_hz=5681818 mode=0
```
