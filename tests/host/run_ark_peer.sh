#!/bin/bash
# ===========================================================================
# run_ark_peer.sh — 30-module/ark-handover.md §8 4a, slice 2 (ARK-PUB-CARRIER):
# a node asks a peer directly for its signed ark key record (ark_pub.c) over a
# pmesh port of its own (ARKPEER_PORT); the reader pins it (TOFU) in a node-local
# file (ark.pins next to ark.key). No p-fs name, no kdds topic.
#
# Node numbers are the kernel's (PKERNEL_NODE_ID=1 is node 0, as pmesh and the
# other verbs say): A = 0, B = 1, C = 2.
# The lines (fixed before the code, 2026-12-14 00:5x):
#  p1  relay + A + B. A writes one record (so it has an ark.key) and prints
#      `ark peer self`. B runs `ark peer ask 0`: "ask 0: NEW" and the ark key it
#      prints equals A's self.
#  p2  B asks 0 again: "ask 0: STALE"; `ark peer list` has exactly one pin, node 0,
#      the same key.
#  p4  C never used ark. B asks 2: "ask 2: no answer"; C's log says it was asked
#      by 1 and had no ark key (the ask arrived); C's dir has no ark.key (asking does
#      not make a key on the peer).
#  p5  B restarted on its dir: `ark peer list` still has node 0 with the same key,
#      and asking 0 again is STALE (the pin was kept, not taken anew).
#  p3  A killed; A' started as node 0 on a fresh dir (a reinstalled node: new node
#      key, new ark key). B asks 0: "refused" and its list still has the old key;
#      after `ark peer forget 0`, asking 0 is NEW with A''s key.
# Negative control: built with -DARKP_NC_NOPIN (the pin is not checked) only p3 is
# red (B takes A''s key without forget). ARK_PEER_EXPECT_RED="p3".
# Usage: tests/host/run_ark_peer.sh  (ARK_PEER_BIN: default boot/linux_x86_64/p-kernel)
# Output: [ark-peer] ALL PASS (0) / RED (1); with ARK_PEER_EXPECT_RED: NC RED as
# expected (0) / NC FAIL (1). ~2 min.
# ===========================================================================
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BIN="${ARK_PEER_BIN:-$ROOT/boot/linux_x86_64/p-kernel}"
[ -x "$BIN" ] || { echo "[ark-peer] FAIL: no binary $BIN"; exit 1; }
d=$(mktemp -d); trap 'if [ -n "${ARK_PEER_KEEP:-}" ]; then cp -r "$d" "$ARK_PEER_KEEP"; fi; kill $PA $PB $PC $PA2 $PB2 $RP 2>/dev/null; rm -rf "$d"' EXIT
PA=; PB=; PC=; PA2=; PB2=; RP=
bad=""
say() { echo "[ark-peer] $1"; }
clean() { tr -d '\r' < "$1" | sed 's/^\(p-kernel> \)*//'; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
cnt() { grep -acE "$2" "$1" 2>/dev/null; }
red() { bad="$bad $1"; say "FAIL $1: $2"; }
ok()  { say "PASS $1: $2"; }

RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
PORT="${ARK_PEER_PORT:-7743}"
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & RP=$!
sleep 1
node() {  # <id> <tag>: reads d/f<tag>, logs (appends) d/l<tag>.log, dir d/<dir>
    local id=$1 t=$2 dir=$3
    exec env PKERNEL_NODE_ID="$id" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$d/$dir" \
        PKERNEL_RELAY="127.0.0.1:$PORT" timeout 200 "$BIN" < "$d/f$t" >> "$d/l$t.log" 2>&1
}
mkdir -p "$d/da" "$d/db" "$d/dc" "$d/da2"
mkfifo "$d/fa" "$d/fb" "$d/fc" "$d/fa2" "$d/fb2"
node 1 a da & PA=$!; exec 7<>"$d/fa"
node 2 b db & PB=$!; exec 8<>"$d/fb"
wait_for "$d/la.log" 'P2 version DAG ready' 60; wait_for "$d/lb.log" 'P2 version DAG ready' 60
sleep 8
echo "ark rec new 1 hello from a" >&7
echo "ark peer self" >&7
wait_for "$d/la.log" '\[ark-peer\] self node 0 ark [0-9a-f]{64}' 20
HA=$(clean "$d/la.log" | sed -n 's/.*\[ark-peer\] self node 0 ark \([0-9a-f]\{64\}\).*/\1/p' | tail -1)

# p1
echo "ark peer ask 0" >&8
wait_for "$d/lb.log" '\[ark-peer\] ask 0: ' 30
L1=$(clean "$d/lb.log" | grep -a '\[ark-peer\] ask 0: ' | sed -n 1p)
if [ -n "$HA" ] && echo "$L1" | grep -q "ask 0: NEW ark $HA"; then ok p1 "B got A's key ${HA:0:16}"
else red p1 "self='${HA:0:16}' line='$L1'"; fi

# p2
echo "ark peer ask 0" >&8
sleep 1; echo "ark peer list" >&8
wait_for "$d/lb.log" '\[ark-peer\] pins: ' 30
sleep 1
L2=$(clean "$d/lb.log" | grep -a '\[ark-peer\] ask 0: ' | sed -n 2p)
NP=$(clean "$d/lb.log" | grep -ac '\[ark-peer\] pin ')
if echo "$L2" | grep -q 'ask 0: STALE' && [ "$NP" = 1 ] && clean "$d/lb.log" | grep -aq "\[ark-peer\] pin 0 seq 1 ark $HA"; then
    ok p2 "second ask STALE, one pin"
else red p2 "line='$L2' pins=$NP"; fi

# p4
node 3 c dc & PC=$!; exec 9<>"$d/fc"
wait_for "$d/lc.log" 'P2 version DAG ready' 60
sleep 8
echo "ark peer ask 2" >&8
wait_for "$d/lb.log" '\[ark-peer\] ask 2: ' 30
L4=$(clean "$d/lb.log" | grep -a '\[ark-peer\] ask 2: ' | sed -n 1p)
if echo "$L4" | grep -q 'ask 2: no answer' && clean "$d/lc.log" | grep -aq '\[ark-peer\] asked by 1: no ark key' && [ ! -e "$d/dc/ark.key" ]; then
    ok p4 "no key, no answer, no key made"
else red p4 "line='$L4' c-asked=$(cnt "$d/lc.log" 'asked by 1') key=$([ -e "$d/dc/ark.key" ] && echo yes || echo no)"; fi

# p5
echo "quit" >&8; sleep 1; kill "$PB" 2>/dev/null; wait "$PB" 2>/dev/null; exec 8>&-; PB=
node 2 b2 db & PB2=$!; exec 8<>"$d/fb2"
wait_for "$d/lb2.log" 'P2 version DAG ready' 60
sleep 8
echo "ark peer list" >&8
wait_for "$d/lb2.log" '\[ark-peer\] pins: ' 20
echo "ark peer ask 0" >&8
wait_for "$d/lb2.log" '\[ark-peer\] ask 0: ' 30
L5=$(clean "$d/lb2.log" | grep -a '\[ark-peer\] ask 0: ' | sed -n 1p)
if clean "$d/lb2.log" | grep -aq "\[ark-peer\] pin 0 seq 1 ark $HA" && echo "$L5" | grep -q 'ask 0: STALE'; then
    ok p5 "pin kept across the restart"
else red p5 "pin=$(cnt "$d/lb2.log" "pin 0 seq 1 ark $HA") line='$L5'"; fi

# p3
echo "quit" >&7; sleep 1; kill "$PA" 2>/dev/null; wait "$PA" 2>/dev/null; exec 7>&-; PA=
node 1 a2 da2 & PA2=$!; exec 7<>"$d/fa2"
wait_for "$d/la2.log" 'P2 version DAG ready' 60
sleep 10
echo "ark rec new 1 hello from a2" >&7
echo "ark peer self" >&7
wait_for "$d/la2.log" '\[ark-peer\] self node 0 ark [0-9a-f]{64}' 20
HA2=$(clean "$d/la2.log" | sed -n 's/.*\[ark-peer\] self node 0 ark \([0-9a-f]\{64\}\).*/\1/p' | tail -1)
echo "ark peer ask 0" >&8
wait_for "$d/lb2.log" '\[ark-peer\] ask 0: .*' 30
sleep 12   # the second ask line of b2
L3a=$(clean "$d/lb2.log" | grep -a '\[ark-peer\] ask 0: ' | sed -n 2p)
echo "ark peer list" >&8; sleep 1
P3=$(clean "$d/lb2.log" | grep -a '\[ark-peer\] pin 0 ' | tail -1)
echo "ark peer forget 0" >&8
wait_for "$d/lb2.log" '\[ark-peer\] forgot 0' 10
echo "ark peer ask 0" >&8
sleep 12
L3b=$(clean "$d/lb2.log" | grep -a '\[ark-peer\] ask 0: ' | sed -n 3p)
if [ -n "$HA2" ] && [ "$HA2" != "$HA" ] && echo "$L3a" | grep -q 'ask 0: refused' && echo "$P3" | grep -q "ark $HA" \
   && echo "$L3b" | grep -q "ask 0: NEW ark $HA2"; then
    ok p3 "reinstalled node refused until forget, then its key"
else red p3 "a2='${HA2:0:16}' a='${HA:0:16}' first='$L3a' pin='$P3' after='$L3b'"; fi

echo "quit" >&7; echo "quit" >&8; echo "quit" >&9
sleep 1
bad="${bad# }"
if [ -n "${ARK_PEER_EXPECT_RED:-}" ]; then
    if [ "$bad" = "$ARK_PEER_EXPECT_RED" ]; then say "NC RED as expected ($bad)"; exit 0; fi
    say "NC FAIL: red on '$bad', want '$ARK_PEER_EXPECT_RED'"; exit 1
fi
if [ -z "$bad" ]; then say "ALL PASS"; exit 0; fi
say "RED ($bad)"; exit 1
