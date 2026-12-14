#!/usr/bin/env bash
# Builds and runs the host tests for src/ble_bonds.cpp (see README.md).
# Usage: test/host/ble_bonds/run.sh [TREE]
set -uo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
tree="${1:-$here/../../..}"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cp -R "$here/fakes/." "$work/"
cp "$tree/src/ble_bonds.cpp" "$tree/src/ble_bonds.h" "$tree/src/nvs_helpers.h" "$work/"
c++ -std=c++17 -O1 -g -fsanitize=address,undefined -I"$work" \
  "$work/ble_bonds.cpp" "$work/fake_nvs.cpp" "$here/test_ble_bonds.cpp" -o "$work/test_ble_bonds" || exit 2
"$work/test_ble_bonds"
