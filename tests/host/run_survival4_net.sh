#!/bin/bash
# tests/host/run_survival4_net.sh — ROADMAP 1-7, the second slice: a revision
# that came over the network survives kill -9, with the name of the node that
# taught each value (S2 x S3 x S4; research/survival-4.md §4 named it next).
# A hole test: on master every record goes through mc_add -> mc_persist, so
# this is expected green there; it fixes the path and the names so that a later
# change cannot drop them silently. The negative control proves it can redden.
#
# Two nodes and a relay (the remote arm of run_mind_conflicts.sh). Life 1:
# A (id 1) teaches sky blue; once B (id 2) has it, B teaches sky green; A takes
# green as a remote REVISE. Both are killed with -9. Life 2: each alone on its
# own dir (no relay), `mind conflicts`.
#   N1 before   life 1: A keeps blue (taught here) superseded by green from
#               node 1; B keeps blue from node 0 superseded by green taught here
#   N2 A-net    life 2 of A: the same record, with "from node 1" (the revision
#               that came over the network, and who sent it)
#   N3 B-origin life 2 of B: the same record, with "from node 0" (the teacher
#               of the value B lost)
# Negative control: -DMC_NC_NOPERSIST -> N2 and N3 red (N1 green).
# Output: "[surv4n] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
# Env: SV4N_PORT (default 7591), SV4N_KERNEL (binary).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${SV4N_KERNEL:-$BOOT/p-kernel}"
if [ -z "${SV4N_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[surv4n] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[surv4n] FATAL: no kernel at $KERNEL"; exit 1; }
[ -x "$ROOT/relay/relay" ] || make -C "$ROOT/relay" >/dev/null || exit 1
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
PORT="${SV4N_PORT:-7591}"
GPA=$((PORT + 300)); GPB=$((PORT + 301))
WORK="$(mktemp -d /tmp/surv4n.XXXXXX)"
REDS=""; RELAY=0; A=0; B=0; GREEN=0
res() { echo "[surv4n] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
cleanup() {
    for p in "$A" "$B" "$RELAY"; do [ "$p" != 0 ] && kill -9 "$p" 2>/dev/null; done
    exec 7>&- 8>&- 2>/dev/null; wait 2>/dev/null
    [ "$GREEN" = 1 ] && rm -rf "$WORK"/da "$WORK"/db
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
RA='conflict key [0-9]+ "sky": "blue" \(taught here.*superseded by "green" from node 1'
RB='conflict key [0-9]+ "sky": "blue" \(from node 0.*superseded by "green" taught here'

echo "[surv4n] kernel=$KERNEL logs=$WORK"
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
wait_for "$AL" 'mind_net_task up' 90 || echo "[surv4n] note: A mind_net_task not seen"
wait_for "$BL" 'mind_net_task up' 90 || echo "[surv4n] note: B mind_net_task not seen"
t=0
while [ "$t" -lt 150 ] && ! grep -aq 'size=2' "$AL"; do printf 'region\n' >&7; sleep 2; t=$((t + 2)); done
printf 'mind teach sky blue\n' >&7
wait_for "$BL" 'remote teach arrived: "sky"->"blue"' 150 || echo "[surv4n] note: blue never reached B"
printf 'mind teach sky green\n' >&8
wait_for "$AL" 'remote REVISE key [0-9]+ "sky"' 150 || echo "[surv4n] note: green never reached A"
sleep 2
printf 'mind conflicts\n' >&7; printf 'mind conflicts\n' >&8
wait_for "$AL" "$RA" 30; wait_for "$BL" "$RB" 30; sleep 1
if grep -aqE "$RA" "$AL" && grep -aqE "$RB" "$BL"; then res n1-before PASS
else res n1-before FAIL "life 1: A $(grep -acE "$RA" "$AL") B $(grep -acE "$RB" "$BL") record line(s)"; fi

kill -9 "$A" "$B" 2>/dev/null; wait "$A" "$B" 2>/dev/null; A=0; B=0
exec 7>&- 8>&- 2>/dev/null
kill -9 "$RELAY" 2>/dev/null; wait "$RELAY" 2>/dev/null; RELAY=0

A2="$WORK/a2.log"; B2="$WORK/b2.log"
{ sleep 3; printf '%s\n' 'mind conflicts' 'exit'; } \
    | timeout 300 env PKERNEL_GALAXY_PORT=$GPA PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$WORK/da" "$KERNEL" > "$A2" 2>&1
{ sleep 3; printf '%s\n' 'mind conflicts' 'exit'; } \
    | timeout 300 env PKERNEL_GALAXY_PORT=$GPB PKERNEL_NODE_ID=2 PKERNEL_PFS_DIR="$WORK/db" "$KERNEL" > "$B2" 2>&1
if grep -aqE "$RA" "$A2"; then res n2-a-net PASS
else res n2-a-net FAIL "A life 2: $(grep -a '\[mind\] conflict' "$A2" | tr '\r\n' '  ' | head -c 240)"; fi
if grep -aqE "$RB" "$B2"; then res n3-b-origin PASS
else res n3-b-origin FAIL "B life 2: $(grep -a '\[mind\] conflict' "$B2" | tr '\r\n' '  ' | head -c 240)"; fi

echo "[surv4n] logs: $WORK"
if [ -z "$REDS" ]; then echo "[surv4n] ALL PASS"; GREEN=1; exit 0; fi
echo "[surv4n] RED:$REDS"; exit 1
