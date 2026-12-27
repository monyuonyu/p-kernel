#!/bin/bash
# ===========================================================================
# run_recovery_numbers.sh - ROADMAP 1-10, first slice: the recovery of a person's
# records in numbers (recovery_numbers.py; the scenes and the lines V1..V4 are fixed in
# docs/architecture/30-module/research/ark-keys-recovery.md section 2, before measuring).
# Five nodes on one machine ([live]), the plain build of boot/linux_x86_64.
# Usage: tests/host/run_recovery_numbers.sh [alone | fill]
#   alone: the negative, five nodes whose relay is not there: V1 V2 V3 V4 red
#   fill: only whether a new, empty node gets every older block, in the scenes l1 (it sees
#         nobody at first) and r1 (a dead node's number): recovery_numbers.py. Not in CI yet
#         (once a block was on the owner alone before the kill):
#         [recovery-fill] ALL PASS (0) / RED (1); RECOVERY_FILL_EXPECT_RED="l1": NC RED
#         as expected (0) / NC FAIL (1). ~1 min, the negative ~4 min.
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
if [ "${1:-}" = fill ]; then
    o=$(mktemp); trap 'rm -f "$o"' EXIT
    python3 "$HERE/recovery_numbers.py" "$BIN" "$ROOT/relay/relay" --fill 1 | tee "$o"
    [ "$(grep -cE '^\[recovery\] (l1|r1)\.0 before=' "$o")" = 2 ] || { echo "[recovery-fill] FAIL: not both scenes came"; exit 1; }
    # before the kill all five must have held everything, or the scene says nothing
    if grep -E '^\[recovery\] (l1|r1)\.0 ' "$o" | grep -qv ' before=5 '; then echo "[recovery-fill] FAIL: the fleet was not whole before the kill"; exit 1; fi
    reds=$(sed -nE 's/^\[recovery\] (l1|r1)\.0 .* back=never;.*/\1/p' "$o" | sort | tr '\n' ' ' | sed 's/ $//')
    if [ -n "${RECOVERY_FILL_EXPECT_RED:-}" ]; then
        if [ "$reds" = "$RECOVERY_FILL_EXPECT_RED" ]; then echo "[recovery-fill] NC RED as expected ($reds)"; exit 0; fi
        echo "[recovery-fill] NC FAIL: red on '$reds', want '$RECOVERY_FILL_EXPECT_RED'"; exit 1
    fi
    if [ -z "$reds" ]; then echo "[recovery-fill] ALL PASS"; exit 0; fi
    echo "[recovery-fill] RED ($reds)"; exit 1
fi
A=""
if [ "${1:-}" = alone ]; then A="--alone"; WANT="V1 V2 V3 V4"; fi
o=$(mktemp); trap 'rm -f "$o"' EXIT
python3 "$HERE/recovery_numbers.py" "$BIN" "$ROOT/relay/relay" $A | tee "$o"
got=$(sed -n 's/^\[recovery\] RESULT //p' "$o")
[ -n "$got" ] || { echo "[recovery] CHANGED: no result"; exit 1; }
if [ "$got" = "${WANT:-none red}" ]; then echo "[recovery] AS RECORDED"; exit 0; fi
echo "[recovery] CHANGED: red on '$got', recorded '${WANT:-none red}'"; exit 1
