#!/bin/bash
# tests/host/run_survival4_forget.sh — ROADMAP 1-7, the four survival levels,
# the forgetting slice (S2 x S4): "it was known, then forgotten" survives kill -9.
# Design and pass lines: docs/architecture/30-module/research/survival-4.md §5
# (fixed 2026-11-30 BEFORE any implementation; on master F1 and F2 are red:
# an evicted fact leaves only an [r3-fq] EVICT line on the console, and
# `mind explain` says "none held (never taught here, or evicted ...)").
#
# One hosted node on a durable dir, fed through a FIFO. Life 1: teach sky blue,
# sea green, sun red, grass yellow (the queue holds R3_FQ_MAX = 4), each until
# RETAINED (a queue of PENDING facts refuses an arrival), then night black:
# sky (salience 1, the oldest) is evicted. explain sky, explain night; kill -9.
# Life 2 (same dir): explain sky, explain night.
#   F0 evict    (VOID guard) life 1 printed "[r3-fq] EVICT fact seq=1"
#   F1 record   life 1 `mind explain sky`: forgotten: "sky" -> "blue" (taught here
#   F2 survives life 2 the same forgotten line for sky
#   F3 current  life 2 `mind explain night`: current: "night" -> "black" (control)
#   F4 not back life 2 `mind explain sky` still says current: none held (the
#               record of a forgotten fact does not put the fact back)
# Negative controls (built by the implementation): -DMF_NC_NORECORD -> F1 red,
# -DMF_NC_NOPERSIST -> F2 red (F1 green).
#
# Output: "[surv4f] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
# Env: SV4F_KERNEL (binary to test), SV4F_LOGDIR (default mktemp).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${SV4F_KERNEL:-$BOOT/p-kernel}"
if [ -z "${SV4F_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[surv4f] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[surv4f] FATAL: no kernel at $KERNEL"; exit 1; }
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET
LOGDIR="${SV4F_LOGDIR:-$(mktemp -d /tmp/surv4f.XXXXXX)}"
mkdir -p "$LOGDIR"
REDS=""
res() { echo "[surv4f] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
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
cnt() { grep -acE "$2" "$1" 2>/dev/null; }
wait_count() {  # <file> <ERE> <count> <secs>
    local n=0
    while [ "$n" -lt "$(( $4 * 2 ))" ]; do
        [ "$(cnt "$1" "$2")" -ge "$3" ] && return 0
        sleep 0.5; n=$((n + 1))
    done
    return 1
}
# a fact is evicted only once RETAINED: ask `mind explain <key>` until a new
# "consolidated: RETAINED" line appears (run_moment_evicted.sh)
retained() {  # <log> <key> <secs>
    local n0 n=0
    n0=$(cnt "$1" 'consolidated: RETAINED')
    while [ "$n" -lt "$3" ]; do
        send "mind explain $2"
        sleep 3; n=$((n + 3))
        [ "$(cnt "$1" 'consolidated: RETAINED')" -gt "$n0" ] && return 0
    done
    echo "[surv4f] note: $2 not RETAINED in $3 s"; return 1
}
FORGOT='forgotten: "sky" -> "blue" \(taught here'
NONE='current: none held'

echo "[surv4f] kernel=$KERNEL logs=$LOGDIR"
D="$LOGDIR/d"; rm -rf "$D"; mkdir -p "$D"
L1="$LOGDIR/life1.log"
start_kernel "$D" "$L1"; sleep 2
for kv in 'sky blue' 'sea green' 'sun red' 'grass yellow'; do
    send "mind teach $kv"
    retained "$L1" "${kv%% *}" 240
done
send 'mind teach night black';      wait_count "$L1" '\[r3-fq\] EVICT fact' 1 120
sleep 2
N0="$(cnt "$L1" 'explain "sky"')"
send 'mind explain sky';            wait_count "$L1" 'explain "sky"' "$((N0 + 1))" 30
send 'mind explain night';          wait_count "$L1" 'explain "night"' 1 30
sleep 2
if grep -aqE '\[r3-fq\] EVICT fact seq=1 ' "$L1"; then res f0-evict PASS
else res f0-evict FAIL "VOID: life 1 did not evict sky (seq 1): $(grep -a 'EVICT\|arrival refused' "$L1" | head -2 | tr '\n' ' ')"; fi
# the explain after the evict is the last "explain "sky"" block in life 1
LAST1="$(awk '/explain "sky"/ { b = "" } { b = b $0 "\n" } END { printf "%s", b }' "$L1")"
if printf '%s' "$LAST1" | grep -aqE "$FORGOT"; then res f1-record PASS
else res f1-record FAIL "life 1 after the evict: $(printf '%s' "$LAST1" | grep -a 'current:\|forgotten' | head -2 | tr '\n' ' ')"; fi
stop_kernel

L2="$LOGDIR/life2.log"
{ sleep 2; printf '%s\n' 'mind explain sky' 'mind explain night' 'exit'; } \
    | timeout 300 env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$D" "$KERNEL" >"$L2" 2>&1
if grep -aqE "$FORGOT" "$L2"; then res f2-survives PASS
else res f2-survives FAIL "life 2: $(grep -a 'explain "sky"' -A3 "$L2" | grep -a 'current:\|forgotten' | head -2 | tr '\n' ' ')"; fi
if grep -aqF 'current: "night" -> "black"' "$L2"; then res f3-current PASS
else res f3-current FAIL "$(grep -a 'current:' "$L2" | tail -1)"; fi
if grep -a 'explain "sky"' -A2 "$L2" | grep -aqF "$NONE"; then res f4-not-back PASS
else res f4-not-back FAIL "life 2 sky: $(grep -a 'explain "sky"' -A2 "$L2" | grep -a 'current:' | head -1)"; fi

echo "[surv4f] logs: $LOGDIR"
if [ -z "$REDS" ]; then echo "[surv4f] ALL PASS"; exit 0; fi
echo "[surv4f] RED:$REDS"; exit 1
