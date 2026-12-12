#!/bin/bash
# tests/host/run_ss6_lazy.sh - N5-SS6MEM (research/n5-entry.md §6 ①): a node
# that did not opt in (no PKERNEL_REMOTE_EXPERTS) holds no SS-6 cert model
# (g_ss6live, 30.5 MB) until a remote-expert request reaches it; the request
# wakes its responder task, which builds the model; until then the request is
# refused ABSENT and the requester recomputes locally (honest degraded, the
# same hash).
#
#   relay + nodes 2,3,4 (no env) first, alone: no node can ask them anything.
#   Then node 1 (requester) and node 5, both PKERNEL_REMOTE_EXPERTS=1 (node 5
#   builds at boot as before). One region (no zones), `stop now` on every node.
#   (An opted-in node's own resident baby forward also opens the SS-6 gate and
#   asks peers - seen 12-12: the lazy nodes built right after node 5 came up -
#   so L1 is measured before any opted-in node exists.)
#   L1  with only nodes 2,3,4 up: their median Pss is at least 20 MB below
#       node 5's once it is up (master builds on every node: red)
#   L2  node 1 runs `ss6live` twice, 20 s apart: the 2nd live line has
#       wire_sent >= 1 and fallback=0 and both live hashes equal the single
#       hash (-DSS6_NC_NEVER_BUILD: a lazy node never builds => fallback > 0, red)
#   L3  nodes 2,3,4 built after the request: their Pss rose by >= 20 MB
#   L0  all 5 alive at the end, no crash line
# Env: SS6Z_CFLAGS (build flags; the script builds and cleans boot/linux*
#      unless SS6Z_KERNEL names a binary), SS6Z_PORT (7431), SS6Z_LOGDIR.
# Output: "[ss6-lazy] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
BUILT=0
if [ -n "${SS6Z_KERNEL:-}" ]; then KERNEL="$SS6Z_KERNEL"
else
    make -C "$BOOT" clean > /dev/null 2>&1
    make -C "$BOOT" -j2 EXTRA_CFLAGS="${SS6Z_CFLAGS:-}" > /tmp/ss6_lazy.build.log 2>&1 \
        || { echo "[ss6-lazy] build FAIL"; tail -20 /tmp/ss6_lazy.build.log; exit 1; }
    KERNEL="$BOOT/p-kernel"; BUILT=1
fi
[ -x "$KERNEL" ] || { echo "[ss6-lazy] FATAL: no kernel at $KERNEL"; exit 1; }
RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
[ -x "$RELAY" ] || { echo "[ss6-lazy] FATAL: no relay"; exit 1; }
PORT="${SS6Z_PORT:-7431}"
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_PFS_DIR PKERNEL_PFS_BACKEND PKERNEL_SUPERNODE \
      PKERNEL_NODE_SEED PKERNEL_NODE_WIDE PKERNEL_N2C_TEST_WIDE0 PKERNEL_RTT_ZONE_SIZE PKERNEL_RTT_ZONE_PENALTY \
      PKERNEL_REMOTE_EXPERTS
d=$(mktemp -d); PIDS=""
cleanup() {
    kill $PIDS 2>/dev/null; wait 2>/dev/null
    [ "$BUILT" = 1 ] && make -C "$BOOT" clean > /dev/null 2>&1
    if [ -n "${SS6Z_LOGDIR:-}" ]; then mkdir -p "$SS6Z_LOGDIR"; cp "$d"/*.log "$SS6Z_LOGDIR"/ 2>/dev/null; fi
    rm -rf "$d"
}
trap cleanup EXIT
REDS=""
res() { echo "[ss6-lazy] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
pss() { awk '/^Pss:/{print $2}' "/proc/$1/smaps_rollup" 2>/dev/null || echo 0; }
med3() { printf '%s\n' "$@" | sort -n | sed -n 2p; }

"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & PIDS="$!"
sleep 1
NPID=()
start() {  # <i> <env assignment>
    mkfifo "$d/f$1"; mkdir -p "$d/p$1"
    env "$2" PKERNEL_NODE_ID="$1" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$d/p$1" PKERNEL_RELAY="127.0.0.1:$PORT" \
        "$KERNEL" < "$d/f$1" > "$d/l$1.log" 2>&1 &
    NPID[$1]=$!; PIDS="$PIDS $!"
    eval "exec $(($1 + 10))<>\"\$d/f$1\""
}
up=0
for i in 2 3 4; do start "$i" PKERNEL_SS6Z_NONE=1; done
for i in 2 3 4; do
    wait_for "$d/l$i.log" 'mind_net_task up' 120 && up=$((up + 1))
    printf 'stop now\n' >&$((i + 10))
done
for i in 2 3 4; do wait_for "$d/l$i.log" 'bound port 7378' 120 || echo "[ss6-lazy] note: node$i never bound 7378"; done
sleep 10
P2=$(pss "${NPID[2]}"); P3=$(pss "${NPID[3]}"); P4=$(pss "${NPID[4]}")
EARLY=$(grep -al 'model built on the first request' "$d"/l[234].log | wc -l)

for i in 1 5; do start "$i" PKERNEL_REMOTE_EXPERTS=1; done
for i in 1 5; do
    wait_for "$d/l$i.log" 'mind_net_task up' 120 && up=$((up + 1))
    printf 'stop now\n' >&$((i + 10))
done
for i in 1 5; do wait_for "$d/l$i.log" 'bound port 7378' 120 || echo "[ss6-lazy] note: node$i never bound 7378"; done
sleep 15     # SWIM: degrade FULL on node 1; the eager build of node 5 is done (bound after build)
P5=$(pss "${NPID[5]}")

# L1: nodes 2,3,4 measured while no opted-in node existed
M=$(med3 "$P2" "$P3" "$P4")
if [ "$EARLY" = 0 ] && [ "$M" -gt 0 ] && [ "$P5" -gt 0 ] && [ "$M" -le $((P5 - 20480)) ]; then
    res L1 PASS "no-env median Pss $M kB, opted-in $P5 kB (nodes 2,3,4: $P2 $P3 $P4)"
else
    res L1 FAIL "no-env median Pss $M kB not 20 MB below opted-in $P5 kB (nodes 2,3,4: $P2 $P3 $P4; built before any opted-in node: $EARLY)"
fi

# L2: two ss6live on node 1
printf 'dist\nss6live\n' >&11
wait_for "$d/l1.log" 'live    logit-hash=' 120 || echo "[ss6-lazy] note: 1st live line not seen"
sleep 20
printf 'ss6live\n' >&11
n=0; while [ "$(grep -ac 'live    logit-hash=' "$d/l1.log")" -lt 2 ] && [ "$n" -lt 240 ]; do sleep 0.5; n=$((n + 1)); done
L1T=$(tr -d '\r' < "$d/l1.log")
SINGLE=$(echo "$L1T" | grep -oE 'single  logit-hash=[0-9a-f]+' | cut -d= -f2 | sort -u | tr '\n' ' ')
LIVES=$(echo "$L1T" | grep -oE 'live    logit-hash=[0-9a-f]+' | cut -d= -f2 | sort -u | tr '\n' ' ')
LAST=$(echo "$L1T" | grep -aE 'live    logit-hash=' | tail -1)
FIRST=$(echo "$L1T" | grep -aE 'live    logit-hash=' | head -1)
FB=$(echo "$LAST" | grep -oE 'fallback=[0-9]+' | cut -d= -f2)
WS=$(echo "$LAST" | grep -oE 'wire_sent=[0-9]+' | cut -d= -f2)
echo "[ss6-lazy] note 1st: ${FIRST#*logit-hash=}"
echo "[ss6-lazy] note 2nd: ${LAST#*logit-hash=}"
if [ -n "$SINGLE" ] && [ "$SINGLE" = "$LIVES" ] && [ "$(echo "$SINGLE" | wc -w)" = 1 ] \
   && [ "${WS:-0}" -ge 1 ] && [ "${FB:-1}" = 0 ]; then
    res L2 PASS "2nd live: wire_sent $WS fallback 0, every hash = single ${SINGLE% }"
else
    res L2 FAIL "2nd live: wire_sent ${WS:-none} fallback ${FB:-none}; single [${SINGLE% }] live [${LIVES% }]"
fi

# L3: the lazy nodes built after the request
Q2=$(pss "${NPID[2]}"); Q3=$(pss "${NPID[3]}"); Q4=$(pss "${NPID[4]}")
grew=0
[ "$Q2" -ge $((P2 + 20480)) ] && grew=$((grew + 1))
[ "$Q3" -ge $((P3 + 20480)) ] && grew=$((grew + 1))
[ "$Q4" -ge $((P4 + 20480)) ] && grew=$((grew + 1))
BUILTN=$(grep -al '\[ss6-live\] model built on the first request' "$d"/l[234].log | wc -l)
if [ "$grew" -ge 1 ] && [ "$BUILTN" = "$grew" ]; then
    res L3 PASS "$grew of 3 lazy nodes built after the request (Pss $P2->$Q2 $P3->$Q3 $P4->$Q4)"
else
    res L3 FAIL "grew $grew, built lines $BUILTN (Pss $P2->$Q2 $P3->$Q3 $P4->$Q4)"
fi

alive=0
for i in 1 2 3 4 5; do kill -0 "${NPID[$i]}" 2>/dev/null && alive=$((alive + 1)); done
CRASH=$(cat "$d"/l*.log | grep -acE 'SIGSEGV|Segmentation|signal 11|\*\*\* stack|abort')
if [ "$up" = 5 ] && [ "$alive" = 5 ] && [ "$CRASH" = 0 ]; then res L0 PASS "5 up, 5 alive, no crash"
else res L0 FAIL "up $up alive $alive crash lines $CRASH"; fi
for i in 1 2 3 4 5; do eval "exec $((i + 10))>&-"; done
if [ -z "$REDS" ]; then echo "[ss6-lazy] ALL PASS"; exit 0; fi
echo "[ss6-lazy] RED:$REDS"; exit 1
