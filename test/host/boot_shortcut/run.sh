#!/usr/bin/env bash
# Usage: run.sh [LAUNCHER_TREE]
# Compiles the tests against LAUNCHER_TREE/src/boot_shortcut.h (default: this repository) and
# runs them. Exit status: 0 all pass, 1 a test failed, 2 the build failed.
set -uo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
tree="${1:-$here/../../..}"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
c++ -std=c++17 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all \
  -I"$tree/src" "$here/test_boot_shortcut.cpp" -o "$work/test_boot_shortcut" || exit 2
"$work/test_boot_shortcut"
