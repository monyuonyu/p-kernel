#!/bin/bash
# ===========================================================================
# run_recovery_numbers.sh - ROADMAP 1-10, first slice: the recovery of a person's
# records in numbers (recovery_numbers.py; the scenes and the lines V1..V4 are fixed in
# docs/architecture/30-module/research/ark-keys-recovery.md section 2, before measuring).
# Five nodes on one machine ([live]), the plain build of boot/linux_x86_64.
# Usage: tests/host/run_recovery_numbers.sh [alone]
#   alone: the negative, five nodes whose relay is not there: V1 V2 V3 V4 red
# Output: the numbers, one PASS / FAIL line for each line, and
#   [recovery] AS RECORDED (0): red on exactly RECOVERY_EXPECT_RED (default: none)
#   [recovery] CHANGED (1): red on something else, better or worse: look, then record it
# ~4 min.
# ===========================================================================
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BIN="${RECOVERY_BIN:-$ROOT/boot/linux_x86_64/p-kernel}"
[ -x "$BIN" ] || { echo "[recovery] FAIL: no binary $BIN"; exit 1; }
[ -x "$ROOT/relay/relay" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
WANT="${RECOVERY_EXPECT_RED:-}"
A=""
if [ "${1:-}" = alone ]; then A="--alone"; WANT="V1 V2 V3 V4"; fi
o=$(mktemp); trap 'rm -f "$o"' EXIT
python3 "$HERE/recovery_numbers.py" "$BIN" "$ROOT/relay/relay" $A | tee "$o"
got=$(sed -n 's/^\[recovery\] RESULT //p' "$o")
[ -n "$got" ] || { echo "[recovery] CHANGED: no result"; exit 1; }
if [ "$got" = "${WANT:-none red}" ]; then echo "[recovery] AS RECORDED"; exit 0; fi
echo "[recovery] CHANGED: red on '$got', recorded '${WANT:-none red}'"; exit 1
