#!/bin/bash
# ---------------------------------------------------------------------------
# run_probe_stall.sh — [probe-stall] work queue CRADLE-PROBE-STALL
#
# `cradle probe` / `cradle probe-canon` read the resident baby's held-out
# windows on the console. The console is the init task (priority 1) and
# net_task is priority 3, so a console verb that computes for a while holds
# net_task off for all of it, region or not (12-11: 1.4-1.9 s per probe).
#
# One node, its own relay, PKERNEL_PFS_DIR, PKERNEL_WRTT_TRACE=1 (net_task
# prints "[wrtt] gap ms=G" when two polls are > 100 ms apart). Build the
# kernel with -DST_DMN_INTERVAL=1 (the DMN never distills) so the only
# compute is the console's. `student gate` makes the baby resident (a fresh
# one, no training: the weights are the same on every run), then:
#   q0 a quiet 12 s window: gaps > 100 ms <= PS_MAX (the node is calm)
#   p0 PS_N (4) `cradle probe` and 1 `cradle probe-canon` all answered
#   t0 the console went idle after the probes (swim's trace lines between the
#      end mark and the tail), else the gaps were never reported
#   p1 from the first probe to the tail, gaps > 100 ms <= PS_MAX (1)
#   p2 the longest of them <= PS_TAU (250 ms, the region tau)
# The probe values are printed (PS-VALUES) so two kernels can be compared.
# Env: PS_KERNEL (binary), PS_N, PS_MAX, PS_TAU, PS_LOGDIR, PS_PORT,
#      PS_VERB (probe | quant: `student quant` and `student loss`, CONSOLE-VERB-STALL).
# ---------------------------------------------------------------------------
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
KERNEL="${PS_KERNEL:-$ROOT/boot/linux_x86_64/p-kernel}"
[ -x "$KERNEL" ] || { echo "[probe-stall] FATAL: no kernel $KERNEL (build with EXTRA_CFLAGS=-DST_DMN_INTERVAL=1)"; exit 1; }
RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
[ -x "$RELAY" ] || { echo "[probe-stall] FATAL: no relay"; exit 1; }
PORT="${PS_PORT:-7783}"
PS_N="${PS_N:-4}"; PS_MAX="${PS_MAX:-1}"; PS_TAU="${PS_TAU:-250}"
# PS_VERB=quant (CONSOLE-VERB-STALL): the console verbs are PS_N `student quant 8 row`
# (two held-out reads each, the resident and an int8 copy) and one `student loss`
# instead of the probes; p0 counts their lines. Default: probe.
PS_VERB="${PS_VERB:-probe}"
PAUSE=6; [ "$PS_VERB" = quant ] && PAUSE=14
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_PFS_BACKEND PKERNEL_SUPERNODE \
      PKERNEL_NODE_SEED PKERNEL_NODE_WIDE PKERNEL_N2C_TEST_WIDE0
d=$(mktemp -d); PIDS=""
trap 'kill $PIDS 2>/dev/null; rm -rf "$d"' EXIT
LOGDIR="${PS_LOGDIR:-$d}"; mkdir -p "$LOGDIR"
L="$LOGDIR/probe_stall.log"

"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & PIDS="$!"
sleep 1
mkdir -p "$d/pfs"
feed() {
    sleep 8; echo "student gate"; sleep 8
    echo "echo PS-QUIET-BEGIN"; sleep 12; echo "echo PS-QUIET-END"; sleep 1
    echo "echo PS-PROBE-BEGIN"
    local k=0
    if [ "$PS_VERB" = quant ]; then
        # two held-out reads a verb (2-10 s in the box): a longer pause, or the lines queue
        # past the tail and t0 cannot see the console go idle
        while [ "$k" -lt "$PS_N" ]; do echo "student quant 8 row"; sleep "$PAUSE"; k=$((k + 1)); done
        echo "student loss"; sleep "$PAUSE"
    else
        while [ "$k" -lt "$PS_N" ]; do echo "cradle probe"; sleep 6; k=$((k + 1)); done
        echo "cradle probe-canon"; sleep 6
    fi
    # a probe can take longer than the pause: the lines queue, and net_task
    # only prints its gap when it polls again. So idle 15 s after the mark
    # (t0 below checks that the node did run its other tasks there)
    echo "echo PS-PROBE-END"; sleep 15; echo "echo PS-TAIL"; sleep 2; echo "exit"
}
feed |
  timeout $((70 + (PS_N + 1) * PAUSE + 60)) env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$d/pfs" PKERNEL_WRTT_TRACE=1 \
      PKERNEL_AUTONET=1 PKERNEL_RELAY="127.0.0.1:$PORT" "$KERNEL" > "$L" 2>&1

fail=0
res() { echo "[probe-stall] $1 $2 $3"; [ "$2" = PASS ] || fail=1; }
# gaps between two markers (the shell echoes them in order with net_task's lines)
gaps_in() {
    tr -d '\r' < "$L" | awk -v b="$1" -v e="$2" \
        'index($0, e) { on = 0 } on && /\[wrtt\] gap ms=/ { sub(/.*gap ms=/, ""); sub(/ .*/, ""); print } index($0, b) { on = 1 }'
}
for m in PS-QUIET-BEGIN PS-QUIET-END PS-PROBE-BEGIN PS-PROBE-END PS-TAIL; do
    grep -aq "$m" "$L" || res g0-mark FAIL "no $m in the log"
done
qg=$(gaps_in PS-QUIET-BEGIN PS-QUIET-END)
pg=$(gaps_in PS-PROBE-BEGIN PS-TAIL)
# t0: swim's trace lines between the end mark and the tail = the console was
# idle there, so a net_task held off by the probes has polled and said so
tw=$(tr -d '\r' < "$L" | awk 'index($0, "PS-TAIL") { on = 0 } on && /\[wrtt\] (tx|rx) / { n++ } index($0, "PS-PROBE-END") { on = 1 } END { print n + 0 }')
[ "$tw" -ge 1 ] && res t0-idle PASS "$tw swim trace line(s) after the probes (the console went idle)" \
    || res t0-idle FAIL "no swim trace line after the probes: the console never went idle (unmeasurable)"
qn=$(echo "$qg" | grep -c '[0-9]')
pn=$(echo "$pg" | grep -c '[0-9]')
pmx=$(echo "$pg" | sort -n | tail -1); pmx=${pmx:-0}
if [ "$PS_VERB" = quant ]; then
    np=$(grep -ac '\[st-quant\] bits=' "$L")
    nc=$(grep -ac 'held-out loss (before)' "$L")
    VALRE='fp32=[0-9.]* q=[0-9.]*\|held=[0-9]*win\|loss (before) = [0-9.]*'
else
    np=$(grep -ac 'probe_loss=' "$L")
    nc=$(grep -ac 'canon_probe=' "$L")
    VALRE='probe_loss=[0-9.]*\|canon_probe=[0-9.]*'
fi
grep -aq '\[baby\] resident student' "$L" || res p0-baby FAIL "the baby was never made resident"
[ "$qn" -le "$PS_MAX" ] && res q0-quiet PASS "$qn gap(s) > 100 ms in the quiet window (max $PS_MAX)" \
    || res q0-quiet FAIL "$qn gap(s) > 100 ms in the quiet window (max $PS_MAX): $(echo $qg | head -c 200)"
[ "$np" -ge "$PS_N" ] && [ "$nc" -ge 1 ] && res p0-answered PASS "$np probe and $nc probe-canon line(s)" \
    || res p0-answered FAIL "$np probe line(s) (want $PS_N), $nc probe-canon"
[ "$pn" -le "$PS_MAX" ] && res p1-gaps PASS "$pn gap(s) > 100 ms while probing (max $PS_MAX)" \
    || res p1-gaps FAIL "$pn gap(s) > 100 ms while probing (max $PS_MAX): $(echo $pg | head -c 200)"
[ "$pmx" -le "$PS_TAU" ] && res p2-longest PASS "longest $pmx ms (tau $PS_TAU)" \
    || res p2-longest FAIL "longest $pmx ms (tau $PS_TAU)"
echo "[probe-stall] PS-VALUES $(tr -d '\r' < "$L" | grep -ao "$VALRE" | tr '\n' ' ')"
if [ "$fail" = 0 ]; then echo "[probe-stall] ALL PASS"; else echo "[probe-stall] FAIL"; fi
exit "$fail"
