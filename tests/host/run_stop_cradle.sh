#!/bin/bash
# tests/host/run_stop_cradle.sh — ROADMAP 0-14 S2 (swarm-stop.md "2c") and
# 2-1 (perm-stage.md): a stopped node takes no lesson from the cradle bridge
# either. Stage 2c stopped teaches from the network (mind/teach); the lesson
# bridge (cradle_net.c cradle_net_task -> cradle_poll_and_pull -> ingest) did
# not look at the stop: `perm` showed it as the one open L1 path of a stopped
# node with the net up. Written before the change: on master c2 is red.
#
# Three hosted nodes over a relay (the cradle_live layout): W (id 4, quorum),
# T (id 2, teacher by PKERNEL_TEACHER_CERT=1), S (id 3, PKERNEL_CRADLE_DIAG=1,
# no p-fs dir: no baby, the bridge still pulls and ingests).
#   c0 setup     S is stopped (`stop now`) and T emitted a lesson
#   c1 said      S said "[cradle] lesson bridge: stopped" (once per stop)
#   c2 not-taken S printed no "[cradle-diag] ingest len=" while stopped
#                (20 s after T's first emit, the bridge polls every 500 ms)
#   c3 after     after `stop resume` S ingests the lesson (the beacon was not
#                consumed while stopped)
# Falsifier: -DSWARM_STOP_NO_CRADLE_OBEY (the bridge ignores the stop) must
# turn c1 and c2 red.
# Output: "[stop-cradle] <check> PASS|FAIL", then ALL PASS (exit 0) or RED (1).
# Env: SCR_KERNEL (binary; default: build boot/linux*), SCR_PORT (default 7497).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${SCR_KERNEL:-$BOOT/p-kernel}"
if [ -z "${SCR_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[stop-cradle] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[stop-cradle] FATAL: no kernel at $KERNEL"; exit 1; }
[ -x "$ROOT/relay/relay" ] || make -C "$ROOT/relay" >/dev/null || exit 1
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_RTT_ZONE_SIZE PKERNEL_RTT_ZONE_PENALTY
PORT="${SCR_PORT:-7497}"
WORK="$(mktemp -d /tmp/scr.XXXXXX)"
REDS=""; RELAY=0; PW=0; PT=0; PS=0
res() { echo "[stop-cradle] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
cleanup() {
    for p in "$PW" "$PT" "$PS" "$RELAY"; do [ "$p" != 0 ] && kill -9 "$p" 2>/dev/null; done
    exec 7>&- 8>&- 9>&- 2>/dev/null; wait 2>/dev/null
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
"$ROOT/relay/relay" -p "$PORT" > "$WORK/relay.log" 2>&1 &
RELAY=$!
sleep 1
W="$WORK/w.log"; T="$WORK/t.log"; S="$WORK/s.log"
mkfifo "$WORK/fw" "$WORK/ft" "$WORK/fs"
env PKERNEL_NODE_ID=4 PKERNEL_AUTONET=1 PKERNEL_GALAXY=0 PKERNEL_RELAY="127.0.0.1:$PORT" \
    "$KERNEL" < "$WORK/fw" > "$W" 2>&1 &
PW=$!; exec 9<>"$WORK/fw"
env PKERNEL_NODE_ID=2 PKERNEL_AUTONET=1 PKERNEL_GALAXY=0 PKERNEL_TEACHER=1 PKERNEL_TEACHER_CERT=1 \
    PKERNEL_RELAY="127.0.0.1:$PORT" "$KERNEL" < "$WORK/ft" > "$T" 2>&1 &
PT=$!; exec 7<>"$WORK/ft"
env PKERNEL_NODE_ID=3 PKERNEL_AUTONET=1 PKERNEL_GALAXY=0 PKERNEL_CRADLE_DIAG=1 \
    PKERNEL_RELAY="127.0.0.1:$PORT" "$KERNEL" < "$WORK/fs" > "$S" 2>&1 &
PS=$!; exec 8<>"$WORK/fs"
wait_for "$S" 'mind_net_task up|cradle lesson-bridge' 90 || echo "[stop-cradle] note: S net not seen"
printf 'stop now\n' >&8
wait_for "$S" '^\[stop\] stopped 1 local 1' 30 || echo "[stop-cradle] note: S not stopped"
# T emits once it sees itself as the region teacher (retry, as run_cradle_live.sh)
sleep 14
i=0; emitted=0
while [ "$i" -lt 30 ]; do
    printf 'cradle emit-canon\n' >&7
    sleep 3
    if grep -aq 'lesson emitted' "$T"; then emitted=1; break; fi
    i=$((i + 1))
done
sleep 20
stopped=$(grep -ac '^\[stop\] stopped 1 local 1' "$S")
if [ "$emitted" = 1 ] && [ "$stopped" -ge 1 ]; then res c0-setup PASS "S stopped, T emitted after $i retries"
else res c0-setup FAIL "VOID: S stopped $stopped, T emitted $emitted"; fi
if grep -aq '\[cradle\] lesson bridge: stopped' "$S"; then res c1-said PASS
else res c1-said FAIL "no stop line from the bridge"; fi
ning=$(grep -ac '\[cradle-diag\] ingest len=' "$S")
nbeacon=$(grep -ac '\[cradle-diag\] poll: beacon=' "$S")
if [ "$ning" = 0 ]; then res c2-not-taken PASS "no ingest while stopped (beacon lines $nbeacon)"
else res c2-not-taken FAIL "$ning ingest line(s) while stopped"; fi
printf 'stop resume\n' >&8
if wait_for "$S" '\[cradle-diag\] ingest len=' 60; then res c3-after PASS "$(grep -a '\[cradle-diag\] ingest len=' "$S" | head -1 | tr -d '\r' | cut -c1-80)"
else res c3-after FAIL "no ingest within 60 s of the resume; last diag: $(grep -a '\[cradle-diag\]' "$S" | tail -1 | tr -d '\r' | cut -c1-80)"; fi
echo "[stop-cradle] logs: $WORK"
if [ -z "$REDS" ]; then echo "[stop-cradle] ALL PASS"; exit 0; fi
echo "[stop-cradle] RED:$REDS"; exit 1
