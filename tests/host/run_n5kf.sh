#!/bin/bash
# tests/host/run_n5kf.sh - N5-KDDS-WIDE fix, one arm (research/n5-kdds-fix.md §3,
# n5-entry.md §19; gates fixed before the first run).
#
#   relay + N5KF_NARROW narrow nodes (PKERNEL_NODE_ID 1..) + N5KF_WIDE wide
#   nodes (PKERNEL_N2C_TEST_WIDE0 257.., SWIM/drpc id 256..), synthetic zones
#   of 16 (PKERNEL_RTT_ZONE_SIZE, 200 ms across) = the narrow ones are one
#   region (coordinator 0), the wide ones regions of 16 (coordinators 256,
#   272, ...). Every node gets `stop now` (no sleep work). After the regions
#   settle: `kdds` on all (before), node 3 (id 2, not a coordinator) runs
#   `kdds n5pub 1 20` and the wide node id 260 (not a coordinator) runs
#   `kdds n5pub 21 20` at once, N5KF_WINDOW seconds after the first `kdds`
#   (before) `kdds` on all again (after), then `region`.
# Output file N5KF_OUT: one "node" line per node (i, id, class, coordinator,
#   pubs, wide = window deltas, kf_lo kf_hi kf_dup = totals) and "run" lines;
#   tests/host/n5kf_check.py judges two arms (K5, K6, K6w; K8, K9 of §20 from
#   the [n4] line of the same two `kdds`).
# Env: N5KF_KERNEL (built with -DN5_KDDS_TEST, required), N5KF_NARROW (16),
#      N5KF_WIDE (16), N5KF_PORT (7841), N5KF_WINDOW (60), N5KF_SETTLE (300),
#      N5KF_OUT (required), N5KF_LOGDIR (keep logs).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
KERNEL="${N5KF_KERNEL:?N5KF_KERNEL (a -DN5_KDDS_TEST kernel) is required}"
OUT="${N5KF_OUT:?N5KF_OUT is required}"
NM="${N5KF_NARROW:-16}"; NW="${N5KF_WIDE:-16}"; N=$((NM + NW))
PORT="${N5KF_PORT:-7841}"; WIN="${N5KF_WINDOW:-60}"; SETTLE="${N5KF_SETTLE:-300}"; ZS=16
[ "$NM" -ge 4 ] && [ "$NM" -le 16 ] || { echo "[n5kf] N5KF_NARROW must be 4..16"; exit 1; }
[ "$NW" -ge 16 ] && [ "$NW" -le 64 ] || { echo "[n5kf] N5KF_WIDE must be 16..64"; exit 1; }
[ -x "$KERNEL" ] || { echo "[n5kf] FATAL: no kernel at $KERNEL"; exit 1; }
RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
[ -x "$RELAY" ] || { echo "[n5kf] FATAL: no relay"; exit 1; }
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
export PKERNEL_RTT_ZONE_SIZE="$ZS" PKERNEL_RTT_ZONE_PENALTY=200
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_PFS_DIR PKERNEL_PFS_BACKEND PKERNEL_SUPERNODE \
      PKERNEL_NODE_SEED PKERNEL_NODE_WIDE PKERNEL_N2C_TEST_WIDE0 PKERNEL_REMOTE_EXPERTS
d=$(mktemp -d /tmp/n5kf.XXXXXX); PIDS=""
cleanup() {
    kill $PIDS 2>/dev/null; wait 2>/dev/null
    if [ -n "${N5KF_LOGDIR:-}" ]; then mkdir -p "$N5KF_LOGDIR"; cp "$d"/*.log "$N5KF_LOGDIR"/ 2>/dev/null; fi
    rm -rf "$d"
}
trap cleanup EXIT
note() { echo "[n5kf] $(date '+%H:%M:%S') $*"; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
all() { for i in $(seq 1 "$N"); do printf '%s\n' "$1" >&$((i + 10)); done; }

"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & PIDS="$!"
sleep 1
NODES=""; T0=$(date +%s); PUBW=0
for i in $(seq 1 "$N"); do
    mkfifo "$d/f$i"; mkdir -p "$d/p$i"
    if [ "$i" -le "$NM" ]; then
        id=$((i - 1)); cls=narrow
        env PKERNEL_NODE_ID="$i" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$d/p$i" PKERNEL_RELAY="127.0.0.1:$PORT" \
            "$KERNEL" < "$d/f$i" > "$d/l$i.log" 2>&1 &
    else
        nid=$((257 + i - NM - 1)); id=$((nid - 1)); cls=wide
        env PKERNEL_NODE_WIDE=1 PKERNEL_N2C_TEST_WIDE0="$nid" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$d/p$i" \
            PKERNEL_RELAY="127.0.0.1:$PORT" "$KERNEL" < "$d/f$i" > "$d/l$i.log" 2>&1 &
        [ "$id" = 260 ] && PUBW="$i"
    fi
    PIDS="$PIDS $!"
    NODES="$NODES $i:$id:$cls"
    eval "exec $((i + 10))<>\"\$d/f\$i\""
    sleep 0.2
    if [ $((i % 8)) = 0 ] || [ "$i" = "$N" ]; then
        for j in $(seq $(( (i - 1) / 8 * 8 + 1 )) "$i"); do
            wait_for "$d/l$j.log" 'mind_net_task up' 180 || note "node$j: mind_net_task not seen"
            printf 'stop now\n' >&$((j + 10))
        done
    fi
done
note "N=$N up in $(( $(date +%s) - T0 )) s (narrow $NM, wide $NW, wide publisher node$PUBW)"

t=0; ok=0
while [ "$t" -lt "$SETTLE" ]; do
    all region; sleep 5; t=$((t + 5))
    ok=$(python3 "$HERE/n5kf_check.py" --settled "$d" "$N" "$ZS")
    [ "$ok" = "$N" ] && break
done
note "regions: $ok of $N agree after ${t} s"
sleep 5

all kdds; sleep 2
TB=$(date +%s)
printf 'kdds n5pub 1 20\n' >&$((3 + 10))
printf 'kdds n5pub 21 20\n' >&$((PUBW + 10))
sleep "$WIN"
all kdds; sleep 3
all region; sleep 5
note "window $(( $(date +%s) - TB )) s"
REG=$(grep -aE "registered" "$d/relay.log" | grep -oE "node [0-9]+" | awk '{print $2}' | sort -un | wc -l)
python3 "$HERE/n5kf_check.py" --collect "$d" "$OUT" nodes="$NODES" N="$N" narrow="$NM" wide="$NW" \
    settled="$ok" registered="$REG" window="$WIN" pubn=3 pubw="$PUBW" gw=1 || exit 1
note "wrote $OUT"
