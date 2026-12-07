#!/bin/bash
# tests/host/run_survival4_undo_net.sh — ROADMAP 1-7, the undo slice over the
# network (research/survival-4.md §6). `mind undo` sends the old value back
# through the same path as `mind teach`, so a peer must come back to it too,
# and the peer's record of that (an ordinary revision: why is not on the
# wire, the limit of §6) must survive the peer's kill -9.
#
# Two nodes and a relay (the shape of run_survival4_net.sh). Life 1: A (id 1)
# teaches sky blue; once B (id 2) has it, A teaches sky green; once B revised
# to green, A runs `mind undo sky`; B must revise back to blue. Both are
# killed -9; life 2: B alone on its dir, `mind explain sky`.
#   w1 peer-back   life 1: B's current is "sky" -> "blue" after the undo, and
#                  B keeps "green" (from node 0) superseded by "blue" from node 0
#   w2 survives    life 2 of B: the same current and the same record
#   w3 origin      life 1: A's record of the undo says ", by mind undo"
# On master `mind undo` does not exist: w1, w2 and w3 red (B stays green).
# Negative control: -DMC_NC_NOPERSIST -> w2 red (w1 green).
# Output: "[undo-net] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
# Env: UNN_PORT (default 7631), UNN_KERNEL (binary).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${UNN_KERNEL:-$BOOT/p-kernel}"
if [ -z "${UNN_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[undo-net] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[undo-net] FATAL: no kernel at $KERNEL"; exit 1; }
[ -x "$ROOT/relay/relay" ] || make -C "$ROOT/relay" >/dev/null || exit 1
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
PORT="${UNN_PORT:-7631}"
GPA=$((PORT + 300)); GPB=$((PORT + 301))
WORK="$(mktemp -d /tmp/undonet.XXXXXX)"
REDS=""; RELAY=0; A=0; B=0; GREEN=0
res() { echo "[undo-net] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
cleanup() {
    for p in "$A" "$B" "$RELAY"; do [ "$p" != 0 ] && kill -9 "$p" 2>/dev/null; done
    exec 7>&- 8>&- 2>/dev/null; wait 2>/dev/null
    [ "$GREEN" = 1 ] && rm -rf "$WORK"/da "$WORK"/db
}
trap cleanup EXIT
wait_count() {  # <file> <ERE> <count> <secs>
    local n=0
    while [ "$n" -lt "$(( $4 * 2 ))" ]; do
        [ "$(grep -acE "$2" "$1" 2>/dev/null)" -ge "$3" ] && return 0
        sleep 0.5; n=$((n + 1))
    done
    return 1
}
RB='key [0-9]+ "sky": "green" \(from node 0.*superseded by "blue" from node 0'
RA='key [0-9]+ "sky": "green" \(taught here.*superseded by "blue" taught here.*, by mind undo'
CUR='current: "sky" -> "blue"'

echo "[undo-net] kernel=$KERNEL logs=$WORK"
"$ROOT/relay/relay" -p "$PORT" > "$WORK/relay.log" 2>&1 & RELAY=$!
sleep 1
AL="$WORK/a1.log"; BL="$WORK/b1.log"
mkfifo "$WORK/fa" "$WORK/fb"; mkdir -p "$WORK/da" "$WORK/db"
env PKERNEL_GALAXY_PORT=$GPA PKERNEL_NODE_ID=1 PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$WORK/da" PKERNEL_RELAY="127.0.0.1:$PORT" \
    "$KERNEL" < "$WORK/fa" > "$AL" 2>&1 &
A=$!; exec 7<>"$WORK/fa"
env PKERNEL_GALAXY_PORT=$GPB PKERNEL_NODE_ID=2 PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$WORK/db" PKERNEL_RELAY="127.0.0.1:$PORT" \
    "$KERNEL" < "$WORK/fb" > "$BL" 2>&1 &
B=$!; exec 8<>"$WORK/fb"
wait_count "$AL" 'mind_net_task up' 1 90 || echo "[undo-net] note: A mind_net_task not seen"
wait_count "$BL" 'mind_net_task up' 1 90 || echo "[undo-net] note: B mind_net_task not seen"
t=0
while [ "$t" -lt 150 ] && ! grep -aq 'size=2' "$AL"; do printf 'region\n' >&7; sleep 2; t=$((t + 2)); done
printf 'mind teach sky blue\n' >&7
wait_count "$BL" 'remote teach arrived: "sky"->"blue"' 1 150 || echo "[undo-net] note: blue never reached B"
printf 'mind teach sky green\n' >&7
wait_count "$BL" 'remote REVISE key [0-9]+ "sky"' 1 150 || echo "[undo-net] note: green never reached B"
printf 'mind undo sky\n' >&7
wait_count "$BL" 'remote REVISE key [0-9]+ "sky"' 2 150 || echo "[undo-net] note: the undo never reached B"
sleep 2
printf 'mind explain sky\n' >&7; printf 'mind explain sky\n' >&8
wait_count "$AL" 'revisions kept' 1 30; wait_count "$BL" 'revisions kept' 1 30; sleep 1
if grep -aqF "$CUR" "$BL" && grep -aqE "$RB" "$BL"; then res w1-peer-back PASS
else res w1-peer-back FAIL "B life 1: $(grep -a 'current:' "$BL" | tail -1 | tr -d '\r') record $(grep -acE "$RB" "$BL")"; fi
if grep -aqE "$RA" "$AL"; then res w3-origin PASS
else res w3-origin FAIL "A has no undo record ($(grep -a '\[mind\] undo\|usage: mind' "$AL" | head -1 | cut -c1-80))"; fi

kill -9 "$A" "$B" 2>/dev/null; wait "$A" "$B" 2>/dev/null; A=0; B=0
exec 7>&- 8>&- 2>/dev/null
kill -9 "$RELAY" 2>/dev/null; wait "$RELAY" 2>/dev/null; RELAY=0

B2="$WORK/b2.log"
{ sleep 3; printf '%s\n' 'mind explain sky' 'exit'; } \
    | timeout 300 env PKERNEL_GALAXY_PORT=$GPB PKERNEL_NODE_ID=2 PKERNEL_PFS_DIR="$WORK/db" "$KERNEL" > "$B2" 2>&1
if grep -aqF "$CUR" "$B2" && grep -aqE "$RB" "$B2"; then res w2-survives PASS
else res w2-survives FAIL "B life 2: $(grep -a 'current:' "$B2" | head -1 | tr -d '\r') record $(grep -acE "$RB" "$B2")"; fi

echo "[undo-net] logs: $WORK"
if [ -z "$REDS" ]; then echo "[undo-net] ALL PASS"; GREEN=1; exit 0; fi
echo "[undo-net] RED:$REDS"; exit 1
