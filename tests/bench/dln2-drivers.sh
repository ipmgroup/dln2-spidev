#!/bin/sh
# Pick the SPI/I2C host drivers for the DLN2 adapter.
#   dln2-drivers.sh stock   in-tree spi-dln2 / i2c-dln2
#   dln2-drivers.sh batch   spi-dln2x / i2c-dln2x from batch/
# dln2-spidev is reloaded on top with max_speed_hz=5681818.
set -e
KO=${KO:-/home/andrew/.hermes/cache/scratch/cb/module/batch}
modprobe -r dln2_spidev 2>/dev/null || true
rmmod spi_dln2x i2c_dln2x 2>/dev/null || true
modprobe -r spi_dln2 i2c_dln2 2>/dev/null || true
case "$1" in
stock)
    modprobe spi-dln2
    modprobe i2c-dln2
    ;;
batch)
    insmod "$KO/spi-dln2x.ko"
    insmod "$KO/i2c-dln2x.ko"
    ;;
*)
    echo "usage: $0 stock|batch" >&2
    exit 2
    ;;
esac
modprobe dln2-spidev max_speed_hz=5681818
sleep 1
for d in /sys/bus/platform/devices/dln2-spi.* /sys/bus/platform/devices/dln2-i2c.*; do
    echo "$(basename "$d") -> $(basename "$(readlink -f "$d/driver")")"
done
chmod 0666 /sys/module/spi_dln2x/parameters/batch 2>/dev/null || true
