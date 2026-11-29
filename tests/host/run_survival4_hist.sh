#!/bin/bash
# tests/host/run_survival4_hist.sh — ROADMAP 1-7, the third slice: a record
# that came as history (mind/hist, "heard as history from node X") survives
# kill -9 of the node that heard it (S2 x S3 x S4; research/survival-4.md §4:
# the last path the second slice named). A hole test like run_survival4_net.sh:
# mhi_recv adds through mc_add -> mc_persist, so it is expected green on
# master; it fixes the path so a later change cannot drop it silently.
#
# Three nodes and a relay. Life 1: A (id 1) teaches sky blue; once B (id 2)
# has it, B teaches sky green; A takes green as a remote REVISE (both keep a
# record they saw themselves). Then C (id 3) starts on its own dir, gets sky
# green and, as it holds the winner, hears A's or B's record on mind/hist.
# C is killed with -9. Life 2: C alone on its dir (no relay), `mind conflicts`.
#   H1 heard    life 1 of C: `mind conflicts` lists blue superseded by green,
#               heard as history from node <A or B> (the precondition)
#   H2 survives life 2 of C: the same record, still "heard as history from"
#               the same node
# Negative controls: -DMC_NC_NOPERSIST -> H2 red (H1 green);
# -DMH_HIST_IGNORE -> H1 red (nothing heard).
# Output: "[surv4h] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
# Env: SV4H_PORT (default 7595), SV4H_KERNEL (binary).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${SV4H_KERNEL:-$BOOT/p-kernel}"
if [ -z "${SV4H_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[surv4h] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[surv4h] FATAL: no kernel at $KERNEL"; exit 1; }
[ -x "$ROOT/relay/relay" ] || make -C "$ROOT/relay" >/dev/null || exit 1
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
PORT="${SV4H_PORT:-7595}"
GPA=$((PORT + 300)); GPB=$((PORT + 301)); GPC=$((PORT + 302))
WORK="$(mktemp -d /tmp/surv4h.XXXXXX)"
REDS=""; RELAY=0; A=0; B=0; C=0; GREEN=0
res() { echo "[surv4h] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
cleanup() {
    for p in "$A" "$B" "$C" "$RELAY"; do [ "$p" != 0 ] && kill -9 "$p" 2>/dev/null; done
    exec 7>&- 8>&- 9>&- 2>/dev/null; wait 2>/dev/null
    [ "$GREEN" = 1 ] && rm -rf "$WORK"/da "$WORK"/db "$WORK"/dc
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
RH='conflict key [0-9]+ "sky": "blue" .*superseded by "green".*heard as history from node [0-9]+'

echo "[surv4h] kernel=$KERNEL logs=$WORK"
"$ROOT/relay/relay" -p "$PORT" > "$WORK/relay.log" 2>&1 & RELAY=$!
sleep 1
AL="$WORK/a1.log"; BL="$WORK/b1.log"; CL="$WORK/c1.log"
mkfifo "$WORK/fa" "$WORK/fb" "$WORK/fc"; mkdir -p "$WORK/da" "$WORK/db" "$WORK/dc"
env PKERNEL_GALAXY_PORT=$GPA PKERNEL_NODE_ID=1 PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$WORK/da" PKERNEL_RELAY="127.0.0.1:$PORT" \
    "$KERNEL" < "$WORK/fa" > "$AL" 2>&1 &
A=$!; exec 7<>"$WORK/fa"
env PKERNEL_GALAXY_PORT=$GPB PKERNEL_NODE_ID=2 PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$WORK/db" PKERNEL_RELAY="127.0.0.1:$PORT" \
    "$KERNEL" < "$WORK/fb" > "$BL" 2>&1 &
B=$!; exec 8<>"$WORK/fb"
wait_for "$AL" 'mind_net_task up' 90 || echo "[surv4h] note: A mind_net_task not seen"
wait_for "$BL" 'mind_net_task up' 90 || echo "[surv4h] note: B mind_net_task not seen"
t=0
while [ "$t" -lt 150 ] && ! grep -aq 'size=2' "$AL"; do printf 'region\n' >&7; sleep 2; t=$((t + 2)); done
printf 'mind teach sky blue\n' >&7
wait_for "$BL" 'remote teach arrived: "sky"->"blue"' 150 || echo "[surv4h] note: blue never reached B"
printf 'mind teach sky green\n' >&8
wait_for "$AL" 'remote REVISE key [0-9]+ "sky"' 150 || echo "[surv4h] note: green never reached A"

# C joins after the conflict
env PKERNEL_GALAXY_PORT=$GPC PKERNEL_NODE_ID=3 PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$WORK/dc" PKERNEL_RELAY="127.0.0.1:$PORT" \
    "$KERNEL" < "$WORK/fc" > "$CL" 2>&1 &
C=$!; exec 9<>"$WORK/fc"
wait_for "$CL" 'mind_net_task up' 90 || echo "[surv4h] note: C mind_net_task not seen"
wait_for "$CL" '"sky"->"green"' 240 || echo "[surv4h] note: C never got sky green"
t=0
while [ "$t" -lt 240 ]; do
    printf 'mind conflicts\n' >&9; sleep 3; t=$((t + 3))
    grep -aqE "$RH" "$CL" && break
done
if grep -aqE "$RH" "$CL"; then res h1-heard PASS "$(grep -aoE 'heard as history from node [0-9]+' "$CL" | head -1)"
else res h1-heard FAIL "life 1 of C: $(grep -aE 'sky|mind/hist|\[mind\] conflict' "$CL" | tail -4 | tr '\r\n' '  ' | head -c 300)"; fi
FROM=$(grep -aE "$RH" "$CL" | grep -aoE 'heard as history from node [0-9]+' | head -1)

kill -9 "$C" 2>/dev/null; wait "$C" 2>/dev/null; C=0; exec 9>&- 2>/dev/null
C2="$WORK/c2.log"
{ sleep 3; printf '%s\n' 'mind conflicts' 'exit'; } \
    | timeout 300 env PKERNEL_GALAXY_PORT=$GPC PKERNEL_NODE_ID=3 PKERNEL_PFS_DIR="$WORK/dc" "$KERNEL" > "$C2" 2>&1
if [ -z "$FROM" ]; then res h2-survives FAIL "VOID: nothing heard in life 1"
elif grep -aE "$RH" "$C2" | grep -aqF "$FROM"; then res h2-survives PASS "$FROM"
else res h2-survives FAIL "C life 2: $(grep -a '\[mind\] conflict' "$C2" | tr '\r\n' '  ' | head -c 240)"; fi

echo "[surv4h] logs: $WORK"
if [ -z "$REDS" ]; then echo "[surv4h] ALL PASS"; GREEN=1; exit 0; fi
echo "[surv4h] RED:$REDS"; exit 1
