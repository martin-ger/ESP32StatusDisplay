# ESP32StatusDisplay

ESP-IDF firmware for an ESP32-C3 USB status display. Receives JSON over USB CDC serial and renders 5 lines of text on a 72×40 SSD1306 OLED via I²C.

## Toolchain

Requires ESP-IDF (v5.x). Source from `../esp-idf/export.sh` before use. Build system: CMake, not PlatformIO.

## Commands

```bash
../esp-idf/export.sh
idf.py build
idf.py -p PORT flash         # PORT = USB CDC (ROM bootloader, e.g. /dev/ttyACM0)
idf.py monitor               # connects to UART console, NOT USB
```

Flashing uses the USB CDC port (ESP32-C3 ROM bootloader). `idf.py monitor` uses the UART console — they do **not** conflict with the USB serial JSON client.

## Serial protocol

Python script (`test_serial.py`) sends newline-terminated JSON to the USB CDC port (`/dev/ttyACM0`):

```json
{"lines": ["Line 1", "Line 2", "Line 3", "Line 4", "Line 5"]}
```

The ESP parses the JSON, renders lines to the OLED, and echoes nothing back.

Run test:
```bash
python3 test_serial.py                    # uses /dev/ttyACM0
python3 test_serial.py /dev/ttyACM1        # override port
```

### Live server status client

`gpu_status.py` pushes live Linux + NVIDIA GPU status (hostname, CPU%/load,
RAM, per-GPU util/temp/VRAM) to the OLED. CPU/RAM come from `/proc`; GPUs from
`nvidia-smi`. Multi-GPU hosts rotate one GPU per refresh (line 0 shows `pos/N`).

```bash
python3 gpu_status.py -p /dev/ttyACM0          # 2s refresh loop
python3 gpu_status.py -p /dev/ttyACM0 -i 1.0   # faster refresh
python3 gpu_status.py -p /dev/ttyACM0 --once   # single update
python3 gpu_status.py --probe                  # diagnose GPU detection (no OLED)
```

GPU parsing tolerates integrated/unified-memory parts (DGX Spark GB10, Jetson)
where `nvidia-smi` reports `[N/A]` for some fields: the GPU is still recognized
(anchored on its index), VRAM-less parts show the GPU name on line 4, and other
missing metrics render as `--`. Use `--probe` (or `--debug`) to see the raw
`nvidia-smi` output if a GPU isn't found.

`-p` is optional: with no port it auto-detects via `/dev/serial/by-id` (stable
Espressif USB-Serial-JTAG symlink) then `/dev/ttyACM*`.

**Run on boot:** `systemd/gpu-status.service` is a ready-to-edit unit (set
`User=` and the `ExecStart=` path). Install with:
```bash
sudo cp systemd/gpu-status.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now gpu-status.service
journalctl -u gpu-status -f          # watch frames
```
The service user must be in the `dialout` group (`sudo usermod -aG dialout <user>`).

**Host-side gotcha:** pyserial asserts DTR/RTS on open, which on the ESP32-C3
maps to EN/GPIO9 and resets the chip into download mode (USB stalls, writes
hang). Clients must de-assert `dtr`/`rts` **before** `open()` and set a
`write_timeout`. Both `gpu_status.py` and `test_serial.py` do this.

## Architecture

- `main/` — entrypoint `app_main()` in `hello_world_main.c`. Initializes OLED, sets test content, then idles.
- `components/oled_display/` — SSD1306 I²C driver + JSON serial reader task. FreeRTOS mutex protects line buffers and render calls.
- `MINIMAL_BUILD` is ON in root `CMakeLists.txt`.
- Target: `esp32c3` only. Console (logs) is UART0 **only** — the secondary USB-Serial-JTAG console is disabled (see Config gotcha). USB CDC carries JSON input only, read by `usb_serial_jtag_read_bytes()` in the JSON task.
- `cjson` dependency managed via IDF Component Manager (`main/idf_component.yml`).

## OLED details

- 72×40 SSD1306, I²C addr `0x3C`, SDA=GPIO 5, SCL=GPIO 6.
- 5 line buffers (`OLED_LINE_COUNT`), 12 chars max per line. `oled_display_set_line()` re-renders immediately. (S3 build: 4 lines, 2x font.)
- `oled_display.c` — line buffers (`lineBuf[OLED_LINE_COUNT][OLED_MAX_COLS+1]`) and mutex (`oled_mutex`).
- No NVS flash usage. Display always enabled on boot.

## Config

- `sdkconfig.defaults.esp32c3` — UART0 console (primary), secondary console disabled, 160 MHz CPU.
- The USB CDC port (`/dev/ttyACM*`) must carry **only** JSON input, never log output. This requires `CONFIG_ESP_CONSOLE_SECONDARY_NONE=y` (USB-Serial-JTAG secondary console off). If logs appear on USB, they corrupt the JSON stream **and** the console contends with `json_serial_task`'s reads, so input is dropped.

### Gotcha: secondary console must be set in `sdkconfig` directly

ESP-IDF kconfgen **silently ignores** a non-default `choice` member set via
`sdkconfig.defaults.esp32c3`, so the secondary console reverts to its default
(`ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG`) even though the defaults file says
otherwise. The value only sticks when written directly into the persistent
`sdkconfig` (which takes precedence over defaults), then `idf.py build` — do
**not** delete `sdkconfig` or it reverts. After a fresh checkout or any
`sdkconfig` deletion, re-apply:

```
CONFIG_ESP_CONSOLE_SECONDARY_NONE=y
# CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG is not set
# CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED is not set
```

Verify with `grep CONSOLE_SECONDARY sdkconfig` (expect `..._NONE=y`).
