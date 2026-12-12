#!/bin/bash
# tests/host/run_stop_trickle.sh - N5-REDRIVE (30-module/swarm-stop.md "Trickle"): the
# signed stop's re-drive must not cost every node (N-1) messages every 2 s.
#
#   relay + N hosted nodes (STT_N, 8). Each gets the stop key K1 (seed 90) and
#   `stop now`; the signed stop (K1, epoch 7) is pasted into node 1.
#   T1  every node took the signed stop within 60 s (`stop`: signed 1)
#   T2  quiet: 20 s after T1, the re-drive sends of all nodes in a 48 s window
#       ("[stop] redrive sent" before and after) sum to at most N
#       (the flat re-drive sends 24 per node there)
#   T3  a late joiner (node N+1, the key only) takes the stop within 60 s
#   T0  all up, all alive, no crash
# Builds boot/linux* with -DSWARM_STOP_TEST_SIGN plus STT_CFLAGS unless
# STT_KERNEL names one. -DSWARM_STOP_NC_FLAT_REDRIVE: T2 red (the negative).
# Prints "[stop-trickle] Tn PASS|FAIL ..." and ALL PASS or FAILED: ...
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
N="${STT_N:-8}"; PORT="${STT_PORT:-7461}"; W=48
BUILT=0
if [ -n "${STT_KERNEL:-}" ]; then KERNEL="$STT_KERNEL"
else
    make -C "$BOOT" clean > /dev/null 2>&1
    make -C "$BOOT" -j2 EXTRA_CFLAGS="-DSWARM_STOP_TEST_SIGN ${STT_CFLAGS:-}" > /tmp/stop_trickle.build.log 2>&1 \
        || { echo "[stop-trickle] build FAIL"; tail -20 /tmp/stop_trickle.build.log; exit 1; }
    KERNEL="$BOOT/p-kernel"; BUILT=1
fi
[ -x "$KERNEL" ] || { echo "[stop-trickle] FATAL: no kernel at $KERNEL"; exit 1; }
RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
[ -x "$RELAY" ] || { echo "[stop-trickle] FATAL: no relay"; exit 1; }
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_PFS_DIR PKERNEL_PFS_BACKEND PKERNEL_SUPERNODE \
      PKERNEL_NODE_SEED PKERNEL_NODE_WIDE PKERNEL_N2C_TEST_WIDE0 PKERNEL_REMOTE_EXPERTS \
      PKERNEL_RTT_ZONE_SIZE PKERNEL_RTT_ZONE_PENALTY
d=$(mktemp -d /tmp/stt.XXXXXX); PIDS=""
cleanup() {
    kill $PIDS 2>/dev/null; wait 2>/dev/null
    [ "$BUILT" = 1 ] && make -C "$BOOT" clean > /dev/null 2>&1
    if [ -n "${STT_LOGDIR:-}" ]; then mkdir -p "$STT_LOGDIR"; cp "$d"/*.log "$STT_LOGDIR"/ 2>/dev/null; fi
    rm -rf "$d"
}
trap cleanup EXIT
REDS=""
res() { echo "[stop-trickle] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }

mkdir -p "$d/sign"
printf 'stop sign 1 7 90\nexit\n' \
    | timeout 120 env PKERNEL_NODE_ID=99 PKERNEL_PFS_DIR="$d/sign" "$KERNEL" 2>&1 | tr -d '\r' > "$d/sign.log"
K1=$(grep -a '^\[stop\] pk ' "$d/sign.log" | sed -n 1p | awk '{print $3}')
CMD=$(grep -a '^\[stop\] cmd ' "$d/sign.log" | sed -n 1p | awk '{print $3}')
if [ "${#K1}" != 64 ] || [ "${#CMD}" != 216 ]; then
    echo "[stop-trickle] FATAL: could not make the signed command (kernel built without -DSWARM_STOP_TEST_SIGN?)"; exit 1
fi

"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & PIDS="$!"
sleep 1
NPID=()
start() {
    mkfifo "$d/f$1"; mkdir -p "$d/p$1"
    env PKERNEL_NODE_ID="$1" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$d/p$1" PKERNEL_RELAY="127.0.0.1:$PORT" \
        "$KERNEL" < "$d/f$1" > "$d/l$1.log" 2>&1 &
    NPID[$1]=$!; PIDS="$PIDS $!"
    eval "exec $(($1 + 10))<>\"\$d/f$1\""
}
up=0
for i in $(seq 1 "$N"); do start "$i"; sleep 0.2; done
for i in $(seq 1 "$N"); do
    wait_for "$d/l$i.log" 'mind_net_task up' 180 && up=$((up + 1))
    printf 'stop now\nstop key %s\n' "$K1" >&$((i + 10))
done
sleep 20
printf 'stop in %s\n' "${CMD:0:72}" >&11; sleep 0.3
printf 'stop in %s\n' "${CMD:72:72}" >&11; sleep 0.3
printf 'stop in %s\n' "${CMD:144:72}" >&11; sleep 0.3
printf 'stop apply\n' >&11
took=0
for i in $(seq 2 "$N"); do wait_for "$d/l$i.log" '\[stop\] network command accepted' 60 && took=$((took + 1)); done
for i in $(seq 1 "$N"); do printf 'stop\n' >&$((i + 10)); done; sleep 2
signed=0
for i in $(seq 1 "$N"); do
    tr -d '\r' < "$d/l$i.log" | grep -a '\[stop\] stopped ' | tail -1 | grep -q 'signed 1' && signed=$((signed + 1))
done
if [ "$signed" = "$N" ]; then res T1 PASS "$N of $N took the signed stop ($took over the network)"
else res T1 FAIL "$signed of $N signed 1 ($took over the network)"; fi

sent_sum() {  # the last "[stop] redrive sent S" of every node, summed (or "none")
    local s=0 k=0
    for i in $(seq 1 "$N"); do
        v=$(tr -d '\r' < "$d/l$i.log" | grep -aoE '\[stop\] redrive sent [0-9]+' | tail -1 | awk '{print $4}')
        [ -n "$v" ] && { s=$((s + v)); k=$((k + 1)); }
    done
    [ "$k" = "$N" ] && echo "$s" || echo none
}
heard_sum() {
    local s=0
    for i in $(seq 1 "$N"); do
        v=$(tr -d '\r' < "$d/l$i.log" | grep -aoE 'redrive sent [0-9]+ heard [0-9]+' | tail -1 | awk '{print $5}')
        s=$((s + ${v:-0}))
    done
    echo "$s"
}
sleep 20
for i in $(seq 1 "$N"); do printf 'stop\n' >&$((i + 10)); done; sleep 2
A=$(sent_sum); HA=$(heard_sum)
sleep "$W"
for i in $(seq 1 "$N"); do printf 'stop\n' >&$((i + 10)); done; sleep 2
B=$(sent_sum); HB=$(heard_sum)
if [ "$A" = none ] || [ "$B" = none ]; then
    res T2 FAIL "not every node prints \"[stop] redrive sent\" (unmeasurable)"
elif [ $((B - A)) -le "$N" ]; then
    res T2 PASS "re-drive sends in ${W} s: $((B - A)) (<= $N), heard $((HB - HA))"
else
    res T2 FAIL "re-drive sends in ${W} s: $((B - A)) (> $N), heard $((HB - HA))"
fi

L=$((N + 1))
start "$L"
okl=0
if wait_for "$d/l$L.log" 'mind_net_task up' 180; then
    up=$((up + 1))
    printf 'stop key %s\n' "$K1" >&$((L + 10))
    wait_for "$d/l$L.log" '\[stop\] network command accepted' 60 && okl=1
fi
if [ "$okl" = 1 ]; then res T3 PASS "the late joiner took the stop"
else res T3 FAIL "the late joiner did not take the stop in 60 s"; fi

alive=0
for i in $(seq 1 "$L"); do kill -0 "${NPID[$i]}" 2>/dev/null && alive=$((alive + 1)); done
CRASH=$(cat "$d"/l*.log | grep -acE 'SIGSEGV|Segmentation|signal 11|\*\*\* stack|abort')
if [ "$up" = "$L" ] && [ "$alive" = "$L" ] && [ "$CRASH" = 0 ]; then res T0 PASS "$L up, $L alive, no crash"
else res T0 FAIL "up $up alive $alive crash lines $CRASH"; fi

for i in $(seq 1 "$L"); do printf 'exit\n' >&$((i + 10)); done
if [ -z "$REDS" ]; then echo "[stop-trickle] ALL PASS"; exit 0; fi
echo "[stop-trickle] FAILED:$REDS"; exit 1
