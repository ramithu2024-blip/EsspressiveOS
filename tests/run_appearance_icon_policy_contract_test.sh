#!/usr/bin/env bash
set -Eeuo pipefail

project_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
binary="$(mktemp "${TMPDIR:-/tmp/opencode}/esp-icon-policy-test.XXXXXX")"
trap 'rm -f "$binary"' EXIT

cc -std=c11 -Wall -Wextra -Werror -I"$project_dir/src" \
  "$project_dir/tests/appearance_icon_policy_test.c" -o "$binary"
"$binary"
