#!/usr/bin/env bash
set -Eeuo pipefail
SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
TMP="$(mktemp -d /tmp/opencode/serial-lease-test.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT
PORT="/dev/null"
LOCK_DIR="$TMP/locks"

ESP_SERIAL_LOCK_DIR="$LOCK_DIR" ESP_SERIAL_LEASE_TEST=1 "$SCRIPT_DIR/serial-lease.sh" "$PORT" \
  bash -c 'sleep 3' &
OWNER=$!
for _ in {1..100}; do
  compgen -G "$LOCK_DIR/*.lock" >/dev/null && break
  sleep 0.02
done

set +e
ESP_SERIAL_LOCK_DIR="$LOCK_DIR" ESP_SERIAL_LEASE_TEST=1 "$SCRIPT_DIR/serial-lease.sh" "$PORT" true \
  >"$TMP/contender.log" 2>&1
CONTENDER_RC=$?
set -e
if (( CONTENDER_RC == 0 )); then
  echo "second lease unexpectedly acquired" >&2
  exit 1
fi

wait "$OWNER"
ESP_SERIAL_LOCK_DIR="$LOCK_DIR" ESP_SERIAL_LEASE_TEST=1 "$SCRIPT_DIR/serial-lease.sh" "$PORT" true
echo "serial lease contention and automatic release passed"
