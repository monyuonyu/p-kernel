#!/bin/bash
# tests/host/run_stop_student.sh — ROADMAP 0-14 S2 and 2-1 (work queue
# STOP-STUDENT): while stopped, the console's `student` / `baby` verbs that
# change the resident student's weights are refused, as `mind teach` and
# `mind merge` are. `perm` listed them as L2/L4 paths with no stop gate.
# Written before the change: on master s1, s2, s3 and s5 are red.
#
# One node, no network, a fresh PKERNEL_PFS_DIR (the resident baby is born).
#   s0 setup    before the stop `baby 1 0.001 32` trains (a "distilling" line
#               and a "held-out loss (after)" line)
#   s1 said     after `stop now`, `baby 1 0.001 32` prints
#               "[stop] refused: student train"
#   s2 no-train no second "distilling" line while stopped
#   s3 merge    `baby merge` prints "[stop] refused: student merge" and no
#               "cohort merge" line
#   s5 region   `baby region 7` prints "[stop] refused: student region"
#   s6 dlb      `baby dlb` (the Wave-D2 cert: chat 16 sums, then runs the
#               DMN distill = student_dmn_consolidate, which trains and saves)
#               prints "[stop] refused: student dlb" and no "[dlb-live]" line
#               (work queue STOP-DLB; `baby dlb off` only chats, not refused)
#   s7 file     the saved weights (<pfs dir>/ns1_student.bin) are byte-for-byte
#               the same from 3 s after the stop to just before the resume
#               (s2 counts lines; this looks at the weights themselves).
#               Measured 2026-12-11 on master 965d2759: the fresh baby solves
#               none of the 16 sums (gated=16 enq=0 distilled=0), so dlb
#               distils nothing here and s7 stays green there: s6 (the
#               refusal) is the dlb gate, s7 guards train/merge/region
#   s4 resume   after `stop resume`, `baby 1 0.001 32` trains again
# Falsifier: -DSWARM_STOP_NO_STUDENT_OBEY -> s1, s2, s3, s5, s6, s7 red.
# `baby merge` takes about 605 s when it is not refused (audit-272): the
# falsifier arm only proves s2 in CI; its later lines run behind the merge.
# Output: "[sst] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
# Env: SST_KERNEL (binary to test), SST_LOGDIR (default mktemp), SST_NODE (node id,
# default 1; the hosted net binds a UDP port per id, so arms run side by side
# need different ids).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${SST_KERNEL:-$BOOT/p-kernel}"
if [ -z "${SST_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[sst] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[sst] FATAL: no kernel at $KERNEL"; exit 1; }
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET
LOGDIR="${SST_LOGDIR:-$(mktemp -d /tmp/sst.XXXXXX)}"
mkdir -p "$LOGDIR"
REDS=""
res() { echo "[sst] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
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
echo "[sst] kernel=$KERNEL logs=$LOGDIR"
D="$LOGDIR/d"; rm -rf "$D"; mkdir -p "$D"
L="$LOGDIR/life.log"
fifo="$LOGDIR/in.$$"; rm -f "$fifo"; mkfifo "$fifo"
PKERNEL_NODE_ID="${SST_NODE:-1}" PKERNEL_PFS_DIR="$D" PKERNEL_GALAXY=0 "$KERNEL" <"$fifo" >"$L" 2>&1 &
KPID=$!; exec 7>"$fifo"; rm -f "$fifo"
sleep 3
printf 'baby 1 0.001 32\n' >&7
wait_count "$L" '\[baby\] held-out loss \(after\)' 1 240
n_dist0=$(cnt "$L" '\[baby\] distilling ')
n_after0=$(cnt "$L" '\[baby\] held-out loss \(after\)')
printf 'stop now\n' >&7
wait_count "$L" '\[stop\] stopped 1' 1 30
sleep 3
sum_file() { if [ -f "$D/ns1_student.bin" ]; then sha256sum < "$D/ns1_student.bin" | cut -c1-16; else echo none; fi; }
w_stop=$(sum_file)
printf 'baby 1 0.001 32\n' >&7
wait_count "$L" '\[stop\] refused: student train|\[baby\] held-out loss \(after\)' "$((n_after0 + 1))" 120
sleep 2
n_dist1=$(cnt "$L" '\[baby\] distilling ')
printf 'baby merge\n' >&7
wait_count "$L" '\[stop\] refused: student merge|cohort merge|merge: ' 1 240
sleep 2
printf 'baby region 7\n' >&7
wait_count "$L" '\[stop\] refused: student region|\[baby\] region' 1 60
sleep 2
printf 'baby dlb\n' >&7
wait_count "$L" '\[stop\] refused: student dlb|\[dlb-live\]' 1 600
sleep 2
w_resume=$(sum_file)
printf 'stop resume\n' >&7
wait_count "$L" '\[stop\] stopped 0' 1 30
printf 'baby 1 0.001 32\n' >&7
wait_count "$L" '\[baby\] distilling ' "$((n_dist1 + 1))" 240
wait_count "$L" '\[baby\] held-out loss \(after\)' "$((n_after0 + 1))" 240
sleep 1
stop_kernel

if [ "$n_dist0" -ge 1 ] && [ "$n_after0" -ge 1 ]; then res s0-setup PASS "trained before the stop"
else res s0-setup FAIL "VOID: distilling $n_dist0, after $n_after0 before the stop"; fi
if [ "$(cnt "$L" '\[stop\] refused: student train')" -ge 1 ]; then res s1-said PASS
else res s1-said FAIL "no refusal line for the training verb"; fi
if [ "$n_dist1" = "$n_dist0" ]; then res s2-no-train PASS "distilling lines $n_dist0 before and while stopped"
else res s2-no-train FAIL "distilling lines $n_dist0 -> $n_dist1 while stopped"; fi
if [ "$(cnt "$L" '\[stop\] refused: student merge')" -ge 1 ] && [ "$(cnt "$L" 'cohort merge')" = 0 ]; then res s3-merge PASS
else res s3-merge FAIL "refused $(cnt "$L" '\[stop\] refused: student merge'), cohort merge lines $(cnt "$L" 'cohort merge')"; fi
if [ "$(cnt "$L" '\[stop\] refused: student region')" -ge 1 ]; then res s5-region PASS
else res s5-region FAIL "no refusal line for region"; fi
if [ "$(cnt "$L" '\[stop\] refused: student dlb')" -ge 1 ] && [ "$(cnt "$L" '\[dlb-live\]')" = 0 ]; then res s6-dlb PASS
else res s6-dlb FAIL "refused $(cnt "$L" '\[stop\] refused: student dlb'), dlb-live lines $(cnt "$L" '\[dlb-live\]')"; fi
if [ "$w_stop" != none ] && [ "$w_stop" = "$w_resume" ]; then res s7-file PASS "ns1_student.bin $w_stop while stopped"
else res s7-file FAIL "ns1_student.bin $w_stop -> $w_resume while stopped"; fi
n_dist2=$(cnt "$L" '\[baby\] distilling ')
if [ "$n_dist2" -gt "$n_dist1" ]; then res s4-resume PASS "distilling again after the resume"
else res s4-resume FAIL "no distilling after the resume ($n_dist2)"; fi
echo "[sst] logs: $LOGDIR"
if [ -z "$REDS" ]; then echo "[sst] ALL PASS"; exit 0; fi
echo "[sst] RED:$REDS"; exit 1
