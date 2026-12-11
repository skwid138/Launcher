#!/usr/bin/env bash
# Usage: run.sh [LAUNCHER_TREE] [ARDUINOJSON_SRC]
# Compiles LAUNCHER_TREE/src/lifecycle/*.cpp, unmodified, with AddressSanitizer and UBSan against
# the fakes here and runs the tests. LAUNCHER_TREE defaults to this repository; ARDUINOJSON_SRC
# defaults to its lib/ArduinoJson submodule (git submodule update --init lib/ArduinoJson).
# Exit status: 0 all tests pass, 1 a test fails, 2 the build fails or inputs are missing.
set -uo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
tree="${1:-$here/../../..}"
aj="${2:-$tree/lib/ArduinoJson/src}"
if [ ! -f "$aj/ArduinoJson.h" ]; then
  echo "run.sh: ArduinoJson sources not found at $aj" >&2
  exit 2
fi
if [ ! -d "$tree/src/lifecycle" ]; then
  echo "run.sh: no src/lifecycle in $tree" >&2
  exit 2
fi
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
c++ -std=c++17 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra \
  -DLAUNCHER_LIFECYCLE=1 -DARDUINOJSON_ENABLE_PROGMEM=0 \
  -I"$tree/src/lifecycle" -I"$here" -I"$aj" \
  "$tree"/src/lifecycle/lc_layout.cpp "$tree"/src/lifecycle/lc_record.cpp "$tree"/src/lifecycle/lc_store.cpp \
  "$tree"/src/lifecycle/lc_engine.cpp "$tree"/src/lifecycle/lc_guard.cpp "$tree"/src/lifecycle/lc_choices.cpp \
  "$here/test_lifecycle.cpp" -o "$work/test_lifecycle" || exit 2
"$work/test_lifecycle"
