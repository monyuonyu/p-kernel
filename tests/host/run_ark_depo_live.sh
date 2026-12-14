#!/bin/bash
# ===========================================================================
# run_ark_depo_live.sh - 30-module/ark-handover.md §8 4b-2, second slice (the
# wiring): `ark heir deposit` splits the heir key over the peers pinned by
# `ark peer` and puts one AKSS block per custodian in p-fs; `ark heir depo`
# says stale=0|1. Relay + 4 nodes: A (node 0, the owner), B C D (1 2 3).
# The lines (fixed before the code, 2026-12-14, ark-handover.md):
#  W1  A pinned 2 peers: deposit refused; depo says none
#  W2  3 pinned: deposited n=3 k=2; B C D each open the block addressed to
#      them (custody, a test verb) and its heir key is A's `ark heir key`;
#      B cannot open C's block
#  W3  two custodians' shares join back to A's heir public key, one does not
#  W4  A's ark.heir.key lost (deleted, A restarted on its dir): a new heir key,
#      depo stale=1; deposit again: W2 epoch + 1 and the new key; the old shares
#      still join to the old key, not the new one
# Build with -DARK_DEPO_TEST_HOOK (custody, share, join). Negatives (each must
# redden its line): -DARKD_NC_TWO -> W1, -DARKD_NC_STALE_NEVER -> W4
# (ARK_DEPO_EXPECT_RED="W1" or "W4").
# Usage: tests/host/run_ark_depo_live.sh (ARK_DEPO_BIN: default boot/linux_x86_64/p-kernel)
# Output: [ark-depo-live] ALL PASS (0) / RED (1); with ARK_DEPO_EXPECT_RED: NC RED
# as expected (0) / NC FAIL (1). ~3 min.
# ===========================================================================
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BIN="${ARK_DEPO_BIN:-$ROOT/boot/linux_x86_64/p-kernel}"
[ -x "$BIN" ] || { echo "[ark-depo-live] FAIL: no binary $BIN"; exit 1; }
d=$(mktemp -d)
PA=; PB=; PC=; PD=; PA2=; RP=
trap 'if [ -n "${ARK_DEPO_KEEP:-}" ]; then cp -r "$d" "$ARK_DEPO_KEEP"; fi; kill $PA $PB $PC $PD $PA2 $RP 2>/dev/null; rm -rf "$d"' EXIT
bad=""
say() { echo "[ark-depo-live] $1"; }
clean() { tr -d '\r' < "$1" | sed 's/^\(p-kernel> \)*//'; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
red() { bad="$bad $1"; say "FAIL $1: $2"; }
ok()  { say "PASS $1: $2"; }

RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
PORT="${ARK_DEPO_PORT:-7753}"
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & RP=$!
sleep 1
node() {  # <id> <tag> <dir>
    exec env PKERNEL_NODE_ID="$1" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$d/$3" \
        PKERNEL_RELAY="127.0.0.1:$PORT" timeout 400 "$BIN" < "$d/f$2" >> "$d/l$2.log" 2>&1
}
mkdir -p "$d/da" "$d/db" "$d/dc" "$d/dd"
mkfifo "$d/fa" "$d/fb" "$d/fc" "$d/fd" "$d/fa2"
node 1 a da & PA=$!; exec 7<>"$d/fa"
node 2 b db & PB=$!; exec 8<>"$d/fb"
node 3 c dc & PC=$!; exec 9<>"$d/fc"
node 4 d dd & PD=$!; exec 6<>"$d/fd"
for t in a b c d; do wait_for "$d/l$t.log" 'P2 version DAG ready' 90; done
sleep 8
# every node gets an ark.key (one record each)
echo "ark rec new 1 hello from a" >&7
echo "ark rec new 1 hello from b" >&8
echo "ark rec new 1 hello from c" >&9
echo "ark rec new 1 hello from d" >&6
sleep 3
echo "ark heir key" >&7
wait_for "$d/la.log" '\[ark-heir\] key [0-9a-f]{64}' 20
HK=$(clean "$d/la.log" | sed -n 's/.*\[ark-heir\] key \([0-9a-f]\{64\}\).*/\1/p' | tail -1)

# W1: two pins
echo "ark peer ask 1" >&7; wait_for "$d/la.log" '\[ark-peer\] ask 1: ' 30
echo "ark peer ask 2" >&7; wait_for "$d/la.log" '\[ark-peer\] ask 2: ' 30
echo "ark heir deposit" >&7
wait_for "$d/la.log" '\[ark-depo\] (refused|deposited|error)' 30
echo "ark heir depo" >&7
wait_for "$d/la.log" '\[ark-depo\] depo ' 20
L1=$(clean "$d/la.log" | grep -a '\[ark-depo\] \(refused\|deposited\|error\)' | sed -n 1p)
D1=$(clean "$d/la.log" | grep -a '\[ark-depo\] depo ' | sed -n 1p)
if echo "$L1" | grep -q 'refused: 2 pinned' && echo "$D1" | grep -q 'depo none'; then ok W1 "refused with 2 pins, nothing deposited"
else red W1 "line='$L1' depo='$D1'"; fi

# W2: three pins
echo "ark peer ask 3" >&7; wait_for "$d/la.log" '\[ark-peer\] ask 3: ' 30
n0=$(clean "$d/la.log" | grep -ac '\[ark-depo\] deposited')
echo "ark heir deposit" >&7
wait_for "$d/la.log" '\[ark-depo\] block x=3 ' 60
L2=$(clean "$d/la.log" | grep -a '\[ark-depo\] deposited' | sed -n "$((n0 + 1))p")
blk() { clean "$d/la.log" | grep -a "\[ark-depo\] block x=$1 node=$2 id=" | tail -1 | sed -n 's/.*id=\([0-9a-f]\{64\}\).*/\1/p'; }
IB=$(blk 1 1); IC=$(blk 2 2); ID=$(blk 3 3)
sleep 3
echo "ark heir custody $IB" >&8
echo "ark heir custody $IC" >&9
echo "ark heir custody $ID" >&6
for t in b c d; do wait_for "$d/l$t.log" '\[ark-depo\] custody' 40; done
echo "ark heir custody $IC" >&8
sleep 1; wait_for "$d/lb.log" '\[ark-depo\] custody: cannot open' 40
cus() { clean "$d/l$1.log" | grep -a "\[ark-depo\] custody x=$2 k=2 heir=${HK:0:16} share=" | tail -1 | sed -n 's/.*share=\([0-9a-f]\{64\}\).*/\1/p'; }
SB=$(cus b 1); SC=$(cus c 2); SD=$(cus d 3)
# only W1 checks that nothing was deposited; W2 and W4 take the epoch from W2 line
# (a fixed epoch=1 made one W1 failure also redden W2 and W4)
E2=$(echo "$L2" | sed -n "s/.*deposited n=3 k=2 epoch=\([0-9]*\) .*/\1/p")
if [ -n "$E2" ] && echo "$L2" | grep -q "deposited n=3 k=2 epoch=$E2 heir=${HK:0:16}" && [ -n "$IB" ] && [ -n "$IC" ] && [ -n "$ID" ] \
   && [ -n "$SB" ] && [ -n "$SC" ] && [ -n "$SD" ] && clean "$d/lb.log" | grep -aq '\[ark-depo\] custody: cannot open'; then
    ok W2 "n3 k2 epoch $E2; B C D opened their own block; B could not open C's"
else red W2 "line='$L2' ids=${IB:0:8}/${IC:0:8}/${ID:0:8} shares=${SB:0:8}/${SC:0:8}/${SD:0:8} key=${HK:0:16}"; fi

# W3: two shares give A's heir key, one does not
# (the shell line is ~128 bytes: shares go in one per line with `share`, then `join`)
echo "ark heir share 1 $SB" >&8; sleep 1
echo "ark heir share 3 $SD" >&8; sleep 1
echo "ark heir join" >&8
wait_for "$d/lb.log" '\[ark-depo\] join shares=2 ' 20
echo "ark heir share 2 $SC" >&8; sleep 1
echo "ark heir join" >&8
wait_for "$d/lb.log" '\[ark-depo\] join shares=1 ' 20
N3=$(clean "$d/lb.log" | grep -ac '\[ark-depo\] join shares=2 ')
J2=$(clean "$d/lb.log" | grep -a '\[ark-depo\] join shares=2 ' | tail -1)
J1=$(clean "$d/lb.log" | grep -a '\[ark-depo\] join shares=1 ' | tail -1)
if [ -n "$HK" ] && echo "$J2" | grep -q "heir=$HK" && [ -n "$J1" ] && ! echo "$J1" | grep -q "heir=$HK"; then ok W3 "2 shares -> A's heir key, 1 share -> not"
else red W3 "two='$J2' one='$J1' key=${HK:0:16}"; fi

# W4: the heir key lost; stale; deposit again
echo "quit" >&7; sleep 1; kill "$PA" 2>/dev/null; wait "$PA" 2>/dev/null; exec 7>&-; PA=
rm -f "$d/da/ark.heir.key" "$d/da/ark.heir.head"
node 1 a2 da & PA2=$!; exec 7<>"$d/fa2"
wait_for "$d/la2.log" 'P2 version DAG ready' 90
sleep 8
echo "ark heir key" >&7
wait_for "$d/la2.log" '\[ark-heir\] key [0-9a-f]{64}' 20
HK2=$(clean "$d/la2.log" | sed -n 's/.*\[ark-heir\] key \([0-9a-f]\{64\}\).*/\1/p' | tail -1)
echo "ark heir depo" >&7
wait_for "$d/la2.log" '\[ark-depo\] depo ' 20
D4=$(clean "$d/la2.log" | grep -a '\[ark-depo\] depo ' | sed -n 1p)
echo "ark heir deposit" >&7
wait_for "$d/la2.log" '\[ark-depo\] (block x=3 |refused|error)' 60
L4=$(clean "$d/la2.log" | grep -a '\[ark-depo\] deposited' | tail -1)
echo "ark heir share 1 $SB" >&8; sleep 1
echo "ark heir share 2 $SC" >&8; sleep 1
echo "ark heir join" >&8
sleep 3
# only a join line newer than W3's counts (W3's line also carries the old key)
J4=$(clean "$d/lb.log" | grep -a '\[ark-depo\] join shares=2 ' | tail -n +"$((N3 + 1))" | tail -1)
if [ -n "$HK2" ] && [ "$HK2" != "$HK" ] && echo "$D4" | grep -q "epoch=$E2 .*stale=1" \
   && echo "$L4" | grep -q "deposited n=3 k=2 epoch=$((E2 + 1)) heir=${HK2:0:16}" && echo "$J4" | grep -q "heir=$HK" && ! echo "$J4" | grep -q "heir=$HK2"; then
    ok W4 "new heir key, stale=1, epoch +1 with the new key; old shares give the old key"
else red W4 "key2=${HK2:0:16} depo='$D4' line='$L4' oldjoin='${J4:0:60}'"; fi

for f in 7 8 9 6; do echo "quit" >&$f 2>/dev/null; done
reds="$(echo $bad)"
if [ -n "${ARK_DEPO_EXPECT_RED:-}" ]; then
    if [ "$reds" = "$ARK_DEPO_EXPECT_RED" ]; then say "NC RED as expected ($reds)"; exit 0; fi
    say "NC FAIL: red on '$reds', want '$ARK_DEPO_EXPECT_RED'"; exit 1
fi
if [ -z "$reds" ]; then say "ALL PASS"; exit 0; fi
say "RED ($reds)"; exit 1
