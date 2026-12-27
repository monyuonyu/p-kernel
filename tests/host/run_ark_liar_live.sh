#!/bin/bash
# ===========================================================================
# run_ark_liar_live.sh - K2 of 30-module/research/ark-keys-recovery.md with one liar in
# the fleet (audit-334: 100 days after "offers stopped=1" on the owner's screen, the heir
# of a living owner got the shares).
# Relay + A (node 0, the owner), B C (1 2, custodians), D (3, a custodian and the liar:
# ark_liar.py in a scratch copy, never in the product), E (4, the heir).
# The lines (fixed before the repair was run, 2026-12-27):
#  L1  E's offer waits at B and C; A breaks; C is off. A2 = the owner on a new device,
#      while D says all the time, in B's and C's name, "I took your proof": A2's screen
#      says `knows you here now` for B, which did, and not for C
#  L2  C is started again: A2 tells it by itself (at the next try after an answer that was
#      not proven: 10 min; here A2's clock is moved on a day)
#  L3  +100 days: E gets nothing, B and C answer wait days=180
# Build with -DARK_CUST_TEST_CLOCK. Negative (ARK_LIAR_EXPECT_RED):
# -DARK_BACK_NC_BELIEVE (which lines: ci.yml).
# Usage: tests/host/run_ark_liar_live.sh (ARK_LIAR_CFLAGS: the flags of the build in
# boot/linux_x86_64, default -DARK_CUST_TEST_CLOCK)
# Output: [ark-liar-live] ALL PASS (0) / RED (1); with ARK_LIAR_EXPECT_RED: NC RED as
# expected (0) / NC FAIL (1). ~1.5 min.
# ===========================================================================
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BIN="$ROOT/boot/linux_x86_64/p-kernel"
say() { echo "[ark-liar-live] $1"; }
[ -x "$BIN" ] || { say "FAIL: no binary $BIN"; exit 1; }
[ -x "$ROOT/relay/relay" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
PORT="${ARK_LIAR_PORT:-7779}"
d=$(mktemp -d)
PA=; PB=; PC=; PD=; PE=; RP=
trap 'if [ -n "${ARK_LIAR_KEEP:-}" ]; then rm -rf "$d/x"; cp -r "$d" "$ARK_LIAR_KEEP"; fi; kill $PA $PB $PC $PD $PE $RP 2>/dev/null; rm -rf "$d"' EXIT
# the liar: a copy of the tree with its objects, so only what is changed is compiled again
mkdir "$d/x"
tar -C "$ROOT" --exclude=./.git --exclude=./docs --exclude=./android --exclude=./samples -cf - . | tar -C "$d/x" -xf -
python3 "$HERE/ark_liar.py" "$d/x" || { say "FAIL: ark_liar.py does not fit the code"; exit 1; }
make -C "$d/x/boot/linux_x86_64" -j4 EXTRA_CFLAGS="${ARK_LIAR_CFLAGS:--DARK_CUST_TEST_CLOCK}" > "$d/mk.log" 2>&1 \
    || { say "FAIL: the liar does not build"; grep -aE 'error|undefined' "$d/mk.log" | head; exit 1; }
LBIN="$d/x/boot/linux_x86_64/p-kernel"
if cmp -s "$LBIN" "$BIN"; then say "FAIL: the liar is the plain kernel"; exit 1; fi

bad=""
clean() { tr -d '\r' < "$1" | sed 's/^\(p-kernel> \)*//'; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 5 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.2; n=$((n + 1)); done; return 1; }
count() { clean "$1" | grep -acE "$2"; }
wait_more() { local n=0; while [ "$n" -lt "$(( $3 * 5 ))" ]; do [ "$(count "$1" "$2")" -gt "$4" ] && return 0; sleep 0.2; n=$((n + 1)); done; return 1; }
red() { bad="$bad $1"; say "FAIL $1: $2"; }
ok()  { say "PASS $1: $2"; }
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN LIAR_TAKEN
"$ROOT/relay/relay" -p "$PORT" > "$d/relay.log" 2>&1 & RP=$!
sleep 1
node() {  # <id> <tag> <binary> [VAR=value]
    exec env PKERNEL_NODE_ID="$1" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$d/d$2" PKERNEL_RELAY="127.0.0.1:$PORT" \
        ${4:-LIAR_NONE=1} timeout 500 "$3" < "$d/f$2" >> "$d/l$2.log" 2>&1
}
for t in a b c d e a2; do mkdir -p "$d/d$t"; mkfifo "$d/f$t"; : > "$d/l$t.log"; done
node 1 a "$BIN" & PA=$!; exec 7<>"$d/fa"
node 2 b "$BIN" & PB=$!; exec 8<>"$d/fb"
node 3 c "$BIN" & PC=$!; exec 9<>"$d/fc"
node 4 d "$LBIN" & PD=$!; exec 6<>"$d/fd"
node 5 e "$BIN" & PE=$!; exec 5<>"$d/fe"
for t in a b c d e; do wait_for "$d/l$t.log" 'P2 version DAG ready' 90; done
sleep 8
for f in 7 8 9 6 5; do echo "ark rec new 1 hello" >&$f; done
sleep 3
echo "ark peer self" >&5; wait_for "$d/le.log" '\[ark-peer\] self node 4 ark [0-9a-f]{64}' 20
EK=$(clean "$d/le.log" | sed -n 's/.*\[ark-peer\] self node 4 ark \([0-9a-f]\{64\}\).*/\1/p' | tail -1)
for f in 8 9 6 5; do echo "ark peer ask 0" >&$f; done
for t in b c d e; do wait_for "$d/l$t.log" '\[ark-peer\] ask 0: ' 30; done
for p in 1 2 3; do echo "ark peer ask $p" >&7; wait_for "$d/la.log" "\\[ark-peer\\] ask $p: " 30; done
echo "ark heir set $EK" >&7; wait_for "$d/la.log" '\[ark-heir\] (set|usage|error)' 20
echo "ark heir deposit" >&7
for t in b c d; do wait_for "$d/l$t.log" '\[ark-cust\] kept owner=0 ' 60; done
sleep 1
ans() { clean "$d/le.log" | grep -a "\[ark-claim\] from=$1 owner=0 " | tail -1; }
offer() { local c; c=$(count "$d/le.log" "\\[ark-claim\\] from=$1 owner=0 "); echo "ark heir claim 0 $1" >&5
    wait_more "$d/le.log" "\\[ark-claim\\] from=$1 owner=0 " 30 "$c"; }
offer 1; offer 2
O1="$(ans 1) / $(ans 2)"
KEY=$(od -An -v -tx1 "$d/da/ark.key" | tr -d ' \n')
stop() { kill "$1" 2>/dev/null; wait "$1" 2>/dev/null; }
stop "$PA"; PA=; stop "$PC"; PC=; stop "$PD"; PD=
exec 6<>"$d/fd"; node 4 d "$LBIN" LIAR_TAKEN=1 & PD=$!          # it lies from here on
L="$d/la2.log"
node 1 a2 "$BIN" & PA=$!; exec 7<>"$d/fa2"
wait_for "$L" 'P2 version DAG ready' 90
sleep 5
echo "ark key import $KEY" >&7; wait_for "$L" '\[ark-key\] import ' 20
echo "ark key back" >&7; wait_for "$L" 'this device tells the others' 60
for i in 1 2 3 4 5 6; do
    grep -aq "\[ark-back\] node 1: knows" "$L" && break
    n=$(count "$L" '\[ark-back\] done '); echo "ark key back 1" >&7; wait_more "$L" '\[ark-back\] done ' 14 "$n"
done
n=$(count "$L" '\[ark-back\] done '); echo "ark key back 2" >&7; wait_more "$L" '\[ark-back\] done ' 14 "$n"

# L1. The lie did reach A2: it says that something answered in C's name
if echo "$O1" | grep -q 'wait days=180.*wait days=180' && [ "$(count "$L" '\[ark-back\] node 1: knows you here now, offers stopped=1')" -ge 1 ] &&
   [ "$(count "$L" '\[ark-back\] node 2: says it knows')" -ge 1 ] && [ "$(count "$L" '\[ark-back\] node 2: knows')" = 0 ]; then
    ok L1 "B's answer is proven, the one in C's name is not"
else red L1 "before='$O1' a2='$(clean "$L" | grep -a '\[ark-back\]' | cut -c1-90 | tr '\n' '|')'"; fi

# L2
n=$(count "$d/lc.log" 'P2 version DAG ready')
node 3 c "$BIN" & PC=$!; exec 9<>"$d/fc"
wait_more "$d/lc.log" 'P2 version DAG ready' 60 "$n"
echo "ark heir clock 1" >&7
if wait_for "$d/lc.log" '\[ark-back\] owner is on node=0 ' 60; then ok L2 "C, off at the time, was told by A2 when it came back"
else red L2 "c='$(clean "$d/lc.log" | grep -a 'ark-back' | tail -1)' a2='$(clean "$L" | grep -a '\[ark-back\]' | tail -2 | cut -c1-90 | tr '\n' '|')'"; fi

# L3
for f in 8 9; do echo "ark heir clock 200" >&$f; done
wait_for "$d/lb.log" '\[ark-cust\] clock' 10; wait_for "$d/lc.log" '\[ark-cust\] clock' 10
offer 1; offer 2
if ans 1 | grep -q 'wait days=180' && ans 2 | grep -q 'wait days=180'; then ok L3 "the owner is back: E waits anew at both"
else red L3 "b='$(ans 1)' c='$(ans 2)'"; fi

for f in 7 8 9 6 5; do echo "quit" >&$f 2>/dev/null; done
reds="$(echo $bad)"
if [ -n "${ARK_LIAR_EXPECT_RED:-}" ]; then
    if [ "$reds" = "$ARK_LIAR_EXPECT_RED" ]; then say "NC RED as expected ($reds)"; exit 0; fi
    say "NC FAIL: red on '$reds', want '$ARK_LIAR_EXPECT_RED'"; exit 1
fi
if [ -z "$reds" ]; then say "ALL PASS"; exit 0; fi
say "RED ($reds)"; exit 1
