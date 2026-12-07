#!/bin/bash
# tests/host/run_survival4_undo.sh — ROADMAP 1-7, the four survival levels:
# the undo slice. A revision the owner takes back (`mind undo <key>`) is a
# change to the mind like any other (S4), so the record of it must survive
# kill -9 (S2) and `mind explain` must say the value came back BY AN UNDO,
# not as a fresh teach. Design: docs/architecture/30-module/research/
# survival-4.md §6 (pass lines fixed before the implementation; on master
# `mind undo` does not exist, so u1..u4 are red, u5 is a control).
#
# One hosted node on a durable dir. Life 1 (FIFO): teach sky blue, teach sky
# green, undo sky, undo sky (again), undo sea (never taught), teach night
# black, undo night (never revised), explain sky; kill -9.
# Life 2 (same dir, piped): explain sky, conflicts.
#   u1 undo      life 1: "[mind] undo "sky": "green" -> "blue"" and explain has
#                current "sky" -> "blue" and the revision "green" superseded by
#                "blue" ... ", by mind undo"
#   u2 survives  life 2 (after kill -9): the same current and the same undo
#                revision line
#   u3 again     the second `mind undo sky` takes nothing back ("nothing to
#                take back"), so life 2 still holds blue (a redo would say green)
#   u4 none      `mind undo sea` (never taught) and `mind undo night` (taught
#                once, never revised) say "nothing to take back" and the node
#                lives on (life 1 reaches its explain)
#   u5 teach     control: the first revision blue -> green (a teach) is NOT
#                marked as an undo, in both lives
# Negative controls (built by the implementation): -DMC_NC_UNDO_NOWHY -> u1 red;
# -DMC_NC_NOPERSIST -> u2 red (and u5, whose life-2 half reads the record),
# u1, u3 and u4 green.
#
# Output: "[undo] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
# Env: UN_KERNEL (binary to test), UN_LOGDIR (default mktemp).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${UN_KERNEL:-$BOOT/p-kernel}"
if [ -z "${UN_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[undo] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[undo] FATAL: no kernel at $KERNEL"; exit 1; }
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET
LOGDIR="${UN_LOGDIR:-$(mktemp -d /tmp/undo.XXXXXX)}"
mkdir -p "$LOGDIR"
REDS=""
res() { echo "[undo] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
KPID=""
stop_kernel() {
    if [ -n "$KPID" ]; then kill -9 "$KPID" 2>/dev/null; wait "$KPID" 2>/dev/null; fi
    KPID=""; exec 7>&- 2>/dev/null
}
trap stop_kernel EXIT
start_kernel() {  # <dir> <log>
    local fifo="$LOGDIR/in.$$"
    rm -f "$fifo"; mkfifo "$fifo" || return 1
    PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$1" "$KERNEL" <"$fifo" >"$2" 2>&1 &
    KPID=$!; exec 7>"$fifo"; rm -f "$fifo"
}
send() { printf '%s\n' "$1" >&7; }
wait_count() {  # <file> <ERE> <count> <secs>
    local n=0
    while [ "$n" -lt "$(( $4 * 2 ))" ]; do
        [ "$(grep -acE "$2" "$1" 2>/dev/null)" -ge "$3" ] && return 0
        sleep 0.5; n=$((n + 1))
    done
    return 1
}
UNDO_LINE='\[mind\] undo "sky": "green" -> "blue"'
CUR='current: "sky" -> "blue"'
UREV='revision: key [0-9]+ "sky": "green" \(taught here.*superseded by "blue" taught here.*, by mind undo'
TREV='revision: key [0-9]+ "sky": "blue" \(taught here.*superseded by "green" taught here'
NONE='\[mind\] undo "%s": nothing to take back'

echo "[undo] kernel=$KERNEL logs=$LOGDIR"
D="$LOGDIR/d"; rm -rf "$D"; mkdir -p "$D"
L1="$LOGDIR/life1.log"
start_kernel "$D" "$L1"; sleep 2
send 'mind teach sky blue';         wait_count "$L1" 'teach "sky"->"blue"' 1 120
send 'mind teach sky green';        wait_count "$L1" 'conflict recorded' 1 120
send 'mind undo sky';               wait_count "$L1" '\[mind\] undo "sky"|usage: mind' 1 120
send 'mind undo sky';               wait_count "$L1" '\[mind\] undo "sky"|usage: mind' 2 120
send 'mind undo sea';               wait_count "$L1" '\[mind\] undo "sea"|usage: mind' 1 60
send 'mind teach night black';      wait_count "$L1" 'teach "night"->"black"' 1 120
send 'mind undo night';             wait_count "$L1" '\[mind\] undo "night"|usage: mind' 1 60
send 'mind explain sky';            wait_count "$L1" 'revisions kept' 1 60
sleep 2
if grep -aqE "$UNDO_LINE" "$L1" && grep -aqF "$CUR" "$L1" && grep -aqE "$UREV" "$L1"
then res u1-undo PASS
else res u1-undo FAIL "life 1: $(grep -aE '\[mind\] undo "sky"|current:|usage: mind' "$L1" | head -2 | tr '\r\n' '  ')"; fi
NS="$(printf "$NONE" sky)"; NSEA="$(printf "$NONE" sea)"; NNI="$(printf "$NONE" night)"
if grep -aqE "$NS" "$L1"; then res u3-again PASS
else res u3-again FAIL "second undo of sky did not say nothing to take back"; fi
if grep -aqE "$NSEA" "$L1" && grep -aqE "$NNI" "$L1" && grep -aq 'revisions kept' "$L1"
then res u4-none PASS
else res u4-none FAIL "sea: $(grep -acE "$NSEA" "$L1") night: $(grep -acE "$NNI" "$L1") explain: $(grep -ac 'revisions kept' "$L1")"; fi
T1=0
grep -aE "$TREV" "$L1" | grep -aqv 'by mind undo' && T1=1
stop_kernel

L2="$LOGDIR/life2.log"
{ printf '%s\n' 'mind explain sky' 'mind conflicts' 'exit'; } \
    | timeout 400 env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$D" "$KERNEL" >"$L2" 2>&1
if grep -aqF "$CUR" "$L2" && grep -aqE "$UREV" "$L2"; then res u2-survives PASS
else res u2-survives FAIL "life 2: $(grep -a 'current:' "$L2" | head -1 | tr -d '\r') undo-rev $(grep -acE "$UREV" "$L2")"; fi
T2=0
grep -aE "$TREV" "$L2" | grep -aqv 'by mind undo' && T2=1
if [ "$T1" = 1 ] && [ "$T2" = 1 ] && ! grep -aE "$TREV" "$L1" "$L2" | grep -aq 'by mind undo'
then res u5-teach PASS
else res u5-teach FAIL "the teach revision blue -> green: life1 $T1 life2 $T2 (or marked as an undo)"; fi

echo "[undo] logs: $LOGDIR"
if [ -z "$REDS" ]; then echo "[undo] ALL PASS"; exit 0; fi
echo "[undo] RED:$REDS"; exit 1
