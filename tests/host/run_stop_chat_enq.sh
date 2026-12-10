#!/bin/bash
# tests/host/run_stop_chat_enq.sh — ROADMAP 0-14 S2 / 2-1 (work queue
# STOP-CHAT-ENQ, [stop-chat-enq]): while the node is stopped, ordinary chat may
# still answer, but a verified arithmetic winner must not go into the DLB ring
# (the DMN would distil it into the weights after the resume: learning from what
# happened while stopped). `mind teach` and the cradle bridge already refuse it.
# Written before the change: on master c1 is red.
#
# Needs a kernel built with -DSTUDENT_TEST_DLB_WIN (a newborn solves no sum, so
# the test build stands in a verified winner; the gate and the enqueue are the
# shipped code). One node, no network, a fresh PKERNEL_PFS_DIR.
#   c0 setup    before the stop `baby dlb ask 3+4=` enqueues: gated=1 enq=1
#               held=0 (red on a kernel without the test switch: no winner)
#   c1 stopped  after `stop now`, `baby dlb ask 5+2=` deliberates but holds:
#               gated=1 enq=0 held=1
#   c2 resumed  after `stop resume`, `baby dlb ask 6+1=` enqueues again: enq=1 held=0
# Falsifier: -DSWARM_STOP_NO_STUDENT_OBEY (with the test switch) -> c1 red.
# Output: "[sce] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
# Env: SCE_KERNEL (binary to test), SCE_LOGDIR (default mktemp), SCE_NODE (default 1).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${SCE_KERNEL:-$BOOT/p-kernel}"
[ -x "$KERNEL" ] || { echo "[sce] FATAL: no kernel at $KERNEL (build it with EXTRA_CFLAGS=-DSTUDENT_TEST_DLB_WIN)"; exit 1; }
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET
LOGDIR="${SCE_LOGDIR:-$(mktemp -d /tmp/sce.XXXXXX)}"
mkdir -p "$LOGDIR"
REDS=""
res() { echo "[sce] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
KPID=""
stop_kernel() {
    if [ -n "$KPID" ]; then kill -9 "$KPID" 2>/dev/null; wait "$KPID" 2>/dev/null; fi
    KPID=""; exec 7>&- 2>/dev/null
}
trap stop_kernel EXIT
cnt() { grep -acE "$2" "$1" 2>/dev/null; }
wait_count() {  # <file> <ERE> <count> <secs>
    local n=0
    while [ "$n" -lt "$(( $4 * 2 ))" ]; do
        [ "$(cnt "$1" "$2")" -ge "$3" ] && return 0
        sleep 0.5; n=$((n + 1))
    done
    return 1
}
ask_line() {  # <log> <n> -> the n-th [dlb-ask] line without the pending field
    grep -a '^\[dlb-ask\] ' "$1" | tr -d '\r' | sed -n "${2}p" | sed 's/ pending=.*//'
}
echo "[sce] kernel=$KERNEL logs=$LOGDIR"
D="$LOGDIR/d"; rm -rf "$D"; mkdir -p "$D"
L="$LOGDIR/node.log"
fifo="$LOGDIR/in.$$"; rm -f "$fifo"; mkfifo "$fifo"
PKERNEL_NODE_ID="${SCE_NODE:-1}" PKERNEL_PFS_DIR="$D" "$KERNEL" <"$fifo" >"$L" 2>&1 &
KPID=$!; exec 7>"$fifo"; rm -f "$fifo"
sleep 2
printf 'baby dlb ask 3+4=\n' >&7
wait_count "$L" '^\[dlb-ask\] ' 1 180
printf 'stop now\n' >&7
wait_count "$L" '\[stop\] stopped 1' 1 30
printf 'baby dlb ask 5+2=\n' >&7
wait_count "$L" '^\[dlb-ask\] |\[stop\] refused: student' 2 120
printf 'stop resume\n' >&7
wait_count "$L" '\[stop\] stopped 0' 1 30
printf 'baby dlb ask 6+1=\n' >&7
wait_count "$L" '^\[dlb-ask\] ' 3 120
sleep 1
stop_kernel

a1=$(ask_line "$L" 1); a2=$(ask_line "$L" 2); a3=$(ask_line "$L" 3)
if [ "$a1" = "[dlb-ask] gated=1 enq=1 held=0" ]; then res c0-setup PASS "before the stop: $a1"
else res c0-setup FAIL "before the stop: [$a1] (want gated=1 enq=1 held=0; no winner = not a -DSTUDENT_TEST_DLB_WIN build?)"; fi
if [ "$a2" = "[dlb-ask] gated=1 enq=0 held=1" ] && [ "$(cnt "$L" '\[stop\] refused: student')" = 0 ]; then
    res c1-stopped PASS "while stopped: $a2"
else res c1-stopped FAIL "while stopped: [$a2] (want gated=1 enq=0 held=1, the ask not refused)"; fi
if [ "$a3" = "[dlb-ask] gated=1 enq=1 held=0" ]; then res c2-resumed PASS "after the resume: $a3"
else res c2-resumed FAIL "after the resume: [$a3] (want gated=1 enq=1 held=0)"; fi

echo "[sce] logs: $LOGDIR"
if [ -z "$REDS" ]; then echo "[sce] ALL PASS"; exit 0; fi
echo "[sce] RED:$REDS"; exit 1
