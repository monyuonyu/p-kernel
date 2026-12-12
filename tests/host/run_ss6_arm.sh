#!/bin/bash
# tests/host/run_ss6_arm.sh - SS6-ANY-MODEL: on a node with
# PKERNEL_REMOTE_EXPERTS=1 the SS-6 remote-expert gate opens only for the
# `ss6live` cert forward. Peers answer every request with their g_ss6live (the
# cert model), so a widened expert of any other model's forward (the resident
# baby: `student loss`, the DMN) came back computed with other weights.
#
#   relay + nodes 1,2,3, all PKERNEL_REMOTE_EXPERTS=1 (each builds the cert
#   model at boot), one region, `stop now` on each once it is up.
#   A1  node 1's requests sent (`ss6live count`) do not grow over a 30 s idle
#       window plus two `student loss` (the resident forward): 0 new requests
#       (-DSS6_NC_ANY_MODEL, the gate as before: red where a non-cert forward
#       asks)
#   A2  `ss6live` on node 1 still goes over the wire: wire_sent >= 1 and the
#       live hash = the single hash
#   A3  after the cert, one more `student loss` asks nobody (the arm was put
#       back; audit-283)
#   A0  all 3 alive at the end, no crash line
# Env: SS6A_CFLAGS (build flags; the script builds and cleans boot/linux*
#      unless SS6A_KERNEL names a binary), SS6A_PORT (7451), SS6A_LOGDIR.
# Output: "[ss6-arm] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
BUILT=0
if [ -n "${SS6A_KERNEL:-}" ]; then KERNEL="$SS6A_KERNEL"
else
    make -C "$BOOT" clean > /dev/null 2>&1
    make -C "$BOOT" -j2 EXTRA_CFLAGS="${SS6A_CFLAGS:-}" > /tmp/ss6_arm.build.log 2>&1 \
        || { echo "[ss6-arm] build FAIL"; tail -20 /tmp/ss6_arm.build.log; exit 1; }
    KERNEL="$BOOT/p-kernel"; BUILT=1
fi
[ -x "$KERNEL" ] || { echo "[ss6-arm] FATAL: no kernel at $KERNEL"; exit 1; }
RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
[ -x "$RELAY" ] || { echo "[ss6-arm] FATAL: no relay"; exit 1; }
PORT="${SS6A_PORT:-7451}"
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_PFS_DIR PKERNEL_PFS_BACKEND PKERNEL_SUPERNODE \
      PKERNEL_NODE_SEED PKERNEL_NODE_WIDE PKERNEL_N2C_TEST_WIDE0 PKERNEL_RTT_ZONE_SIZE PKERNEL_RTT_ZONE_PENALTY
export PKERNEL_REMOTE_EXPERTS=1
d=$(mktemp -d); PIDS=""
cleanup() {
    kill $PIDS 2>/dev/null; wait 2>/dev/null
    [ "$BUILT" = 1 ] && make -C "$BOOT" clean > /dev/null 2>&1
    if [ -n "${SS6A_LOGDIR:-}" ]; then mkdir -p "$SS6A_LOGDIR"; cp "$d"/*.log "$SS6A_LOGDIR"/ 2>/dev/null; fi
    rm -rf "$d"
}
trap cleanup EXIT
REDS=""
res() { echo "[ss6-arm] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
sent() { tr -d '\r' < "$d/l1.log" | grep -aoE 'count sent=[0-9]+' | tail -1 | cut -d= -f2; }
ncount() { tr -d '\r' < "$d/l1.log" | grep -ac 'count sent='; }

"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & PIDS="$!"
sleep 1
NPID=()
for i in 1 2 3; do
    mkfifo "$d/f$i"; mkdir -p "$d/p$i"
    env PKERNEL_NODE_ID="$i" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$d/p$i" PKERNEL_RELAY="127.0.0.1:$PORT" \
        "$KERNEL" < "$d/f$i" > "$d/l$i.log" 2>&1 &
    NPID[$i]=$!; PIDS="$PIDS $!"
    eval "exec $((i + 10))<>\"\$d/f\$i\""
done
up=0
for i in 1 2 3; do
    wait_for "$d/l$i.log" 'mind_net_task up' 120 && up=$((up + 1))
    printf 'stop now\n' >&$((i + 10))
done
for i in 1 2 3; do wait_for "$d/l$i.log" 'bound port 7378' 120 || echo "[ss6-arm] note: node$i never bound 7378"; done
sleep 10      # SWIM: degrade FULL on node 1

# A1: no request from a forward that is not the cert's
printf 'dist\nss6live count\n' >&11
n=0; while [ "$(ncount)" -lt 1 ] && [ "$n" -lt 60 ]; do sleep 0.5; n=$((n + 1)); done
S0=$(sent)
sleep 30
# `student loss` is a held-out eval of the resident baby (about 1-2 min in a
# busy container): wait for each result line, then count again
nl() { tr -d '\r' < "$d/l1.log" | grep -ac 'held-out loss'; }
for k in 1 2; do
    printf 'student loss\n' >&11
    n=0; while [ "$(nl)" -lt "$k" ] && [ "$n" -lt 600 ]; do sleep 0.5; n=$((n + 1)); done
done
printf 'ss6live count\n' >&11
n=0; while [ "$(ncount)" -lt 2 ] && [ "$n" -lt 120 ]; do sleep 0.5; n=$((n + 1)); done
S1=""; [ "$(ncount)" -ge 2 ] && S1=$(sent)
LOSS=$(nl)
if [ -n "$S0" ] && [ -n "$S1" ] && [ "$S1" = "$S0" ]; then
    res A1 PASS "requests sent $S0 -> $S1 over 30 s idle + 2 student loss ($LOSS loss lines)"
else
    res A1 FAIL "requests sent ${S0:-none} -> ${S1:-none} with no ss6live ($LOSS loss lines)"
fi

# A2: the cert still goes over the wire
printf 'ss6live\n' >&11
wait_for "$d/l1.log" 'live    logit-hash=' 300 || echo "[ss6-arm] note: no live line"
T=$(tr -d '\r' < "$d/l1.log")
SINGLE=$(echo "$T" | grep -oE 'single  logit-hash=[0-9a-f]+' | tail -1 | cut -d= -f2)
LIVE=$(echo "$T" | grep -oE 'live    logit-hash=[0-9a-f]+' | tail -1 | cut -d= -f2)
WS=$(echo "$T" | grep -aE 'live    logit-hash=' | tail -1 | grep -oE 'wire_sent=[0-9]+' | cut -d= -f2)
echo "[ss6-arm] note: $(echo "$T" | grep -aE 'live    logit-hash=' | tail -1)"
if [ -n "$SINGLE" ] && [ "$SINGLE" = "$LIVE" ] && [ "${WS:-0}" -ge 1 ]; then
    res A2 PASS "wire_sent $WS, live = single $SINGLE"
else
    res A2 FAIL "wire_sent ${WS:-none}, single ${SINGLE:-none} live ${LIVE:-none}"
fi

# A3 (audit-283): the arm is off again after the cert. A forgotten disarm
# leaves the shell task armed, and its next resident forward asks the peers.
printf 'ss6live count\n' >&11
n=0; while [ "$(ncount)" -lt 3 ] && [ "$n" -lt 120 ]; do sleep 0.5; n=$((n + 1)); done
S2=""; [ "$(ncount)" -ge 3 ] && S2=$(sent)
printf 'student loss\n' >&11
n=0; while [ "$(nl)" -lt 3 ] && [ "$n" -lt 600 ]; do sleep 0.5; n=$((n + 1)); done
printf 'ss6live count\n' >&11
n=0; while [ "$(ncount)" -lt 4 ] && [ "$n" -lt 120 ]; do sleep 0.5; n=$((n + 1)); done
S3=""; [ "$(ncount)" -ge 4 ] && S3=$(sent)
if [ -n "$S2" ] && [ -n "$S3" ] && [ "$S3" = "$S2" ] && [ "$(nl)" -ge 3 ]; then
    res A3 PASS "requests sent $S2 -> $S3 over a student loss after the cert"
else
    res A3 FAIL "requests sent ${S2:-none} -> ${S3:-none} over a student loss after the cert ($(nl) loss lines)"
fi

alive=0
for i in 1 2 3; do kill -0 "${NPID[$i]}" 2>/dev/null && alive=$((alive + 1)); done
CRASH=$(cat "$d"/l*.log | grep -acE 'SIGSEGV|Segmentation|signal 11|\*\*\* stack|abort')
if [ "$up" = 3 ] && [ "$alive" = 3 ] && [ "$CRASH" = 0 ]; then res A0 PASS "3 up, 3 alive, no crash"
else res A0 FAIL "up $up alive $alive crash lines $CRASH"; fi
for i in 1 2 3; do eval "exec $((i + 10))>&-"; done
if [ -z "$REDS" ]; then echo "[ss6-arm] ALL PASS"; exit 0; fi
echo "[ss6-arm] RED:$REDS"; exit 1
