#!/usr/bin/env python3
"""One mLRS link run: x86 Tx on a DLN2 Pico, Pi Rx on its own SPI.

    link_run.py NAME --mode 19|31 [--switch] [--secs 60] [--flight]

Each run starts both ends from a saved EEPROM, so no state carries over:

  cold     both EEPROMs already hold --mode, both processes start fresh
  switch   both start at 19 Hz, connect, then the Tx CLI sets --mode and
           pstore pushes it to the Rx while the link runs (what was done
           on the first 31 Hz attempt)

The Tx and Rx print one status line per second. The run records them for
--secs seconds after the mode is in effect and prints one JSON line:
LQ average and minimum on both ends, seconds in search, link drops.
--flight also flies tools/linux/circle_flight.py over the link (SITL must
already be connected to the Pi Rx) and adds its RESULT line.
"""
import argparse
import json
import os
import re
import signal
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
EEP = os.path.join(HERE, "eeprom")
MLRS = os.path.expanduser("~/src/mLRS/tools/linux")
# Adapter under test: TX_SERIAL selects the board, TX_LINES its RST/BUSY/DIO1 lines.
# Pico: E461184767383321, lines 20 21 22. STM32U5 bridge: 1B0026000250314241343920, 16 3 5.
TX_SERIAL = os.environ.get("TX_SERIAL", "E461184767383321")
TX_LINES = os.environ.get("TX_LINES", "20 21 22").split()
TX_SPI = f"/dev/dln2/spidev-{TX_SERIAL}"
TX_HZ = os.environ.get("TX_HZ", "5681818")
TX_EEP = os.path.expanduser(f"~/.config/mlrs/tx-{TX_SERIAL}.bin")
PI = "fsg3"
RX_EEP = ".config/mlrs/rx-_dev_spidev0.0.bin"
RX_CMD = ("cd ~/mLRS/tools/linux && exec ./build/mlrs-rx --spidev /dev/spidev0.0 "
          "--gpiochip /dev/gpiochip0 --rst 17 --busy 27 --dio 22 --hz 8000000 "
          "--serial tcp:5760")
TX_LOG = "/tmp/mlrs-tx.log"
STATUS = re.compile(r"(connected|search)\s+rssi\s+(-?\d+)\s+lq\s+(\d+)")


def sh(cmd, **kw):
    return subprocess.run(cmd, shell=True, check=True, **kw)


def ssh(cmd, **kw):
    return subprocess.run(["ssh", "-o", "BatchMode=yes", PI, cmd], check=True, **kw)


def stop_all():
    subprocess.run("pkill -f 'mlrs-bridge[.]py --pty'", shell=True)
    subprocess.run("pkill -f '^[^ ]*mlrs-tx(-head|-fixed)? '", shell=True)
    subprocess.run(["ssh", "-o", "BatchMode=yes", PI, "pkill -x mlrs-rx; true"])
    time.sleep(1.5)


def put_eeprom(mode):
    sh(f"cp {EEP}/tx-{mode}hz.bin {TX_EEP}")
    sh(f"scp -q {EEP}/rx-{mode}hz.bin {PI}:{RX_EEP}")


def start_rx():
    ssh(f"nohup sh -c '{RX_CMD}' > /tmp/mlrs-rx.log 2>&1 < /dev/null &")


def start_tx(binary):
    log = open(TX_LOG, "w")
    return subprocess.Popen([binary, "--spidev", TX_SPI, "--rst", TX_LINES[0],
                             "--busy", TX_LINES[1], "--dio", TX_LINES[2], "--hz", TX_HZ],
                            cwd=MLRS, stdout=log, stderr=subprocess.STDOUT,
                            stdin=subprocess.DEVNULL, start_new_session=True)


def tx_lines():
    return [m.groups() for m in STATUS.finditer(open(TX_LOG, errors="replace").read())]


def rx_lines():
    out = subprocess.run(["ssh", "-o", "BatchMode=yes", PI, "cat /tmp/mlrs-rx.log"],
                         capture_output=True, text=True).stdout
    return [m.groups() for m in STATUS.finditer(out)]


def tx_pty(kind):
    for line in open(TX_LOG, errors="replace"):
        if line.startswith(kind) and "/dev/pts/" in line:
            return line.split()[-1]
    return None


def wait_connected(timeout):
    end = time.time() + timeout
    while time.time() < end:
        t = tx_lines()
        if t and t[-1][0] == "connected":
            return True
        time.sleep(1)
    return False


def summarize(lines):
    if not lines:
        return {"n": 0}
    lq = [int(l[2]) for l in lines]
    rssi = [int(l[1]) for l in lines if l[0] == "connected"]
    drops = sum(1 for a, b in zip(lines, lines[1:]) if a[0] == "connected" and b[0] == "search")
    return {
        "n": len(lines),
        "lq_avg": round(sum(lq) / len(lq), 1),
        "lq_min": min(lq),
        "search_s": sum(1 for l in lines if l[0] == "search"),
        "drops": drops,
        "rssi": [min(rssi), max(rssi)] if rssi else None,
    }


def cli(cmds):
    sys.path.insert(0, MLRS)
    import mlrs_cli
    return mlrs_cli.run(tx_pty("cli"), cmds)


def kernel_errors(since):
    """Count DLN2 kernel errors logged since the run started."""
    out = subprocess.run(["journalctl", "-k", "--no-pager", "-o", "cat", "--since", since],
                         capture_output=True, text=True).stdout
    keys = {
        "usb_write_failed": "USB write failed",
        "bad_late": "bad/late response",
        "size_mismatch": "size mismatch",
        "spi_failed": "SPI transfer failed",
        "set_event": "failed to set event",
        "warn": "WARNING:",
    }
    return {k: out.count(v) for k, v in keys.items() if out.count(v)}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("name")
    ap.add_argument("--mode", type=int, choices=(19, 31), required=True)
    ap.add_argument("--switch", action="store_true")
    ap.add_argument("--secs", type=int, default=60)
    ap.add_argument("--flight", action="store_true")
    ap.add_argument("--txbin", default=os.path.join(MLRS, "build", "mlrs-tx"),
                    help="mlrs-tx binary, e.g. one built without the restart fix")
    a = ap.parse_args()
    t_start = time.strftime("%Y-%m-%d %H:%M:%S")

    stop_all()
    put_eeprom(19 if a.switch else a.mode)
    start_rx()
    start_tx(os.path.abspath(a.txbin))

    result = {"run": a.name, "mode": a.mode, "start": "switch" if a.switch else "cold",
              "txbin": os.path.basename(a.txbin)}
    if a.switch:
        if not wait_connected(30):
            result["error"] = "19 Hz link did not come up before the switch"
            result["kernel"] = kernel_errors(t_start)
            stop_all()
            print(json.dumps(result), flush=True)
            return 1
        reply = cli([f"p mode = {0 if a.mode == 50 else 1 if a.mode == 31 else 2}", "pstore"])
        result["switch_reply"] = "stored" in reply
        time.sleep(3)

    t_skip = len(tx_lines())
    r_skip = len(rx_lines())
    connect_deadline = time.time() + 30
    connected_at = None
    while time.time() < connect_deadline:
        t = tx_lines()[t_skip:]
        if t and t[-1][0] == "connected":
            connected_at = round(30 - (connect_deadline - time.time()), 1)
            break
        time.sleep(1)
    result["connect_s"] = connected_at

    t_skip = len(tx_lines())
    r_skip = len(rx_lines())
    time.sleep(a.secs)
    result["tx"] = summarize(tx_lines()[t_skip:])
    result["rx"] = summarize(rx_lines()[r_skip:])

    if a.flight and connected_at is not None:
        # SITL's tcpclient to the Pi Rx does not reconnect after the Rx
        # restarts, so start a fresh SITL for every flight.
        subprocess.run("pkill -f mlrs_sitl/arducopter", shell=True)
        time.sleep(2)
        os.makedirs("/tmp/mlrs-flight", exist_ok=True)
        sitl = subprocess.Popen(
            [os.path.expanduser("~/mlrs_sitl/arducopter"), "--model", "quad", "--speedup", "1",
             "--home", "-35.363261,149.165230,584,353", "--serial0", "tcp:5800",
             "--serial1", "tcpclient:192.168.0.186:5760",
             "--defaults", os.path.expanduser("~/mlrs_sitl/copter.parm") + "," +
                           os.path.expanduser("~/mlrs_sitl/sitl_mlrs.parm")],
            cwd="/tmp/mlrs-flight", stdout=open("/tmp/sitl.log", "w"), stderr=subprocess.STDOUT,
            start_new_session=True)
        time.sleep(8)
        pty = tx_pty("serial")
        bridge = subprocess.Popen([sys.executable, os.path.join(MLRS, "mlrs-bridge.py"), "--pty", pty],
                                  stdout=open("/tmp/mlrs-bridge.log", "w"), stderr=subprocess.STDOUT,
                                  start_new_session=True)
        time.sleep(3)
        fl = subprocess.run(["/usr/bin/python3", os.path.join(MLRS, "circle_flight.py")],
                            cwd=MLRS, capture_output=True, text=True, timeout=300)
        open(f"/tmp/flight-{a.name}.log", "w").write(fl.stdout + fl.stderr)
        res = [l for l in (fl.stdout + fl.stderr).splitlines() if l.startswith("RESULT") or "SystemExit" in l or l.startswith("no ") or "failed" in l]
        result["flight"] = res[-1] if res else f"exit {fl.returncode}"
        result["tx_during_flight"] = summarize(tx_lines()[t_skip:])
        os.killpg(bridge.pid, signal.SIGTERM)

    result["kernel"] = kernel_errors(t_start)
    stop_all()   # an open spidev/gpio line blocks module swaps and reflashing
    print(json.dumps(result), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
