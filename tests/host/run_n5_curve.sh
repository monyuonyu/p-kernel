#!/bin/bash
# tests/host/run_n5_curve.sh - ROADMAP N5: one node's cost against N, one run
# (one N, one rep) = two records, S0 and S1. Design and gates fixed before the
# first measurement: docs/architecture/30-module/research/n5-entry.md §3, §4.
#
#   relay (quiet) + N hosted nodes. Nodes 1..min(N, NARROW_MAX) are narrow
#   (PKERNEL_NODE_ID=i), the rest wide (PKERNEL_NODE_WIDE=1, id 257+k through
#   PKERNEL_N2C_TEST_WIDE0, each with its own PKERNEL_PFS_DIR).
#   PKERNEL_RTT_ZONE_SIZE=ZONE, penalty 200 ms: regions of ZONE nodes and only
#   N moves. Every node gets the stop key K1 (seed 90) and `stop now` (no sleep
#   work) once it is up.
#   S0  a WINDOW-second window after the regions settle
#   S1  the signed stop (K1, epoch 7) pasted into node 3, then the window
#       (every node that took it re-drives GLOBAL every 2 s, swarm_stop.c)
#   Per node and window: `rx` at both ends ([net-io], counted on the node),
#   CPU ticks, Pss; then `stop`, `nodes` and `region` for V4. tests/host/
#   n5_collect.py writes the records, n5_curve_check.py judges a directory.
# Builds boot/linux* with -DSWARM_STOP_TEST_SIGN plus N5_CFLAGS (and cleans it
# afterwards) unless N5_KERNEL names a binary built with that flag.
# Env: N5_N (64, 2..256), N5_REP (1), N5_ZONE (32), N5_NARROW_MAX (64),
#      N5_WINDOW (60 s), N5_SETTLE_MAX (300 s), N5_PORT (7801), N5_OUT (records
#      dir, required), N5_LOGDIR (keep logs), N5_KERNEL, N5_CFLAGS,
#      N5_NOSTOP=1 (do not paste the stop: S1 V4 red, a negative control),
#      N5_KDDS=1 (N5-KDDS-WIDE, n5-entry.md §18: build with -DN5_KDDS_TEST,
#      `kdds` after each `rx`, node lines with kdtx kdpub kdwide),
#      N5_LATE=1 (N5-SWIM-WIDE C4, research/n5-swim-c.md §3: after S1 one more
#      wide node; seconds from its `[swim] SWIM ready` until all N logs say
#      `[swim] wide node <id - 1> discovered`, 1 s steps, 60 s at most, into
#      late-N<N>-<rep>.txt; needs N > N5_NARROW_MAX).
# Output: "[n5] ..." progress, the two run lines; exit 0 when both records
# were written (the verdict is n5_curve_check.py's), 1 otherwise.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
N="${N5_N:-64}"; REP="${N5_REP:-1}"; ZS="${N5_ZONE:-32}"; NM="${N5_NARROW_MAX:-64}"
WIN="${N5_WINDOW:-60}"; SETTLE="${N5_SETTLE_MAX:-300}"; PORT="${N5_PORT:-7801}"
OUT="${N5_OUT:?N5_OUT (records dir) is required}"
[ "$N" -ge 2 ] && [ "$N" -le 256 ] || { echo "[n5] N5_N must be 2..256"; exit 1; }
[ "$NM" -ge 1 ] && [ "$NM" -le 64 ] || { echo "[n5] N5_NARROW_MAX must be 1..64"; exit 1; }
mkdir -p "$OUT"
BUILT=0
if [ -n "${N5_KERNEL:-}" ]; then KERNEL="$N5_KERNEL"
else
    make -C "$BOOT" clean > /dev/null 2>&1
    KDF=""; [ "${N5_KDDS:-0}" = 1 ] && KDF="-DN5_KDDS_TEST"
    make -C "$BOOT" -j2 EXTRA_CFLAGS="-DSWARM_STOP_TEST_SIGN $KDF ${N5_CFLAGS:-}" > /tmp/n5_curve.build.log 2>&1 \
        || { echo "[n5] build FAIL"; tail -20 /tmp/n5_curve.build.log; exit 1; }
    KERNEL="$BOOT/p-kernel"; BUILT=1
fi
[ -x "$KERNEL" ] || { echo "[n5] FATAL: no kernel at $KERNEL"; exit 1; }
RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
[ -x "$RELAY" ] || { echo "[n5] FATAL: no relay"; exit 1; }
COL="$HERE/n5_collect.py"
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
export PKERNEL_RTT_ZONE_SIZE="$ZS" PKERNEL_RTT_ZONE_PENALTY=200
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_PFS_DIR PKERNEL_PFS_BACKEND PKERNEL_SUPERNODE \
      PKERNEL_NODE_SEED PKERNEL_NODE_WIDE PKERNEL_N2C_TEST_WIDE0 PKERNEL_REMOTE_EXPERTS
d=$(mktemp -d /tmp/n5c.XXXXXX); PIDS=""
cleanup() {
    kill $PIDS 2>/dev/null; wait 2>/dev/null
    [ "$BUILT" = 1 ] && make -C "$BOOT" clean > /dev/null 2>&1
    if [ -n "${N5_LOGDIR:-}" ]; then mkdir -p "$N5_LOGDIR"; cp "$d"/*.log "$N5_LOGDIR"/ 2>/dev/null; fi
    rm -rf "$d"
}
trap cleanup EXIT
note() { echo "[n5] $(date '+%H:%M:%S') $*"; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
all() { for i in $(seq 1 "$N"); do printf '%s\n' "$1" >&$((i + 10)); done; }

# the signed stop (a throwaway node, no network): K1 = seed 90, epoch 7
mkdir -p "$d/sign"
printf 'stop sign 1 7 90\nexit\n' \
    | timeout 120 env PKERNEL_NODE_ID=99 PKERNEL_PFS_DIR="$d/sign" "$KERNEL" 2>&1 | tr -d '\r' > "$d/sign.log"
K1=$(grep -a '^\[stop\] pk ' "$d/sign.log" | sed -n 1p | awk '{print $3}')
CMD=$(grep -a '^\[stop\] cmd ' "$d/sign.log" | sed -n 1p | awk '{print $3}')
if [ "${#K1}" != 64 ] || [ "${#CMD}" != 216 ]; then
    echo "[n5] FATAL: could not make the signed command (kernel built without -DSWARM_STOP_TEST_SIGN?)"; exit 1
fi

"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & PIDS="$!"
sleep 1
NODES=""; NPID=()
T0=$(date +%s)
for i in $(seq 1 "$N"); do
    mkfifo "$d/f$i"; mkdir -p "$d/p$i"
    if [ "$i" -le "$NM" ]; then
        nid="$i"; cls=narrow
        env PKERNEL_NODE_ID="$i" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$d/p$i" PKERNEL_RELAY="127.0.0.1:$PORT" \
            "$KERNEL" < "$d/f$i" > "$d/l$i.log" 2>&1 &
    else
        nid=$((257 + i - NM - 1)); cls=wide
        env PKERNEL_NODE_WIDE=1 PKERNEL_N2C_TEST_WIDE0="$nid" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$d/p$i" \
            PKERNEL_RELAY="127.0.0.1:$PORT" "$KERNEL" < "$d/f$i" > "$d/l$i.log" 2>&1 &
    fi
    NPID[$i]=$!; PIDS="$PIDS $!"
    NODES="$NODES${NODES:+,}$i:$nid:$cls:$!"
    eval "exec $((i + 10))<>\"\$d/f\$i\""
    sleep 0.2
    # boot in batches of 8 so a slow box does not time the first ones out
    if [ $((i % 8)) = 0 ] || [ "$i" = "$N" ]; then
        for j in $(seq $(( (i - 1) / 8 * 8 + 1 )) "$i"); do
            wait_for "$d/l$j.log" 'mind_net_task up' 180 || note "node$j: mind_net_task not seen"
            printf 'stop now\nstop key %s\n' "$K1" >&$((j + 10))
        done
    fi
done
note "N=$N up in $(( $(date +%s) - T0 )) s (narrow $(( N < NM ? N : NM )), wide $(( N > NM ? N - NM : 0 )))"

# settle: every node's last region agrees with the others naming it, size 2..ZS
settled() {
    python3 - "$d" "$N" "$ZS" <<'PY'
import re, sys
d, n, zs = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
reg = {}
for i in range(1, n + 1):
    t = open('%s/l%d.log' % (d, i), 'rb').read().decode('latin-1').replace('\r', '')
    m = re.findall(r'\[region\] id=(\d+).*?size=(\d+)', t)
    if m:
        reg[i] = (m[-1][0], int(m[-1][1]))
cnt = {}
for c, s in reg.values():
    cnt[c] = cnt.get(c, 0) + 1
print(sum(1 for c, s in reg.values() if cnt[c] == s and 2 <= s <= zs))
PY
}
t=0; ok=0
while [ "$t" -lt "$SETTLE" ]; do
    all region; sleep 5; t=$((t + 5))
    ok=$(settled)
    [ "$ok" = "$N" ] && break
done
note "regions: $ok of $N agree after ${t} s"

REG=$(grep -aE "registered" "$d/relay.log" | grep -oE "node [0-9]+" | awk '{print $2}' | sort -un | wc -l)
KD=""; [ "${N5_KDDS:-0}" = 1 ] && KD="kdds=1"
window() {  # <scen>
    all rx; [ -n "$KD" ] && all kdds; sleep 2
    python3 "$COL" snap "$d/snap" $(for i in $(seq 1 "$N"); do echo "${NPID[$i]}"; done)
    sleep "$WIN"
    all rx; [ -n "$KD" ] && all kdds; sleep 2
    all stop; all nodes; all region; sleep 5
    TCP=$(cat "$d"/l*.log | grep -ac "adopted relay-tcp")
    python3 "$COL" rec "$d/snap" "$d" "$OUT/run-N$N-$1-$REP.txt" N="$N" scen="$1" rep="$REP" window="$WIN" \
        narrow_max="$NM" zone="$ZS" registered="$REG" relay_tcp="$TCP" nodes="$NODES" $KD || return 1
}
window S0 || exit 1

if [ "${N5_NOSTOP:-0}" != 1 ]; then
    FD=$((3 + 10))
    printf 'stop in %s\n' "${CMD:0:72}" >&$FD; sleep 0.3
    printf 'stop in %s\n' "${CMD:72:72}" >&$FD; sleep 0.3
    printf 'stop in %s\n' "${CMD:144:72}" >&$FD; sleep 0.3
    printf 'stop apply\n' >&$FD
    got=0; t=0
    while [ "$t" -lt 120 ]; do      # one 60 s deadline for all nodes
        got=$(grep -alE '\[stop\] network command accepted' "$d"/l*.log | wc -l)
        [ "$got" -ge $((N - 1)) ] && break
        sleep 0.5; t=$((t + 1))
    done
    note "stop accepted by $got of $((N - 1)) after $((t / 2)) s"
else
    note "N5_NOSTOP=1: no stop pasted (negative control)"
fi
sleep 6
window S1 || exit 1
if [ "${N5_LATE:-0}" = 1 ] && [ "$N" -gt "$NM" ]; then
    # lid: the env/relay id; SWIM and drpc name the node lid - 1, as node i is i - 1
    # (a narrow PKERNEL_NODE_ID=1 is SWIM node 0; the wide 257 is `wide node 256`)
    L=$((N + 1)); lid=$((257 + L - NM - 1)); sid=$((lid - 1))
    mkfifo "$d/f$L"; mkdir -p "$d/p$L"
    env PKERNEL_NODE_WIDE=1 PKERNEL_N2C_TEST_WIDE0="$lid" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$d/p$L" \
        PKERNEL_RELAY="127.0.0.1:$PORT" "$KERNEL" < "$d/f$L" > "$d/l$L.log" 2>&1 &
    PIDS="$PIDS $!"
    eval "exec $((L + 10))<>\"\$d/f\$L\""
    # from its SWIM start: its first beacon goes right after (mind_net_task comes later:
    # the 6-node try read 0 s from there, f5fb0cc1)
    if wait_for "$d/l$L.log" 'SWIM ready' 180; then
        T1=$(date +%s); got=0
        LOGS=$(for i in $(seq 1 "$N"); do echo "$d/l$i.log"; done)
        while :; do
            got=$(grep -alF "[swim] wide node $sid discovered" $LOGS | wc -l)
            el=$(( $(date +%s) - T1 ))
            [ "$got" -ge "$N" ] || [ "$el" -ge 60 ] && break
            sleep 1
        done
        note "late wide node $lid (SWIM $sid) known by $got of $N after $el s"
        echo "late N=$N rep=$REP id=$lid swim=$sid known=$got of=$N secs=$el" > "$OUT/late-N$N-$REP.txt"
    else
        note "late wide node $lid: SWIM ready not seen"
        echo "late N=$N rep=$REP id=$lid swim=$sid known=0 of=$N secs=none" > "$OUT/late-N$N-$REP.txt"
    fi
    eval "exec $((L + 10))>&-"
fi
for i in $(seq 1 "$N"); do eval "exec $((i + 10))>&-"; done
exit 0
