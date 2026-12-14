#!/bin/bash
# ===========================================================================
# run_ark_cust_live.sh - 30-module/ark-handover.md §8 4c-3a (the wiring of the
# owner's signed sign of life, ark_life.c / ark_cust.c): after `ark heir
# deposit` (and on `ark heir life`) the owner sends each custodian an APL1
# (AKSS id + AKSL); the custodian's task checks it under the owner's PINNED
# Ed25519 key and keeps the share block in ark.custody.
# Relay + 4 nodes: A (node 0, the owner), B C D (1 2 3).
# The lines (fixed before the code, 2026-12-14, ark-handover.md):
#  C1  heir set and deposited: B, C, D each print by themselves
#      "[ark-cust] kept owner=0 seq= epoch= x= k=2 heir=" with A's heir key,
#      the three x distinct
#  C2  D forgets A's pin, A `ark heir life`: D "refused owner=0: not pinned",
#      B kept again with a larger seq
#  C3  A deposits again (epoch + 1): B and C kept with the new epoch; B
#      restarted on its dir still lists it (`ark heir kept`)
# Negative (must redden C2 only): -DARK_CUST_NC_NOPIN (ARK_CUST_EXPECT_RED="C2").
# Usage: tests/host/run_ark_cust_live.sh (ARK_CUST_BIN: default boot/linux_x86_64/p-kernel)
# Output: [ark-cust-live] ALL PASS (0) / RED (1); with ARK_CUST_EXPECT_RED: NC RED
# as expected (0) / NC FAIL (1). ~3 min.
# ===========================================================================
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BIN="${ARK_CUST_BIN:-$ROOT/boot/linux_x86_64/p-kernel}"
[ -x "$BIN" ] || { echo "[ark-cust-live] FAIL: no binary $BIN"; exit 1; }
d=$(mktemp -d)
PA=; PB=; PC=; PD=; PB2=; RP=
trap 'if [ -n "${ARK_CUST_KEEP:-}" ]; then cp -r "$d" "$ARK_CUST_KEEP"; fi; kill $PA $PB $PC $PD $PB2 $RP 2>/dev/null; rm -rf "$d"' EXIT
bad=""
say() { echo "[ark-cust-live] $1"; }
clean() { tr -d '\r' < "$1" | sed 's/^\(p-kernel> \)*//'; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
count() { clean "$1" | grep -acE "$2"; }
wait_more() {  # <log> <regex> <seconds> <count before>: a new matching line
    local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do [ "$(count "$1" "$2")" -gt "$4" ] && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
red() { bad="$bad $1"; say "FAIL $1: $2"; }
ok()  { say "PASS $1: $2"; }

RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
PORT="${ARK_CUST_PORT:-7763}"
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & RP=$!
sleep 1
node() {  # <id> <tag> <dir>
    exec env PKERNEL_NODE_ID="$1" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$d/$3" \
        PKERNEL_RELAY="127.0.0.1:$PORT" timeout 400 "$BIN" < "$d/f$2" >> "$d/l$2.log" 2>&1
}
mkdir -p "$d/da" "$d/db" "$d/dc" "$d/dd"
mkfifo "$d/fa" "$d/fb" "$d/fc" "$d/fd" "$d/fb2"
node 1 a da & PA=$!; exec 7<>"$d/fa"
node 2 b db & PB=$!; exec 8<>"$d/fb"
node 3 c dc & PC=$!; exec 9<>"$d/fc"
node 4 d dd & PD=$!; exec 6<>"$d/fd"
for t in a b c d; do wait_for "$d/l$t.log" 'P2 version DAG ready' 90; done
sleep 8
echo "ark rec new 1 hello from a" >&7
echo "ark rec new 1 hello from b" >&8
echo "ark rec new 1 hello from c" >&9
echo "ark rec new 1 hello from d" >&6
sleep 3
echo "ark heir key" >&7
wait_for "$d/la.log" '\[ark-heir\] key [0-9a-f]{64}' 20
HK=$(clean "$d/la.log" | sed -n 's/.*\[ark-heir\] key \([0-9a-f]\{64\}\).*/\1/p' | tail -1)
# the custodians pin the owner, the owner pins them
echo "ark peer ask 0" >&8; echo "ark peer ask 0" >&9; echo "ark peer ask 0" >&6
for t in b c d; do wait_for "$d/l$t.log" '\[ark-peer\] ask 0: ' 30; done
for p in 1 2 3; do echo "ark peer ask $p" >&7; wait_for "$d/la.log" "\\[ark-peer\\] ask $p: " 30; done
echo "ark heir set abababababababababababababababababababababababababababababababab" >&7
wait_for "$d/la.log" '\[ark-heir\] (set|error)' 20

# C1
echo "ark heir deposit" >&7
wait_for "$d/la.log" '\[ark-life\] (sent|not sent)' 60
KEPT='\[ark-cust\] kept owner=0 '
for t in b c d; do wait_for "$d/l$t.log" "$KEPT" 60; done
kl() { clean "$d/l$1.log" | grep -aE "$KEPT" | tail -1; }
xb=$(kl b | sed -n 's/.* x=\([0-9]\) k=.*/\1/p'); xc=$(kl c | sed -n 's/.* x=\([0-9]\) k=.*/\1/p'); xd=$(kl d | sed -n 's/.* x=\([0-9]\) k=.*/\1/p')
c1=1
for t in b c d; do kl "$t" | grep -q "k=2 heir=${HK:0:16}" || c1=0; done
[ -n "$HK" ] && [ -n "$xb" ] && [ -n "$xc" ] && [ -n "$xd" ] && [ "$xb" != "$xc" ] && [ "$xb" != "$xd" ] && [ "$xc" != "$xd" ] || c1=0
E1=$(kl b | sed -n 's/.* epoch=\([0-9]*\) .*/\1/p'); S1=$(kl b | sed -n 's/.* seq=\([0-9]*\) .*/\1/p')
if [ "$c1" = 1 ]; then ok C1 "B C D kept by themselves (x $xb $xc $xd, epoch $E1, seq $S1)"
else red C1 "b='$(kl b)' c='$(kl c)' d='$(kl d)' key=${HK:0:16} sent='$(clean "$d/la.log" | grep -a '\[ark-life\]' | tail -1)'"; fi

# C2
echo "ark peer forget 0" >&6
wait_for "$d/ld.log" '\[ark-peer\] (forgot|no pin)' 20
nb=$(count "$d/lb.log" "$KEPT"); nd=$(count "$d/ld.log" "$KEPT")
echo "ark heir life" >&7
wait_for "$d/ld.log" '\[ark-cust\] refused owner=0' 40
wait_more "$d/lb.log" "$KEPT" 40 "$nb"
sleep 2
S2=$(kl b | sed -n 's/.* seq=\([0-9]*\) .*/\1/p')
RD=$(clean "$d/ld.log" | grep -a '\[ark-cust\] refused owner=0' | tail -1)
if echo "$RD" | grep -q 'not pinned' && [ "$(count "$d/ld.log" "$KEPT")" = "$nd" ] && [ -n "$S1" ] && [ -n "$S2" ] && [ "$S2" -gt "$S1" ]; then
    ok C2 "D refused (not pinned), B kept seq $S1 -> $S2"
else red C2 "d='$RD' d-kept=$(count "$d/ld.log" "$KEPT")/$nd b-seq=$S1->$S2"; fi

# C3
nb=$(count "$d/lb.log" "$KEPT"); nc=$(count "$d/lc.log" "$KEPT")
echo "ark heir deposit" >&7
wait_more "$d/lb.log" "$KEPT" 60 "$nb"; wait_more "$d/lc.log" "$KEPT" 60 "$nc"
E3b=$(kl b | sed -n 's/.* epoch=\([0-9]*\) .*/\1/p'); E3c=$(kl c | sed -n 's/.* epoch=\([0-9]*\) .*/\1/p')
echo "quit" >&8; sleep 1; kill "$PB" 2>/dev/null; wait "$PB" 2>/dev/null; exec 8>&-; PB=
node 2 b2 db & PB2=$!; exec 8<>"$d/fb2"
wait_for "$d/lb2.log" 'P2 version DAG ready' 90
echo "ark heir kept" >&8
wait_for "$d/lb2.log" '\[ark-cust\] (kept [0-9]|kept none|ark.custody)' 20
L3=$(clean "$d/lb2.log" | grep -a '\[ark-cust\] keep owner=0 ' | tail -1)
if [ -n "$E1" ] && [ "$E3b" = "$((E1 + 1))" ] && [ "$E3c" = "$((E1 + 1))" ] && echo "$L3" | grep -q "epoch=$((E1 + 1)) .*heir=${HK:0:16}"; then
    ok C3 "B C kept epoch $E3b; B after a restart lists it"
else red C3 "epoch b=$E3b c=$E3c (want $((E1 + 1))) restarted='$L3'"; fi

for f in 7 8 9 6; do echo "quit" >&$f 2>/dev/null; done
reds="$(echo $bad)"
if [ -n "${ARK_CUST_EXPECT_RED:-}" ]; then
    if [ "$reds" = "$ARK_CUST_EXPECT_RED" ]; then say "NC RED as expected ($reds)"; exit 0; fi
    say "NC FAIL: red on '$reds', want '$ARK_CUST_EXPECT_RED'"; exit 1
fi
if [ -z "$reds" ]; then say "ALL PASS"; exit 0; fi
say "RED ($reds)"; exit 1
