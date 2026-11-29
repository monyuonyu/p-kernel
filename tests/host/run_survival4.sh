#!/bin/bash
# tests/host/run_survival4.sh — ROADMAP 1-7, the four survival levels, first
# slice: the record of a revision survives kill -9 (S2 x S4).
# Design and pass lines: docs/architecture/30-module/research/survival-4.md
# (fixed 2026-11-29 BEFORE any implementation; on master V2 is red because
# the conflict history mc_hist is RAM only, the controls are green).
#
# One hosted node on a durable dir, fed through a FIFO. Life 1: snapshot,
# teach sky blue, snapshot, teach sky green, snapshot, conflicts; kill -9.
# Life 2 (same dir): conflicts, ask sky, explain sky.
#   V1 before   life 1 `mind conflicts`: 1 kept, "sky": "blue" superseded by "green"
#   V2 survives life 2 the same record: `mind conflicts` 1 kept with blue -> green,
#               and `mind ask sky` prints "conflict history: ... "sky": "blue""
#   V3 current  life 2 `mind explain sky`: current: "sky" -> "green" (mind.fq; control)
#   V4 snap     life 1 snapshots before and after the revision differ in facts (control)
#   V5 after    life 3 (same dir) teaches sky blue again: 2 kept, the restored
#               record is not overwritten (the ring index survives too)
# Negative control (built by the implementation): -DMC_NC_NOPERSIST -> V2 red.
#
# Output: "[surv4] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
# Env: SV4_KERNEL (binary to test), SV4_LOGDIR (default mktemp).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${SV4_KERNEL:-$BOOT/p-kernel}"
if [ -z "${SV4_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[surv4] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[surv4] FATAL: no kernel at $KERNEL"; exit 1; }
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET
LOGDIR="${SV4_LOGDIR:-$(mktemp -d /tmp/surv4.XXXXXX)}"
mkdir -p "$LOGDIR"
REDS=""
res() { echo "[surv4] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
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
HEAD_RE='^\[snap\] (took|unchanged) seq=[0-9]+ id=[0-9a-f]{64}'
# slot <log> <n> <name>: "<state> <id>" of slot <name> in the n-th take (run_mind_snapshot.sh)
slot() {
    awk -v n="$2" -v nm="$3" '
        /^\[snap\] (took|unchanged) seq=/ { k++ ; next }
        k == n && $1 == "[snap]" && $2 == nm { print $3, $5; exit }' "$1" | sed 's/id=//'
}
REC='conflict key [0-9]+ "sky": "blue" \(taught here.*superseded by "green" taught here'
CNT='\[mind\] conflicts: 1 kept'

echo "[surv4] kernel=$KERNEL logs=$LOGDIR"
D="$LOGDIR/d"; rm -rf "$D"; mkdir -p "$D"
L1="$LOGDIR/life1.log"
start_kernel "$D" "$L1"; sleep 2
send 'mind snapshot';               wait_count "$L1" "$HEAD_RE" 1 60
send 'mind teach sky blue';         wait_count "$L1" 'teach "sky"->"blue"' 1 120
send 'mind snapshot';               wait_count "$L1" "$HEAD_RE" 2 60
send 'mind teach sky green';        wait_count "$L1" 'teach "sky"->"green"|conflict recorded' 1 120
send 'mind snapshot';               wait_count "$L1" "$HEAD_RE" 3 60
send 'mind conflicts';              wait_count "$L1" "$CNT" 1 30
sleep 2
if grep -aqE "$CNT" "$L1" && grep -aqE "$REC" "$L1"; then res v1-before PASS
else res v1-before FAIL "life 1 has no blue -> green record"; fi
F2="$(slot "$L1" 2 facts)"; F3="$(slot "$L1" 3 facts)"
if [ -n "$F2" ] && [ -n "$F3" ] && [ "$F2" != "$F3" ]; then res v4-snap PASS
else res v4-snap FAIL "facts before [$F2] after [$F3]"; fi
stop_kernel

L2="$LOGDIR/life2.log"
{ printf '%s\n' 'mind conflicts' 'mind ask sky' 'mind explain sky' 'exit'; } \
    | timeout 400 env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$D" "$KERNEL" >"$L2" 2>&1
if grep -aqE "$CNT" "$L2" && grep -aqE "$REC" "$L2" && grep -aqE 'conflict history: key [0-9]+ "sky": "blue"' "$L2"
then res v2-survives PASS
else res v2-survives FAIL "life 2: $(grep -a '\[mind\] conflicts:' "$L2" | head -1)"; fi
if grep -aqF 'current: "sky" -> "green"' "$L2"; then res v3-current PASS
else res v3-current FAIL "$(grep -a 'current:' "$L2" | head -1)"; fi

# V5 (audit-243): life 3 adds a revision on top of the restored ring. The ring
# index is part of what survives: if it came back as 0, the new record would
# overwrite the restored one (blue -> green) and `mind conflicts` would say
# 1 kept. Teach sky blue again = a new record "green" superseded by "blue".
L3="$LOGDIR/life3.log"
REC2='conflict key [0-9]+ "sky": "green" \(taught here.*superseded by "blue" taught here'
start_kernel "$D" "$L3"; sleep 2
send 'mind teach sky blue';         wait_count "$L3" 'conflict recorded' 1 120
send 'mind conflicts';              wait_count "$L3" '\[mind\] conflicts: [0-9]+ kept' 1 30
sleep 2
if grep -aqE '\[mind\] conflicts: 2 kept' "$L3" && grep -aqE "$REC" "$L3" && grep -aqE "$REC2" "$L3"
then res v5-after PASS
else res v5-after FAIL "life 3: $(grep -a '\[mind\] conflicts:' "$L3" | tail -1)"; fi
stop_kernel

echo "[surv4] logs: $LOGDIR"
if [ -z "$REDS" ]; then echo "[surv4] ALL PASS"; exit 0; fi
echo "[surv4] RED:$REDS"; exit 1
