#!/bin/bash
# tests/host/run_survival4_part.sh — ROADMAP 1-7, the partition slice
# (research/survival-4.md: S4 x partition). A hole test written on master
# (2026-12-01): when a partition heals, the conflict records the healing leaves
# must survive kill -9 like the others (mind.mc).
#
# The shape is run_mind_conflicts.sh's rule arm (three relays):
#   A (id 1) on "R1,RH": sky blue              -> stamp 1, node 0
#   B (id 2) on "R2"   : fire warm, sky green  -> green stamp 2, node 1
#   C (id 3) on "R2,RH": learns green from B
# then B, R2, R1 die: A and C meet on RH. C refuses blue (stamp 1 < 2) and
# A moves to green. Then A and C are killed -9 and each boots alone on its store.
#   p1-before  life 1: C's `mind conflicts` has blue "refused on arrival"
#              superseded by green from node 1; A's has its blue superseded by
#              green from node 1
#   p2-C       life 2 of C (alone): the same refused record
#   p3-A       life 2 of A (alone): the same record
# -DMC_NC_NOPERSIST must turn p2 and p3 red and leave p1 green.
# Output: "[surv4p] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED.
# Env: SV4P_KERNEL (binary to test), SV4P_PORT (default 7561; uses +1..+3).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${SV4P_KERNEL:-$BOOT/p-kernel}"
if [ -z "${SV4P_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[surv4p] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[surv4p] FATAL: no kernel at $KERNEL"; exit 1; }
[ -x "$ROOT/relay/relay" ] || make -C "$ROOT/relay" >/dev/null || { echo "[surv4p] FATAL: relay"; exit 1; }
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
PORT="${SV4P_PORT:-7561}"
WORK="$(mktemp -d /tmp/surv4p.XXXXXX)"
REDS=""; QA=0; QB=0; QC=0; R1=0; R2=0; RH=0
res() { echo "[surv4p] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
cleanup() {
    for p in "$QA" "$QB" "$QC" "$R1" "$R2" "$RH"; do [ "$p" != 0 ] && kill -9 "$p" 2>/dev/null; done
    exec 5>&- 6>&- 9>&- 2>/dev/null; wait 2>/dev/null
    rm -rf "$WORK"
}
trap cleanup EXIT
wait_for() {  # <file> <ERE> <secs>
    local n=0
    while [ "$n" -lt "$(( $3 * 2 ))" ]; do
        grep -aqE "$2" "$1" 2>/dev/null && return 0
        sleep 0.5; n=$((n + 1))
    done
    return 1
}
REC_C='\[mind\] conflict key [0-9]+ "sky": "blue" \(from node 0, stamp 1, refused on arrival, prov kept\) superseded by "green" from node 1, stamp 2'
REC_A='\[mind\] conflict key [0-9]+ "sky": "blue" \(taught here.*\) superseded by "green" from node 1, stamp 2'

P1=$((PORT + 1)); P2=$((PORT + 2)); PH=$((PORT + 3))
"$ROOT/relay/relay" -p "$P1" > "$WORK/r1.log" 2>&1 & R1=$!
"$ROOT/relay/relay" -p "$P2" > "$WORK/r2.log" 2>&1 & R2=$!
"$ROOT/relay/relay" -p "$PH" > "$WORK/rh.log" 2>&1 & RH=$!
sleep 1
QAL="$WORK/qa.log"; QBL="$WORK/qb.log"; QCL="$WORK/qc.log"
mkfifo "$WORK/qa" "$WORK/qb" "$WORK/qc"; mkdir -p "$WORK/eqa" "$WORK/eqb" "$WORK/eqc"
env PKERNEL_NODE_ID=1 PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$WORK/eqa" PKERNEL_RELAY="127.0.0.1:$P1,127.0.0.1:$PH" \
    "$KERNEL" < "$WORK/qa" > "$QAL" 2>&1 &
QA=$!; exec 5<>"$WORK/qa"
env PKERNEL_NODE_ID=2 PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$WORK/eqb" PKERNEL_RELAY="127.0.0.1:$P2" \
    "$KERNEL" < "$WORK/qb" > "$QBL" 2>&1 &
QB=$!; exec 6<>"$WORK/qb"
env PKERNEL_NODE_ID=3 PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$WORK/eqc" PKERNEL_RELAY="127.0.0.1:$P2,127.0.0.1:$PH" \
    "$KERNEL" < "$WORK/qc" > "$QCL" 2>&1 &
QC=$!; exec 9<>"$WORK/qc"
for f in "$QAL" "$QBL" "$QCL"; do wait_for "$f" 'mind_net_task up' 90 || echo "[surv4p] note: $f mind_net_task not seen"; done
printf 'mind teach sky blue\n' >&5
printf 'mind teach fire warm\n' >&6
wait_for "$QBL" 'published mind/teach k=[0-9]+ v=[0-9]+ seq=1 ' 60 || echo "[surv4p] note: B fire not published"
printf 'mind teach sky green\n' >&6
wait_for "$QAL" 'published mind/teach' 60 || echo "[surv4p] note: A blue not published"
wait_for "$QBL" 'published mind/teach k=[0-9]+ v=[0-9]+ seq=2 ' 60 || echo "[surv4p] note: B green not published at seq 2"
wait_for "$QCL" 'remote teach arrived: "sky"->"green"' 150 || echo "[surv4p] note: green never reached C"
grep -aq 'remote teach arrived: "sky"->"blue"' "$QCL" && echo "[surv4p] note: C saw blue before the heal (partition leaked)"
kill -9 "$QB"; QB=0
kill -9 "$R2"; R2=0
kill -9 "$R1"; R1=0
wait_for "$QCL" 'conflict rule: incoming stamp [0-9]+ node 0|remote REVISE key [0-9]+ "sky": "green"->"blue"' 180 || echo "[surv4p] note: blue never reached C"
wait_for "$QAL" 'remote REVISE key [0-9]+ "sky": "blue"->"green"' 90 || echo "[surv4p] note: A never took green"
sleep 5
printf 'mind conflicts\n' >&5; printf 'mind conflicts\n' >&9
wait_for "$QAL" '\[mind\] conflicts: [0-9]+ kept' 30; wait_for "$QCL" '\[mind\] conflicts: [0-9]+ kept' 30
sleep 2
if grep -aqE "$REC_C" "$QCL" && grep -aqE "$REC_A" "$QAL"; then res p1-before PASS
else res p1-before FAIL "C: $(grep -a 'conflict key' "$QCL" | head -2 | tr '\r\n' '  ' | cut -c1-200) A: $(grep -a 'conflict key' "$QAL" | head -2 | tr '\r\n' '  ' | cut -c1-200)"; fi

# kill -9 both, then each boots alone on its own store (no relay, no autonet)
kill -9 "$QA" "$QC"; QA=0; QC=0
kill -9 "$RH"; RH=0
exec 5>&- 9>&- 2>/dev/null; wait 2>/dev/null
life2() {  # <store> <log>
    { sleep 2; printf '%s\n' 'mind conflicts' 'exit'; } \
        | timeout 120 env PKERNEL_NODE_ID="$3" PKERNEL_PFS_DIR="$1" "$KERNEL" > "$2" 2>&1
}
life2 "$WORK/eqc" "$WORK/c2.log" 3
life2 "$WORK/eqa" "$WORK/a2.log" 1
if grep -aqE "$REC_C" "$WORK/c2.log"; then res p2-C PASS
else res p2-C FAIL "life 2: $(grep -a 'conflicts\|conflict key' "$WORK/c2.log" | head -3 | tr '\r\n' '  ' | cut -c1-240)"; fi
if grep -aqE "$REC_A" "$WORK/a2.log"; then res p3-A PASS
else res p3-A FAIL "life 2: $(grep -a 'conflicts\|conflict key' "$WORK/a2.log" | head -3 | tr '\r\n' '  ' | cut -c1-240)"; fi

if [ -z "$REDS" ]; then echo "[surv4p] ALL PASS"; exit 0; fi
echo "[surv4p] RED:$REDS"; exit 1
