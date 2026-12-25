#!/usr/bin/env bash
set -Eeuo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="${ESP_PROJECT_DIR:-$(cd -- "$SCRIPT_DIR/.." && pwd)}"
JOBS="${PIO_JOBS:-8}"
DEFAULT_ENVS="esp32-c3-os esp32-c3-os-dev"
read -r -a ENVS <<< "${PIO_ENVS:-$DEFAULT_ENVS}"

if [[ ! -f "$PROJECT_DIR/platformio.ini" ]]; then
  printf 'No platformio.ini in project directory: %s\n' "$PROJECT_DIR" >&2
  exit 2
fi
if (( JOBS < ${#ENVS[@]} )); then
  printf 'PIO_JOBS (%s) must be at least the number of environments (%s)\n' \
    "$JOBS" "${#ENVS[@]}" >&2
  exit 2
fi

LOG_DIR="${ESP_CHECK_LOG_DIR:-/tmp/opencode/esp-os-check-$(date +%Y%m%d-%H%M%S)}"
mkdir -p "$LOG_DIR"
export CCACHE_DIR="${CCACHE_DIR:-$HOME/.cache/ccache}"
export CCACHE_COMPILERCHECK="${CCACHE_COMPILERCHECK:-content}"
mkdir -p "$CCACHE_DIR"

printf 'Project: %s\nEnvironments: %s\nTotal PIO jobs: %s\nLogs: %s\n' \
  "$PROJECT_DIR" "${ENVS[*]}" "$JOBS" "$LOG_DIR"

run_host_tests() {
  local found=0 test
  shopt -s nullglob
  for test in "$PROJECT_DIR"/tests/run_*contract_test.sh; do
    found=1
    printf 'HOST %s\n' "$(basename "$test")"
    "$test"
  done
  shopt -u nullglob

  if [[ -f "$PROJECT_DIR/test/timezone_host_test.c" &&
        -f "$PROJECT_DIR/src/os_timezone.c" ]]; then
    found=1
    local binary="$LOG_DIR/timezone-host-test"
    cc -std=gnu11 -O2 -Wall -Wextra -Werror -I"$PROJECT_DIR/src" \
      "$PROJECT_DIR/src/os_timezone.c" \
      "$PROJECT_DIR/test/timezone_host_test.c" -o "$binary"
    "$binary"
  fi
  if (( found == 0 )); then
    printf 'No recognized host-test entry points found; firmware builds still run.\n'
  fi
}

run_host_tests >"$LOG_DIR/host-tests.log" 2>&1 &
host_pid=$!
per_build_jobs=$(( JOBS / ${#ENVS[@]} ))
remainder=$(( JOBS % ${#ENVS[@]} ))
pids=()
names=()

for index in "${!ENVS[@]}"; do
  env_name="${ENVS[$index]}"
  env_jobs="$per_build_jobs"
  if (( index < remainder )); then env_jobs=$((env_jobs + 1)); fi
  names+=("$env_name")
  pio run -d "$PROJECT_DIR" -e "$env_name" -j "$env_jobs" \
    >"$LOG_DIR/$env_name.log" 2>&1 &
  pids+=("$!")
done

failed=0
for index in "${!pids[@]}"; do
  if wait "${pids[$index]}"; then
    printf 'BUILD %s PASS\n' "${names[$index]}"
  else
    printf 'BUILD %s FAIL (see %s/%s.log)\n' \
      "${names[$index]}" "$LOG_DIR" "${names[$index]}" >&2
    failed=1
  fi
done
if wait "$host_pid"; then
  cat "$LOG_DIR/host-tests.log"
else
  printf 'HOST TESTS FAIL (see %s/host-tests.log)\n' "$LOG_DIR" >&2
  failed=1
fi

if command -v ccache >/dev/null 2>&1; then
  ccache -s | tee "$LOG_DIR/ccache-stats.txt"
fi

printf 'Full logs: %s\n' "$LOG_DIR"
exit "$failed"
