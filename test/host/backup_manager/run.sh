#!/usr/bin/env bash
# Usage: run.sh [LAUNCHER_TREE] [ARDUINOJSON_SRC]
# Compiles LAUNCHER_TREE/src/backup_manager.cpp, unmodified, against fakes/ and runs the tests.
# LAUNCHER_TREE defaults to this repository; ARDUINOJSON_SRC defaults to its lib/ArduinoJson
# submodule (git submodule update --init lib/ArduinoJson).
set -uo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
tree="${1:-$here/../../..}"
aj="${2:-$tree/lib/ArduinoJson/src}"
if [ ! -f "$aj/ArduinoJson.h" ]; then
  echo "run.sh: ArduinoJson sources not found at $aj" >&2
  exit 2
fi
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cp -R "$here/fakes/." "$work/"
cp "$tree/src/backup_manager.cpp" "$tree/src/backup_manager.h" "$work/"
c++ -std=c++17 -O1 -g -fsanitize=address,undefined -DARDUINO=1 -DARDUINOJSON_ENABLE_PROGMEM=0 \
  -I"$work" -I"$aj" -I"$tree/src" "$work/backup_manager.cpp" "$here/test_backup.cpp" -o "$work/test_backup" || exit 2
"$work/test_backup"
