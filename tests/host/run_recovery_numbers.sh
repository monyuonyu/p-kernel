#!/bin/bash
# ===========================================================================
# run_recovery_numbers.sh - ROADMAP 1-10, first slice: the recovery of a person's
# records in numbers (recovery_numbers.py; the scenes and the lines V1..V4 are fixed in
# docs/architecture/30-module/research/ark-keys-recovery.md section 2, before measuring).
# Five nodes on one machine ([live]), the plain build of boot/linux_x86_64.
# Usage: tests/host/run_recovery_numbers.sh [alone | fill | gone | liar | thief]
#   alone: the negative, five nodes whose relay is not there: V1 V2 V3 V4 red
#   fill: only whether a new, empty node gets every older block, in the scenes l1 (it sees
#         nobody at first) and r1 (a dead node's number): recovery_numbers.py. Not in CI yet
#         (once a block was on the owner alone before the kill):
#         [recovery-fill] ALL PASS (0) / RED (1); RECOVERY_FILL_EXPECT_RED="l1": NC RED
#         as expected (0) / NC FAIL (1). ~1 min, the negative ~4 min.
#   gone: 25 records (more blocks than the 64-slot table), an empty node joins, then all five
#         old nodes die: a new device with the key alone reads 25 of 25 (F2). Prints
#         [recovery-gone] ALL PASS (0) / RED (1); RECOVERY_GONE_EXPECT_RED=1: NC RED as
#         expected (0) / NC FAIL (1). ~2 min, the negative ~4 min.
#   liar: `gone` with one lying node among the five (pfs_liar.py in a scratch copy): in the
#         others' names it tells the empty node "my list is empty" (audit-339), and its control,
#         the same kernel saying nothing, side by side. [recovery-liar] ALL PASS (0) / RED (1);
#         RECOVERY_LIAR_EXPECT_RED=1: only the lied-to one red = NC RED as expected (0) /
#         NC FAIL (1). ~3 min and a build.
#   thief: `liar` with another lie (LIAR_LIST=3, audit-344): it takes every place for questions
#         and sends the empty node's next SYNC number first. 6 records: the empty node is left
#         with the 64-slot tables. Lines as in `liar`; the negative is -DPFSR_NC_LIST_USES_NUMBER.
#   RECOVERY_RECORDS=<n>: records written in every scene (6; gone, liar: 25)
#   RECOVERY_JOIN_BIN=<p-kernel>: another build for the nodes that join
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
if [ "${1:-}" = liar ] || [ "${1:-}" = thief ]; then
    lies=1; [ "$1" = thief ] && { lies=3; export RECOVERY_RECORDS="${RECOVERY_RECORDS:-6}"; }
    o=$(mktemp -d); trap 'rm -rf "$o"' EXIT
    mkdir "$o/x"
    tar -C "$ROOT" --exclude=./.git --exclude=./docs --exclude=./android --exclude=./samples -cf - . | tar -C "$o/x" -xf -
    python3 "$HERE/pfs_liar.py" "$o/x" || { echo "[recovery-liar] FAIL: pfs_liar.py does not fit the code"; exit 1; }
    make -C "$o/x/boot/linux_x86_64" -j4 > "$o/mk.log" 2>&1 \
        || { echo "[recovery-liar] FAIL: the liar does not build"; grep -aE 'error|undefined' "$o/mk.log" | head; exit 1; }
    export RECOVERY_LIAR_BIN="$o/x/boot/linux_x86_64/p-kernel"
    P=${RECOVERY_PORT:-7805}
    one() { local t=$1; shift; env -u RECOVERY_GONE_EXPECT_RED "$@" ${RECOVERY_KEEP:+RECOVERY_KEEP="$RECOVERY_KEEP-$t"} "$0" gone > "$o/$t" 2>&1; }
    one lie RECOVERY_PORT="$P" LIAR_LIST=$lies & a=$!
    one still -u LIAR_LIST RECOVERY_PORT=$((P + 1)) & b=$!
    wait "$a"; lie=$?; wait "$b"; still=$?
    sed 's/^/lie: /' "$o/lie"; sed 's/^/still: /' "$o/still"
    grep -q 'the liar said it [1-9]' "$o/lie" || { echo "[recovery-liar] FAIL: the liar said nothing"; exit 1; }
    grep -q 'the liar said it 0 ' "$o/still" || { echo "[recovery-liar] FAIL: the control lied"; exit 1; }
    if grep -q 'not whole before' "$o/lie" "$o/still"; then echo "[recovery-liar] FAIL: a fleet was not whole before the kill"; exit 1; fi
    if [ -n "${RECOVERY_LIAR_EXPECT_RED:-}" ]; then
        [ "$lie$still" = 10 ] && { echo "[recovery-liar] NC RED as expected"; exit 0; }
        echo "[recovery-liar] NC FAIL: lied to $lie, control $still"; exit 1
    fi
    [ "$lie$still" = 00 ] && { echo "[recovery-liar] ALL PASS"; exit 0; }
    echo "[recovery-liar] RED (lied to $lie, control $still)"; exit 1
fi
if [ "${1:-}" = gone ]; then
    o=$(mktemp); trap 'rm -f "$o"' EXIT
    export RECOVERY_RECORDS="${RECOVERY_RECORDS:-25}"
    python3 "$HERE/recovery_numbers.py" "$BIN" "$ROOT/relay/relay" --gone | tee "$o"
    l=$(grep '^\[recovery\] gone before=' "$o")
    # five whole copies before the kill, or it says nothing about the empty node
    case "$l" in *" before=5 "*) ;; *) echo "[recovery-gone] FAIL: the fleet was not whole before the kill"; exit 1 ;; esac
    case "$l" in *"the new node lacks 0 of "*"a new device: $RECOVERY_RECORDS of $RECOVERY_RECORDS") red=0 ;; *) red=1 ;; esac
    if [ -n "${RECOVERY_GONE_EXPECT_RED:-}" ]; then
        [ $red = 1 ] && { echo "[recovery-gone] NC RED as expected"; exit 0; }
        echo "[recovery-gone] NC FAIL: nothing was lost"; exit 1
    fi
    [ $red = 0 ] && { echo "[recovery-gone] ALL PASS"; exit 0; }
    echo "[recovery-gone] RED"; exit 1
fi
A=""
if [ "${1:-}" = alone ]; then A="--alone"; WANT="V1 V2 V3 V4"; fi
o=$(mktemp); trap 'rm -f "$o"' EXIT
python3 "$HERE/recovery_numbers.py" "$BIN" "$ROOT/relay/relay" $A | tee "$o"
got=$(sed -n 's/^\[recovery\] RESULT //p' "$o")
[ -n "$got" ] || { echo "[recovery] CHANGED: no result"; exit 1; }
if [ "$got" = "${WANT:-none red}" ]; then echo "[recovery] AS RECORDED"; exit 0; fi
echo "[recovery] CHANGED: red on '$got', recorded '${WANT:-none red}'"; exit 1
