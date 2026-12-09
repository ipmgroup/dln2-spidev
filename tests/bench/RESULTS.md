# DLN2 adapter bench, 2026-12-09

x86 (Ubuntu, kernel 7.0.0-44) with a pico-usb-io-board Pico (E461184767383321)
and an HT-RA62 (SX1262) on SPI0. The mLRS receiver runs on a Raspberry Pi 4
(fsg3) on its own SPI0, 868 MHz.

## What changed, and where

| # | Repository / file | Change | Effect |
|---|---|---|---|
| F1 | pico-usb-io-board `dln2.c` | Zero-length packet after a response that is a multiple of 64 bytes | SPI lengths 52, 116, 180, 244 no longer stall for 200 ms and no longer break the next call |
| F2 | pico-usb-io-board `dln2.h` | Slot buffer `256 + response header` -> 832 bytes | 255 and 256 byte transfers work |
| F3 | pico-usb-io-board `dln2-spi.c` | Wait before CS release is half an SCK period (busy-wait in cycles); it was `sleep_us(freq / 2 MHz)` | about 3 us -> about 100 ns at 5.68 MHz |
| F4 | pico-usb-io-board `dln2-spi.c` | New command `DLN2_SPI_MESSAGE` (0x0260): a whole `spi_message` per USB exchange; clock reprogrammed only when it changes | needed by K1 |
| F5 | pico-usb-io-board `dln2-i2c.c` | New command `DLN2_I2C_TRANSFER_MSGS` (0x0360): an `i2c_msg[]` per USB exchange, repeated START between messages | needed by K2; not tested (no I2C device on the bench) |
| K1 | dln2-spidev `batch/spi-dln2x.c` | In-tree `spi-dln2` plus `DLN2_SPI_MESSAGE`; falls back to per-transfer commands on older firmware; module parameter `batch` | multi-transfer messages take one USB exchange |
| K2 | dln2-spidev `batch/i2c-dln2x.c` | In-tree `i2c-dln2` plus `DLN2_I2C_TRANSFER_MSGS` | not tested |
| K3 | dln2-spidev `dln2-spidev.conf`, `udev/99-dln2-pico.rules` | blacklist the in-tree drivers, load K1/K2, `max_speed_hz=5681818`, `/dev/dln2/i2c-<serial>` | install config, not yet installed |
| M1 | mLRS `mLRS/Common/hal/linux/linux-timer.h`, `linux-uart.h` (commit 327ab14f, PR olliw42/mLRS#568) | The 1 ms tick thread and the CLI pty start once. `pstore` restarts the controller, which started a second tick thread: the Tx clock ran at 2 kHz | a mode change on a running link works |

## Rows

| Row | Pico firmware | SPI driver |
|---|---|---|
| R1 | main (182fbed), unchanged | in-tree `spi-dln2` |
| R2 | batch-transfers (F1-F5) | in-tree `spi-dln2` |
| R3 | batch-transfers | `spi-dln2x`, `batch=0` |
| R4 | batch-transfers | `spi-dln2x`, `batch=1` |

## SPI through spidev (`spi_bench`, SX1262 sync word checked on every call)

| Test | R1 | R2 | R3 | R4 |
|---|---|---|---|---|
| reg1: MESSAGE(1) 6 B, 5.68 MHz | 112 us | 108 us | 109 us | 114 us |
| reg2: MESSAGE(2) 4 B + 14 B, 5.68 MHz (ArduPilot `SPIDevice::transfer`) | 222 us | 228 us | 230 us | **146 us** |
| reg1, 1 MHz | 154 us | 160 us | 159 us | 167 us |
| reg2, 1 MHz | 356 us | 362 us | 371 us | **287 us** |
| lengths 1..256 B failed | **10** (52 53 116 117 180 181 244 245 255 256; 8 of them over 20 ms) | 0 | 0 | 0 |
| data errors | 0 | 0 | 0 | 0 |

## mLRS link, 45 s per run, LQ average / minimum, Tx and Rx

Tx binary `mlrs-tx-fixed` has M1, `mlrs-tx-head` is 300f6d28 without it.
"switch" starts both at 19 Hz, connects, then the Tx CLI sets 31 Hz and
`pstore` pushes it to the Rx while the link runs.

| Run | R1 | R2 | R3 | R4 |
|---|---|---|---|---|
| 19 Hz cold | 99.7/94, 99.6/94 | 100/100, 100/100 | 99.9/94, 99.9/94 | 100/100, 100/100 |
| 31 Hz cold | 99.7/93, 99.8/93 | 99.6/96, 99.7/96 | 99.9/96, 99.9/96 | 99.8/96, 99.8/96 |
| 31 Hz switch, with M1 | 99.9/96, 99.9/96 | 99.5/87, 99.8/96 | 99.8/96, 99.8/96 | 99.6/93, 99.8/93 |
| 31 Hz switch, without M1 | Tx search, Rx 16.5 | Tx search, Rx 16.6 | Tx search, Rx 16.4 | Tx search, Rx 16.5 |
| link drops (all runs with M1) | 0 | 0 | 0 | 0 |

SITL circle at 31 Hz on R4 with M1: climb to 14.7 m, CIRCLE, radius
0.1-20.0 m, landed; Tx LQ 99.9 average, 90 minimum during the flight.
(The first R4 flight attempt failed before takeoff: SITL's tcpclient to the
Pi does not reconnect after the Rx restarts. `link_run.py` now starts a fresh
SITL for each flight.)

## Kernel log during the runs

Counted from `journalctl -k` per run, from R2 "switch without M1" onwards
(the counter was added then). In those runs: no `USB write failed`, no `size
mismatch`, no `SPI transfer failed`; one `bad/late response` in R2.
Earlier runs were not counted.

Seen outside the measured runs:

- `size mismatch ... size 64 actual 129` with the old firmware (F1 missing).
- `WARNING: Trying to free already-free IRQ` from `linereq_release`: the Pico
  was reflashed while `mlrs-tx` held the DIO1 event line. The USB disconnect
  also blocked `lsusb` until that process exited. Stop users of the gpiochip
  before reflashing or unplugging.
- `USB write failed: -32` in a loop: two processes on the same gpio lines
  (a leftover test process), not a firmware fault.
- `bad/late response 2/0` a few times per hour: a GPIO reply came after the
  200 ms timeout. Not explained yet.

## Conclusions

- Yesterday's 31 Hz failure was M1, not USB. The same failure appears with
  every firmware and driver when the Tx is built without M1, and none appears
  with it.
- F1/F2 fix real data loss (10 of 256 lengths) that any spidev user hits.
- Batching (K1 + F4) halves the ArduPilot-style register read (222 -> 146 us
  at 5.68 MHz). Single transfers stay at one USB exchange, about 110 us.
- mLRS issues one `SPI_IOC_MESSAGE(1)` per command, so it already runs at one
  exchange per command and gains nothing from K1; 19 and 31 Hz hold LQ ~100
  on every row with M1.

Raw results: `results/runs.jsonl`, `results/R*.txt`, `results/R*.log`.

## Rerunning

Not in git: `fw/dln2-main.elf` (pico-usb-io-board 182fbed),
`fw/dln2-batch.elf` (branch batch-transfers), and `mlrs-tx-fixed` /
`mlrs-tx-head` (mLRS `tools/linux` built at 327ab14f and 300f6d28).
Choose the driver with `sudo dln2-drivers.sh stock|batch`, then
`sh row.sh NAME main|batch [--flight]`.
