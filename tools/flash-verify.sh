#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="${ESP_PROJECT_DIR:-$(cd -- "$SCRIPT_DIR/.." && pwd)}"
JOBS="${PIO_JOBS:-8}"

usage() {
  printf 'Usage: %s <platformio-environment> <serial-device> --confirm|--dry-run\n' "$0" >&2
}

if (( $# != 3 )); then
  usage
  exit 2
fi
ENV_NAME="$1"
PORT="$2"
MODE="$3"
if [[ "$MODE" != "--confirm" && "$MODE" != "--dry-run" ]]; then
  usage
  exit 2
fi
if [[ ! -f "$PROJECT_DIR/platformio.ini" ]]; then
  printf 'No platformio.ini in project directory: %s\n' "$PROJECT_DIR" >&2
  exit 2
fi

printf 'Project: %s\nEnvironment: %s\nSerial device: %s\n' \
  "$PROJECT_DIR" "$ENV_NAME" "$PORT"
printf 'Flash command: pio run -d %q -e %q -t upload --upload-port %q -j %q\n' \
  "$PROJECT_DIR" "$ENV_NAME" "$PORT" "$JOBS"
if [[ "$MODE" == "--dry-run" ]]; then
  printf 'Dry run only; no device was accessed.\n'
  exit 0
fi

if [[ "${ESP_SERIAL_LEASE_HELD:-}" != "1" ]]; then
  exec "$SCRIPT_DIR/serial-lease.sh" "$PORT" \
    env ESP_SERIAL_LEASE_HELD=1 "$SCRIPT_DIR/flash-verify.sh" \
    "$ENV_NAME" "$PORT" --confirm
fi

if [[ ! -c "$PORT" ]]; then
  printf 'Serial device is missing or is not a character device: %s\n' "$PORT" >&2
  exit 2
fi
if ! command -v fuser >/dev/null 2>&1; then
  printf 'fuser is required for a non-disruptive serial-port ownership check.\n' >&2
  exit 2
fi
holders="$(fuser "$PORT" 2>/dev/null || true)"
if [[ -n "$holders" ]]; then
  printf 'Serial device is busy (PIDs: %s); close its owner and retry.\n' \
    "$holders" >&2
  exit 1
fi

LOG_DIR="${ESP_CHECK_LOG_DIR:-/tmp/opencode/esp-os-flash-$(date +%Y%m%d-%H%M%S)}"
mkdir -p "$LOG_DIR"
pio run -d "$PROJECT_DIR" -e "$ENV_NAME" -t upload \
  --upload-port "$PORT" -j "$JOBS" >"$LOG_DIR/upload.log" 2>&1 || {
    tail -60 "$LOG_DIR/upload.log" >&2
    printf 'Upload failed; full log: %s/upload.log\n' "$LOG_DIR" >&2
    exit 1
  }
tail -12 "$LOG_DIR/upload.log"

python3 - "$PORT" <<'PY'
import json
import os
import select
import sys
import termios
import time
import tty

port = sys.argv[1]
fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
old = termios.tcgetattr(fd)
try:
    tty.setraw(fd)
    attrs = termios.tcgetattr(fd)
    attrs[4] = termios.B115200
    attrs[5] = termios.B115200
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    time.sleep(0.5)
    os.write(fd, b"device\n")
    buffer = b""
    deadline = time.monotonic() + 20
    while time.monotonic() < deadline:
        ready, _, _ = select.select([fd], [], [], 0.2)
        if not ready:
            continue
        try:
            buffer += os.read(fd, 8192)
        except BlockingIOError:
            continue
        while b"\n" in buffer:
            line, buffer = buffer.split(b"\n", 1)
            try:
                device = json.loads(line.decode("utf-8", "replace").strip())
            except (ValueError, UnicodeDecodeError):
                continue
            if "device_id" in device and "firmware_version" in device:
                print(
                    "Device boot verified: "
                    f"{device.get('chip_model', 'unknown chip')} "
                    f"firmware {device['firmware_version']} "
                    f"({device['hardware_profile']})"
                )
                break
        else:
            continue
        break
    else:
        raise SystemExit("Flash completed, but no device metadata response arrived in 20s.")
finally:
    termios.tcsetattr(fd, termios.TCSANOW, old)
    os.close(fd)
PY

printf 'Boot metadata verification passed. Visual panel rendering still requires physical observation.\n'
printf 'Upload log: %s/upload.log\n' "$LOG_DIR"
