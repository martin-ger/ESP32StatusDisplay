#!/usr/bin/env python3
"""
Live server status on the ESP32StatusDisplay OLED.

Pushes a 5-line summary over the USB CDC JSON interface for a Linux box with
NVIDIA GPUs. With the 72x40 OLED each line is ~12 chars, so the layout is:

    line 0:  hostname            (+ "i/N" when more than one GPU)
    line 1:  CPU <pct> <load1>
    line 2:  RAM <used>/<tot>G
    line 3:  G<i> <util>% <temp>C
    line 4:  G<i> <vmem_used>/<vmem_tot>G

When the host has multiple GPUs, lines 3-4 rotate through them one per refresh
(the "i/N" on line 0 tells you which is shown).

Dependencies: pyserial (pip install pyserial), nvidia-smi on PATH.
No psutil needed - CPU/RAM come straight from /proc.

Usage:
    python3 gpu_status.py                         # /dev/ttyACM0, 2s refresh
    python3 gpu_status.py -p /dev/ttyACM1
    python3 gpu_status.py -p /dev/ttyACM1 -i 1.0  # 1s refresh
    python3 gpu_status.py --once                  # one update then exit
"""

import argparse
import json
import os
import socket
import subprocess
import sys
import time

import serial

BAUD_RATE = 115200      # USB Serial JTAG default
LINE_WIDTH = 12         # chars per line on the 72x40 panel
LINE_COUNT = 5


def fit(text: str) -> str:
    """Clamp a string to the panel width (firmware truncates too, but be tidy)."""
    return text[:LINE_WIDTH]


def find_port():
    """Best-effort auto-detect of the display's serial port.

    The /dev/ttyACM* number is not stable across reboots/replugs, so prefer the
    stable /dev/serial/by-id symlink for the Espressif USB-Serial-JTAG, then
    fall back to the first ttyACM. Returns None if nothing is found.
    """
    import glob
    for path in sorted(glob.glob("/dev/serial/by-id/*")):
        low = path.lower()
        if "espressif" in low or "jtag" in low or "usb_serial" in low:
            return path
    acms = sorted(glob.glob("/dev/ttyACM*"))
    return acms[0] if acms else None


def short_hostname() -> str:
    return socket.gethostname().split(".")[0]


def read_cpu_times():
    """Return (idle, total) jiffies from the aggregate line of /proc/stat."""
    with open("/proc/stat") as f:
        fields = f.readline().split()[1:]      # drop the "cpu" label
    vals = [int(v) for v in fields]
    idle = vals[3] + (vals[4] if len(vals) > 4 else 0)   # idle + iowait
    return idle, sum(vals)


def cpu_percent(prev):
    """CPU busy % since the previous (idle, total) sample; None on first call."""
    idle, total = read_cpu_times()
    if prev is None:
        return None, (idle, total)
    didle = idle - prev[0]
    dtotal = total - prev[1]
    pct = 0.0 if dtotal <= 0 else (1.0 - didle / dtotal) * 100.0
    return pct, (idle, total)


def mem_used_total_gb():
    """System RAM used/total in GB from /proc/meminfo."""
    info = {}
    with open("/proc/meminfo") as f:
        for line in f:
            key, _, rest = line.partition(":")
            info[key] = int(rest.split()[0])   # value in kB
    total_kb = info["MemTotal"]
    avail_kb = info.get("MemAvailable", info["MemFree"])
    used_kb = total_kb - avail_kb
    return used_kb / 1024 / 1024, total_kb / 1024 / 1024


def _num(s):
    """Parse an nvidia-smi numeric cell; None for '[N/A]', '[Not Supported]', etc."""
    s = s.strip()
    try:
        return float(s)
    except ValueError:
        return None


def query_gpus(debug=False):
    """List of per-GPU dicts via nvidia-smi; [] if unavailable or none present.

    Tolerant of integrated/unified-memory GPUs (e.g. DGX Spark GB10, Jetson)
    where fields like utilization/memory report '[N/A]'. A GPU is recognized as
    long as it has an index; missing metrics are stored as None and rendered as
    '--' rather than dropping the whole GPU.
    """
    fields = "index,name,utilization.gpu,temperature.gpu,memory.used,memory.total"
    try:
        out = subprocess.run(
            ["nvidia-smi", f"--query-gpu={fields}",
             "--format=csv,noheader,nounits"],
            capture_output=True, text=True, timeout=5,
        )
    except (FileNotFoundError, subprocess.TimeoutExpired) as e:
        if debug:
            print(f"[debug] nvidia-smi failed to run: {e}", file=sys.stderr)
        return []
    if debug:
        print(f"[debug] nvidia-smi rc={out.returncode}", file=sys.stderr)
        print(f"[debug] stdout: {out.stdout!r}", file=sys.stderr)
        if out.stderr.strip():
            print(f"[debug] stderr: {out.stderr.strip()}", file=sys.stderr)
    if out.returncode != 0:
        return []

    gpus = []
    for line in out.stdout.strip().splitlines():
        parts = [p.strip() for p in line.split(",")]
        if len(parts) != 6:
            continue
        try:
            index = int(parts[0])
        except ValueError:
            continue                       # no usable index -> not a GPU row
        gpus.append({
            "index": index,
            "name": parts[1],
            "util": _num(parts[2]),
            "temp": _num(parts[3]),
            "mem_used_mib": _num(parts[4]),
            "mem_total_mib": _num(parts[5]),
        })
    return gpus


def build_lines(cpu_pct, gpus, gpu_pos):
    """Compose the 5 OLED lines for the current refresh."""
    host = short_hostname()
    ngpu = len(gpus)

    # Line 0: hostname, plus a 1-based "pos/N" indicator when multiple GPUs.
    if ngpu > 1:
        line0 = fit(f"{host} {gpu_pos + 1}/{ngpu}")
    else:
        line0 = fit(host)

    # Line 1: CPU busy % and 1-minute load average.
    load1 = os.getloadavg()[0]
    cpu_str = "--" if cpu_pct is None else f"{cpu_pct:.0f}%"
    line1 = fit(f"CPU {cpu_str} {load1:.1f}")

    # Line 2: system RAM used/total in GB.
    used_gb, total_gb = mem_used_total_gb()
    line2 = fit(f"RAM {used_gb:.0f}/{total_gb:.0f}G")

    # Lines 3-4: the currently selected GPU (rotates over refreshes).
    # Metrics may be None on integrated GPUs (DGX Spark / Jetson) -> show "--".
    if ngpu == 0:
        line3, line4 = "No GPU", ""
    else:
        g = gpus[gpu_pos]
        i = g["index"]
        util = "--" if g["util"] is None else f"{g['util']:.0f}%"
        temp = "--" if g["temp"] is None else f"{g['temp']:.0f}C"
        line3 = fit(f"G{i} {util} {temp}")

        vu, vt = g["mem_used_mib"], g["mem_total_mib"]
        if vu is None or vt is None:
            # Unified-memory GPU (DGX Spark GB10, Jetson): no separate VRAM, so
            # show the (short) GPU name instead - the system RAM line already
            # covers the shared memory.
            short = g["name"].replace("NVIDIA ", "").strip()
            line4 = fit(f"G{i} {short}")
        else:
            line4 = fit(f"G{i} {vu / 1024:.0f}/{vt / 1024:.0f}G")

    return [line0, line1, line2, line3, line4]


def send(ser, lines):
    payload = {"lines": lines}
    ser.write((json.dumps(payload) + "\n").encode())
    ser.flush()


def resolve_port(port_arg):
    """A usable port path right now, or None. Honors an explicit -p if it exists."""
    if port_arg:
        return port_arg if os.path.exists(port_arg) else None
    return find_port()


def open_serial(port):
    """Open the display port with DTR/RTS de-asserted (so we don't reset the
    ESP32-C3 into download mode) and a write timeout. Raises on failure."""
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = BAUD_RATE
    ser.timeout = 1
    ser.write_timeout = 2
    ser.dtr = False
    ser.rts = False
    ser.open()
    time.sleep(0.1)             # let the CDC link settle after open
    ser.reset_input_buffer()
    return ser


def main():
    ap = argparse.ArgumentParser(description="Push server/GPU status to the OLED.")
    ap.add_argument("-p", "--port", default=None,
                    help="serial port (default: auto-detect via /dev/serial/by-id "
                         "then /dev/ttyACM*)")
    ap.add_argument("-i", "--interval", type=float, default=2.0,
                    help="refresh interval in seconds (default: 2.0)")
    ap.add_argument("--once", action="store_true",
                    help="send a single update and exit")
    ap.add_argument("--debug", action="store_true",
                    help="print raw nvidia-smi output each refresh")
    ap.add_argument("--probe", action="store_true",
                    help="diagnose GPU detection and exit (no serial port needed)")
    args = ap.parse_args()

    if args.probe:
        gpus = query_gpus(debug=True)
        print(f"detected {len(gpus)} GPU(s):")
        for g in gpus:
            print(f"  {g}")
        sys.exit(0 if gpus else 2)

    print("Running - Ctrl+C to stop")

    # Prime the CPU counter so the first frame shows a real %.
    prev_cpu = read_cpu_times()
    time.sleep(0.15)
    gpu_pos = 0
    ser = None
    waiting_announced = False
    try:
        while True:
            # (Re)connect: wait for the device to appear rather than exiting, so
            # the service stays up whether the display is plugged in or not.
            if ser is None:
                port = resolve_port(args.port)
                reason = "no serial port found"
                if port is not None:
                    try:
                        ser = open_serial(port)
                    except serial.SerialException as e:
                        reason = f"cannot open {port}: {e}"
                    else:
                        print(f"Connected to {port} @ {BAUD_RATE}")
                        waiting_announced = False
                        prev_cpu = read_cpu_times()   # re-prime after connect
                        time.sleep(0.15)
                if ser is None:
                    if args.once:
                        print(reason)
                        sys.exit(1)
                    if not waiting_announced:
                        print(f"Waiting for display device ({reason})...")
                        waiting_announced = True
                    time.sleep(args.interval)
                    continue

            cpu_pct, prev_cpu = cpu_percent(prev_cpu)
            gpus = query_gpus(debug=args.debug)

            if gpus:
                gpu_pos %= len(gpus)
            lines = build_lines(cpu_pct, gpus, gpu_pos)
            try:
                send(ser, lines)
            except serial.SerialTimeoutException:
                print("  !! write timed out (device not draining?) - skipping")
            except serial.SerialException as e:
                # Device unplugged / went away: drop it and wait for it to return.
                print(f"  !! serial error ({e}) - reconnecting")
                try:
                    ser.close()
                except Exception:
                    pass
                ser = None
                continue
            else:
                print("  -> " + " | ".join(l for l in lines if l))

            if args.once:
                break
            if gpus:
                gpu_pos = (gpu_pos + 1) % len(gpus)   # advance rotation
            time.sleep(args.interval)
    except KeyboardInterrupt:
        print("\nStopped.")
    finally:
        if ser is not None:
            ser.close()


if __name__ == "__main__":
    main()
