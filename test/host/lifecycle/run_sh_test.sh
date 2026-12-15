#!/usr/bin/env bash
# Usage: run_sh_test.sh [BASH...]
# Checks run.sh's exit status when one or more of its steps fail, without a compiler. A stand-in
# `c++`, first on PATH, "builds" each test binary as a two-line script that ends the way the case
# says: passes, fails, ends by the deadline's SIGALRM, ends by another signal (SIGUSR1, which leaves
# no crash report), or fails the build. Every case runs under each BASH given (default: the bash on
# PATH, and /bin/bash too when it is a different one, such as macOS's bash 3.2).
# Exit status: 0 every case gives the expected status, 1 one doesn't, 2 a BASH given can't be run.
set -uo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
scratch="$(mktemp -d)"
trap 'rm -rf "$scratch"' EXIT

shells=("$@")
if [ "${#shells[@]}" -eq 0 ]; then
  shells=("$(command -v bash)")
  if [ -x /bin/bash ] && [ "$(command -v bash)" != /bin/bash ]; then
    shells+=(/bin/bash)
  fi
fi
for sh in "${shells[@]}"; do
  if ! "$sh" -c 'exit 0' 2>/dev/null; then
    echo "run_sh_test.sh: can't run $sh" >&2
    exit 2
  fi
done

# A tree and ArduinoJson folder that pass run.sh's input checks; nothing in them is compiled.
mkdir -p "$scratch/tree/src/lifecycle" "$scratch/aj" "$scratch/bin"
: >"$scratch/tree/src/backup_manager.cpp"
: >"$scratch/tree/src/backup_manager.h"
: >"$scratch/aj/ArduinoJson.h"
cat >"$scratch/bin/c++" <<'EOF'
#!/bin/sh
out=""
while [ $# -gt 0 ]; do
  if [ "$1" = "-o" ]; then
    out="$2"
    shift
  fi
  shift
done
case "$(basename "$out")" in
  test_lifecycle) how="${RUNSH_TEST_LIFECYCLE:-pass}" ;;
  test_legacy) how="${RUNSH_TEST_LEGACY:-pass}" ;;
  *) exit 99 ;;
esac
case "$how" in
  nobuild) exit 1 ;;
  pass) end='exit 0' ;;
  fail) end='exit 1' ;;
  deadline) end='kill -ALRM $$' ;;
  signal) end='kill -USR1 $$' ;;
  *) exit 99 ;;
esac
printf '#!/bin/sh\n%s\n' "$end" >"$out" && chmod +x "$out"
EOF
chmod +x "$scratch/bin/c++"

# lifecycle binary, legacy binary, expected run.sh status: 124 the deadline (SIGALRM), sig the
# signal (128 + SIGUSR1's number, which differs between systems), 2 a build failed.
cases='pass pass 0
fail pass 1
pass fail 1
pass deadline 124
pass signal sig
pass nobuild 2
nobuild pass 2
fail fail 1
fail deadline 1
fail signal 1
fail nobuild 1
deadline pass 124
deadline fail 124
deadline signal 124
deadline nobuild 124
signal pass sig
signal fail sig
signal deadline sig
signal nobuild sig'

sig=$((128 + $(kill -l USR1)))
failed=0
total=0
for sh in "${shells[@]}"; do
  while read -r lifecycle legacy want; do
    total=$((total + 1))
    if [ "$want" = sig ]; then
      want=$sig
    fi
    RUNSH_TEST_LIFECYCLE="$lifecycle" RUNSH_TEST_LEGACY="$legacy" PATH="$scratch/bin:$PATH" \
      "$sh" "$here/run.sh" "$scratch/tree" "$scratch/aj" >"$scratch/out" 2>&1
    got=$?
    if [ "$got" -ne "$want" ]; then
      failed=$((failed + 1))
      echo "FAIL $sh: lifecycle $lifecycle, legacy $legacy: status $got, expected $want"
      sed 's/^/    /' "$scratch/out"
    else
      echo "PASS $sh: lifecycle $lifecycle, legacy $legacy: status $got"
    fi
  done <<EOF
$cases
EOF
done
echo "$failed of $total cases failed"
[ "$failed" -eq 0 ]
