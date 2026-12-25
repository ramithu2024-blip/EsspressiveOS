#!/usr/bin/env bash
set -Eeuo pipefail

if (( $# < 2 )); then
  printf 'Usage: %s <serial-device> <command> [args...]\n' "$0" >&2
  exit 2
fi

PORT="$1"
shift
if [[ "${ESP_SERIAL_LEASE_TEST:-}" == "1" ]]; then
  [[ -e "$PORT" ]] || { printf 'Test lock target missing: %s\n' "$PORT" >&2; exit 2; }
elif [[ ! -c "$PORT" ]]; then
  printf 'Serial device is missing or is not a character device: %s\n' "$PORT" >&2
  exit 2
fi

LOCK_DIR="${ESP_SERIAL_LOCK_DIR:-/tmp/opencode/essos-serial-locks}"
mkdir -p "$LOCK_DIR"
PORT_KEY="$(printf '%s' "$PORT" | sha256sum | cut -d' ' -f1)"
exec {lock_fd}>"$LOCK_DIR/$PORT_KEY.lock"
if ! flock -n "$lock_fd"; then
  printf 'Serial device is leased by another active hardware workflow: %s\n' "$PORT" >&2
  exit 1
fi
printf '%s\n' "$$" >&"$lock_fd"

if [[ "${ESP_SERIAL_LEASE_TEST:-}" != "1" ]] && command -v fuser >/dev/null 2>&1; then
  holders="$(fuser "$PORT" 2>/dev/null || true)"
  if [[ -n "$holders" ]]; then
    printf 'Serial device is busy (PIDs: %s); close its owner and retry.\n' "$holders" >&2
    exit 1
  fi
fi

exec "$@"
