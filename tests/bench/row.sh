#!/bin/sh
# One matrix row: flash a firmware image, then run spi_bench and the mLRS
# link at 19 and 31 Hz (cold start) plus the 31 Hz switch on a live link.
#   row.sh ROWNAME main|batch [--flight]
# Driver set (stock / batch) is chosen beforehand with dln2-drivers.sh.
set -e
cd "$(dirname "$0")"
row=$1 fw=$2 flight=$3
S=/dev/dln2/spidev-E461184767383321
G=/dev/dln2/gpiochip-E461184767383321
R=results
mkdir -p $R

pkill -f "^[^ ]*mlrs-tx(-head|-fixed)? " 2>/dev/null || true   # an open DIO1 line blocks the USB disconnect
sleep 1
timeout 60 ~/.local/bin/ocd-rp2040 -c "program fw/dln2-$fw.elf verify reset exit" 2>&1 | grep -E "Verified|rror"
for i in $(seq 30); do [ -e $S ] && break; sleep 1; done
sleep 2
drv=$(basename "$(readlink -f /sys/bus/platform/devices/dln2-spi.*/driver)")
echo "row $row fw=$fw driver=$drv" | tee $R/$row.txt

../../build/sx1262_status >/dev/null 2>&1 || true
/home/andrew/.hermes/cache/scratch/cb/spi_bench -s $S -g $G -n 300 | tee -a $R/$row.txt || true
/home/andrew/.hermes/cache/scratch/cb/spi_bench -s $S -g $G -n 300 -f 1000000 | sed -n 2,3p | sed 's/^/1MHz /' | tee -a $R/$row.txt || true

python3 link_run.py $row-19-cold --mode 19 --secs 45 --txbin mlrs-tx-fixed | tee -a $R/runs.jsonl
python3 link_run.py $row-31-cold --mode 31 --secs 45 --txbin mlrs-tx-fixed $flight | tee -a $R/runs.jsonl
python3 link_run.py $row-31-switch --mode 31 --switch --secs 45 --txbin mlrs-tx-fixed | tee -a $R/runs.jsonl
python3 link_run.py $row-31-switch-head --mode 31 --switch --secs 30 --txbin mlrs-tx-head | tee -a $R/runs.jsonl
