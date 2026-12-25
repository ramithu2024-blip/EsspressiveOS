#!/usr/bin/env bash
set -Eeuo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
cc -std=c11 -Wall -Wextra -Werror -pedantic \
  -I"$root/src/setup" "$root/src/setup/setup_state.c" \
  "$root/tests/setup_state_test.c" -o "$tmp/setup_state_test"
"$tmp/setup_state_test"
echo "setup state contract tests passed"
