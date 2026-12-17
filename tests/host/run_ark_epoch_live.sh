#!/bin/bash
# ===========================================================================
# run_ark_epoch_live.sh - ARK-RECOVER-EPOCH (audit-291, 30-module/ark-handover.md §8):
# the heir still holds k shares of an EARLIER deposit (their custodians are dead, so
# nothing overwrites them) when it collects the shares of a later one. `ark heir recover`
# must give the key the owner's newest signed note names, not stop at the old one.
# Relay + 7 nodes: A (node 0, the owner), B C D E G (1-5, custodians), F (6, the heir
# named in `ark heir set`).
# The lines (fixed before the product code ran, 2026-12-17):
#  P1  A deposits over B C D (n=3 k=2 epoch=1); F offers B and C, their clocks +180 days,
#      F offers again: B and C give their shares (the old key K1)
#  P2  B and C are killed -9, A pins E and G; `ark heir check` (asked until SWIM sees it)
#      rotates and deposits n=3 k=2 over D E G (epoch 2, or 3 when SWIM saw B and C one
#      after the other); F offers D and E, +180 days, and gets both shares (the new key K2)
#  P3  F recovers: shares=2 heir=K2, and reads the heir record no=1 (A's sum)
# On the code before the fix P1 P2 hold and P3 says "not the heir key the owner signed".
# Build with -DARK_CUST_TEST_CLOCK. Negative (ARK_EP_EXPECT_RED):
#  -DARKC_NC_ANY_PUB (the wanted key ignored) -> P3
# Usage: tests/host/run_ark_epoch_live.sh (ARK_EP_BIN: default boot/linux_x86_64/p-kernel)
# Output: [ark-ep] ALL PASS (0) / RED (1); NC RED as expected (0) / NC FAIL (1). ~3 min.
# ===========================================================================
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BIN="${ARK_EP_BIN:-$ROOT/boot/linux_x86_64/p-kernel}"
[ -x "$BIN" ] || { echo "[ark-ep] FAIL: no binary $BIN"; exit 1; }
d=$(mktemp -d)
PA=; PB=; PC=; PD=; PE=; PG=; PF=; RP=
trap 'if [ -n "${ARK_EP_KEEP:-}" ]; then cp -r "$d" "$ARK_EP_KEEP"; fi; kill $PA $PB $PC $PD $PE $PG $PF $RP 2>/dev/null; rm -rf "$d"' EXIT
bad=""
say() { echo "[ark-ep] $1"; }
clean() { tr -d '\r' < "$1" | sed 's/^\(p-kernel> \)*//'; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
count() { clean "$1" | grep -acE "$2"; }
wait_more() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do [ "$(count "$1" "$2")" -gt "$4" ] && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
red() { bad="$bad $1"; say "FAIL $1: $2"; }
ok()  { say "PASS $1: $2"; }

RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
PORT="${ARK_EP_PORT:-7787}"
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & RP=$!
sleep 1
node() {  # <id> <tag>
    exec env PKERNEL_NODE_ID="$1" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$d/d$2" \
        PKERNEL_RELAY="127.0.0.1:$PORT" timeout 700 "$BIN" < "$d/f$2" >> "$d/l$2.log" 2>&1
}
for t in a b c d e g f; do mkdir -p "$d/d$t"; mkfifo "$d/f$t"; done
node 1 a & PA=$!; exec 3<>"$d/fa"
node 2 b & PB=$!; exec 4<>"$d/fb"
node 3 c & PC=$!; exec 5<>"$d/fc"
node 4 d & PD=$!; exec 6<>"$d/fd"
node 5 e & PE=$!; exec 7<>"$d/fe"
node 6 g & PG=$!; exec 8<>"$d/fg"
node 7 f & PF=$!; exec 9<>"$d/ff"
for t in a b c d e g f; do wait_for "$d/l$t.log" 'P2 version DAG ready' 90; done
sleep 8
for f in 3 4 5 6 7 8 9; do echo "ark rec new 1 hello" >&$f; done
sleep 3
echo "ark peer self" >&9
wait_for "$d/lf.log" '\[ark-peer\] self node 6 ark [0-9a-f]{64}' 20
FK=$(clean "$d/lf.log" | sed -n 's/.*\[ark-peer\] self node 6 ark \([0-9a-f]\{64\}\).*/\1/p' | tail -1)
for f in 4 5 6 7 8 9; do echo "ark peer ask 0" >&$f; done
for t in b c d e g f; do wait_for "$d/l$t.log" '\[ark-peer\] ask 0: ' 30; done
for p in 1 2 3; do echo "ark peer ask $p" >&3; wait_for "$d/la.log" "\\[ark-peer\\] ask $p: " 30; done
echo "ark heir set $FK" >&3
wait_for "$d/la.log" '\[ark-heir\] (set|usage|error)' 20
echo "ark rec new 1 for my heir ep7w here" >&3; sleep 0.5
echo "ark rec vis 1 heir" >&3; sleep 0.5
echo "ark rec sum 1" >&3
wait_for "$d/la.log" '\[ark-rec\] sum no=1 seq=2 ' 20
echo "ark rec sync" >&3
wait_for "$d/la.log" '\[ark-rec\] sync (done|:)' 120
S1=$(clean "$d/la.log" | grep -aoE '\[ark-rec\] sum no=1 seq=2 len=[0-9]+ sha256=[0-9a-f]{64}' | grep -oE '[0-9a-f]{64}$' | tail -1)
echo "ark heir deposit" >&3
for t in b c d; do wait_for "$d/l$t.log" '\[ark-cust\] kept owner=0 ' 60; done
key() {
    local c; c=$(count "$d/la.log" '^\[ark-heir\] key [0-9a-f]{64}'); echo "ark heir key" >&3
    wait_more "$d/la.log" '^\[ark-heir\] key [0-9a-f]{64}' 30 "$c"
    clean "$d/la.log" | grep -aoE '^\[ark-heir\] key [0-9a-f]{64}' | grep -oE '[0-9a-f]{64}$' | tail -1; }
ans() { clean "$d/lf.log" | grep -a "\[ark-claim\] from=$1 owner=0 " | tail -1; }
offer() { local c; c=$(count "$d/lf.log" "\\[ark-claim\\] from=$1 owner=0 "); echo "ark heir claim 0 $1" >&9; wait_more "$d/lf.log" "\\[ark-claim\\] from=$1 owner=0 " 30 "$c"; }
# offer after the clock is past W until the share comes: under load the answer to the
# offer before the clock moved (wait) can come late and be read as the newer one
got() { local i=0; while [ "$i" -lt 8 ]; do offer "$1"; ans "$1" | grep -q " got " && return 0; sleep 2; i=$((i + 1)); done; return 1; }

# P1
K1=$(key)
DP1=$(clean "$d/la.log" | grep -a '^\[ark-depo\] deposited ' | tail -1)
offer 1; offer 2
echo "ark heir clock 180" >&4; echo "ark heir clock 180" >&5
wait_for "$d/lb.log" '\[ark-cust\] clock' 10; wait_for "$d/lc.log" '\[ark-cust\] clock' 10
got 1; got 2
if echo "$DP1" | grep -q 'n=3 k=2 epoch=1' && [ -n "$K1" ] \
   && ans 1 | grep -q " got x=1 k=2 heir=${K1:0:16}" && ans 2 | grep -q " got x=2 k=2 heir=${K1:0:16}"; then
    ok P1 "F holds two shares of the first deposit (B C, the old key ${K1:0:16})"
else red P1 "deposit='$DP1' b='$(ans 1)' c='$(ans 2)' key=${K1:0:16}"; fi

# P2
kd=$(ps -o pid= --ppid "$PB" 2>/dev/null); kill -9 $kd "$PB" 2>/dev/null; exec 4>&-; wait "$PB" 2>/dev/null; PB=
kd=$(ps -o pid= --ppid "$PC" 2>/dev/null); kill -9 $kd "$PC" 2>/dev/null; exec 5>&-; wait "$PC" 2>/dev/null; PC=
for p in 4 5; do echo "ark peer ask $p" >&3; wait_for "$d/la.log" "\\[ark-peer\\] ask $p: " 30; done
# the block lines after the last `deposited` line (a deposit prints them one by one)
lastdep() { clean "$d/la.log" | awk '/^\[ark-depo\] deposited /{e=$0; n=""; c=0} /^\[ark-depo\] block x=/{split($0,a,"node="); split(a[2],b," "); n=n b[1] " "; c++} END{print c "|" n "|" e}'; }
i=0
while [ "$i" -lt 30 ]; do                  # SWIM sees B and C one after the other: A may split again twice
    nc=$(count "$d/la.log" '^\[ark-depo\] check ')
    echo "ark heir check" >&3
    wait_more "$d/la.log" '^\[ark-depo\] check ' 20 "$nc"
    k=0; while [ "$k" -lt 20 ] && [ "$(lastdep | cut -d'|' -f1)" != 3 ]; do sleep 0.5; k=$((k + 1)); done
    [ "$(lastdep | cut -d'|' -f2)" = "3 4 5 " ] && break
    sleep 5; i=$((i + 1))
done
DP2=$(lastdep | cut -d'|' -f3)
NODES=$(lastdep | cut -d'|' -f2)
EP=$(echo "$DP2" | sed -n 's/.* epoch=\([0-9]*\) .*/\1/p')
K2=$(key)
wait_for "$d/ld.log" "\\[ark-cust\\] kept owner=0 .*epoch=$EP" 40; wait_for "$d/le.log" "\\[ark-cust\\] kept owner=0 .*epoch=$EP" 20
offer 3; offer 4
echo "ark heir clock 180" >&6; echo "ark heir clock 180" >&7
wait_for "$d/ld.log" '\[ark-cust\] clock' 10; wait_for "$d/le.log" '\[ark-cust\] clock' 10
got 3; got 4
if echo "$DP2" | grep -q 'n=3 k=2 ' && [ "${EP:-0}" -ge 2 ] && [ "$NODES" = "3 4 5 " ] && [ -n "$K2" ] && [ "$K2" != "$K1" ] \
   && ans 3 | grep -q " got x=1 k=2 heir=${K2:0:16}" && ans 4 | grep -q " got x=2 k=2 heir=${K2:0:16}"; then
    ok P2 "B C dead: a new key over D E G (epoch $EP); F holds its shares from D and E beside the old two"
else red P2 "deposit='$DP2' nodes='$NODES' d='$(ans 3)' e='$(ans 4)' key=${K2:0:16}"; fi

# P3
nr=$(count "$d/lf.log" '\[ark-claim\] recover owner=0 ')
ng=$(count "$d/lf.log" '^\[ark-heir\] restore (done|error)')
echo "ark heir recover 0" >&9
wait_more "$d/lf.log" '\[ark-claim\] recover owner=0 ' 20 "$nr"
R3=$(clean "$d/lf.log" | grep -a '\[ark-claim\] recover owner=0 ' | tail -1)
echo "$R3" | grep -q 'recovered' && wait_more "$d/lf.log" '^\[ark-heir\] restore (done|error)' 90 "$ng"
G1=$(count "$d/lf.log" "^\\[ark-heir\\] got no=1 seq=2 len=[0-9]+ sha256=$S1")
if [ -n "$K2" ] && echo "$R3" | grep -q "recovered shares=2 heir=${K2:0:16}" && [ -n "$S1" ] && [ "$G1" -ge 1 ]; then
    ok P3 "recover gave A's new heir key (not the old one) and F read no=1"
else red P3 "recover='$R3' key=${K2:0:16} no=1 $G1"; fi

for f in 3 6 7 8 9; do echo "quit" >&$f 2>/dev/null; done
reds="$(echo $bad)"
if [ -n "${ARK_EP_EXPECT_RED:-}" ]; then
    if [ "$reds" = "$ARK_EP_EXPECT_RED" ]; then say "NC RED as expected ($reds)"; exit 0; fi
    say "NC FAIL: red on '$reds', want '$ARK_EP_EXPECT_RED'"; exit 1
fi
if [ -z "$reds" ]; then say "ALL PASS"; exit 0; fi
say "RED ($reds)"; exit 1
