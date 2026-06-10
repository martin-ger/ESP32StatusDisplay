#!/usr/bin/env python3
"""
Test script for ESP32StatusDisplay – sends JSON commands over USB CDC serial.
Requires: pip install pyserial
"""

import json
import sys
import time
import serial

# ── Configuration ────────────────────────────────────────────────────────────
SERIAL_PORT = "/dev/ttyACM0"   # adjust to your device
BAUD_RATE   = 115200           # USB Serial JTAG default

def send_json(ser: serial.Serial, payload: dict) -> None:
    """Send a JSON dict to the ESP32 and flush."""
    wire = json.dumps(payload) + "\n"
    ser.write(wire.encode())
    ser.flush()
    print(f"  -> {wire.strip()}")


def main():
    if len(sys.argv) > 1:
        SERIAL_PORT = sys.argv[1]

    try:
        # Keep DTR/RTS de-asserted before opening: on the ESP32-C3 those lines
        # map to EN/GPIO9, so asserting them on open (pyserial's default) resets
        # the chip into download mode and stalls USB. write_timeout stops a
        # stalled device from hanging the script on a blocking write.
        ser = serial.Serial()
        ser.port = SERIAL_PORT
        ser.baudrate = BAUD_RATE
        ser.timeout = 1
        ser.write_timeout = 2
        ser.dtr = False
        ser.rts = False
        ser.open()
    except serial.SerialException as e:
        print(f"Cannot open {SERIAL_PORT}: {e}")
        sys.exit(1)

    print(f"Opened {SERIAL_PORT} @ {BAUD_RATE}")

    # Warm-up: flush stale data
    time.sleep(0.1)
    ser.reset_input_buffer()

    # ── Test 1: Five lines ────────────────────────────────────────────────────
    send_json(ser, {"lines": ["Hello", "World", "ESP32-C3", "Status", "Line 5"]})
    time.sleep(1)

    # ── Test 2: Change some lines ────────────────────────────────────────────
    send_json(ser, {"lines": ["Line 1", "Line Two", "Line 3", "Four", "Done"]})
    time.sleep(1)

    # ── Test 3: Partial update (only 2 lines) ────────────────────────────────
    send_json(ser, {"lines": ["Partial", "Update"]})
    time.sleep(1)

    # ── Test 4: Clear all ────────────────────────────────────────────────────
    send_json(ser, {"lines": ["", "", "", "", ""]})
    time.sleep(1)

    print("All tests sent.")
    ser.close()


if __name__ == "__main__":
    main()
