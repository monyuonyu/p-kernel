#!/bin/bash
# ---------------------------------------------------------------------------
# run_dmn_netstall.sh — [dmn-netstall] gap-ledger DMN-NETSTALL
#
# On a persistent hosted node a resident baby (the native student) is born,
# and the DMN's rest-time distill (student_dmn_consolidate) runs its passes
# back to back. While it runs the hosted net_task does not poll: RTTs to
# peers grow past the region tau (12-11, diag/wrtt-net-gap: gap 141 vs 6).
#
# One node, its own relay, PKERNEL_PFS_DIR (the baby) and PKERNEL_WRTT_TRACE=1
# (net_task prints "[wrtt] gap ms=G" when two polls are > 100 ms apart).
# The node is left idle so the DMN rests and distills; at the end
# `cradle probe-canon` prints the lifetime pass count (triples=).
#   g1 after the first "[dmn] -> IDLE", net_task gaps > 100 ms: <= NS_MAX (1)
#   g2 the largest such gap <= NS_TAU (250 ms, the region tau)
#   g3 the baby was trained: triples >= NS_MIN_TRIPLES (4) — without it a
#      quiet net_task proves nothing (-DST_DMN_INTERVAL=1 turns the distill
#      off: g1 g2 green, g3 red)
# Env: NS_KERNEL (binary), NS_SECS (idle seconds, 60), NS_LOGDIR, NS_PORT.
# ---------------------------------------------------------------------------
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
KERNEL="${NS_KERNEL:-$ROOT/boot/linux_x86_64/p-kernel}"
[ -x "$KERNEL" ] || make -C "$ROOT/boot/linux_x86_64" >/dev/null || exit 1
RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
[ -x "$RELAY" ] || { echo "[dmn-netstall] FATAL: no relay"; exit 1; }
PORT="${NS_PORT:-7781}"
SECS="${NS_SECS:-60}"
NS_MAX="${NS_MAX:-1}"; NS_TAU="${NS_TAU:-250}"; NS_MIN_TRIPLES="${NS_MIN_TRIPLES:-4}"
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_PFS_BACKEND PKERNEL_SUPERNODE \
      PKERNEL_NODE_SEED PKERNEL_NODE_WIDE PKERNEL_N2C_TEST_WIDE0
d=$(mktemp -d); PIDS=""
trap 'kill $PIDS 2>/dev/null; rm -rf "$d"' EXIT
LOGDIR="${NS_LOGDIR:-$d}"; mkdir -p "$LOGDIR"
L="$LOGDIR/netstall.log"

"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & PIDS="$!"
sleep 1
mkdir -p "$d/pfs"
{ sleep "$SECS"; echo "echo NS-MARK-PROBE"; sleep 1; echo "cradle probe-canon"; sleep 15; echo "exit"; } |
  timeout $((SECS + 60)) env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$d/pfs" PKERNEL_WRTT_TRACE=1 \
      PKERNEL_AUTONET=1 PKERNEL_RELAY="127.0.0.1:$PORT" "$KERNEL" > "$L" 2>&1

fail=0
res() { echo "[dmn-netstall] $1 $2 $3"; [ "$2" = PASS ] || fail=1; }
# gaps after the first IDLE (the boot gap before it is not the DMN's) and
# before the mark (the probe itself runs the held-out windows in one go)
gaps=$(tr -d '\r' < "$L" | awk '/NS-MARK-PROBE/ { stop = 1 } /\[dmn\] -> IDLE/ { idle = 1 } idle && !stop && /\[wrtt\] gap ms=/ { sub(/.*gap ms=/, ""); sub(/ .*/, ""); print }')
n=$(echo "$gaps" | grep -c '[0-9]')
mx=$(echo "$gaps" | sort -n | tail -1); mx=${mx:-0}
idle=$(grep -ac '\[dmn\] -> IDLE' "$L")
tri=$(tr -d '\r' < "$L" | grep -ao 'triples=[0-9]*' | tail -1 | cut -d= -f2); tri=${tri:-0}
[ "$idle" -ge 1 ] || res g0-idle FAIL "the DMN never went IDLE"
grep -aq "NS-MARK-PROBE" "$L" || res g0-mark FAIL "no NS-MARK-PROBE in the log (the shell did not echo)"
[ "$n" -le "$NS_MAX" ] && res g1-gaps PASS "$n gap(s) > 100 ms after IDLE (max $NS_MAX)" \
    || res g1-gaps FAIL "$n gap(s) > 100 ms after IDLE (max $NS_MAX): $(echo $gaps | head -c 200)"
[ "$mx" -le "$NS_TAU" ] && res g2-longest PASS "longest $mx ms (tau $NS_TAU)" \
    || res g2-longest FAIL "longest $mx ms (tau $NS_TAU)"
[ "$tri" -ge "$NS_MIN_TRIPLES" ] && res g3-trained PASS "the baby got $tri pass(es)" \
    || res g3-trained FAIL "the baby got $tri pass(es) (want >= $NS_MIN_TRIPLES): nothing was distilled"
if [ "$fail" = 0 ]; then echo "[dmn-netstall] ALL PASS"; else echo "[dmn-netstall] FAIL"; fi
exit "$fail"
