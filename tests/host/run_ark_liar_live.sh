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
# Three fleets side by side, the same lines (2027-01-01):
#  plain  as above
#  late   B is stopped (SIGSTOP) from before `ark key back` until A2's screen says that an answer
#         in B's name was not proven: B's own answer is then later than the 2 s A2 waits after a
#         lie. CI run 53049870325 had the same screen: "not proven", then "offers stopped=0" (its
#         log does not say whether B's answer was late or lost)
#  keeps  B says "taken" with a true proof and stops nothing (ark_liar.py LIAR_KEEPS, the
#         negative of the count in L1): L1 L3 must be red
# Build with -DARK_CUST_TEST_CLOCK. Negative (ARK_LIAR_EXPECT_RED):
# -DARK_BACK_NC_BELIEVE (which lines: ci.yml).
# Usage: tests/host/run_ark_liar_live.sh (ARK_LIAR_CFLAGS: the flags of the build in
# boot/linux_x86_64, default -DARK_CUST_TEST_CLOCK)
# Output: [ark-liar-live] ALL PASS (0) / RED (1); with ARK_LIAR_EXPECT_RED: NC RED as
# expected (0) / NC FAIL (1), the plain fleet only. ~1.5 min.
# ===========================================================================
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BIN="$ROOT/boot/linux_x86_64/p-kernel"
say() { echo "[ark-liar-live] $1"; }
[ -x "$BIN" ] || { say "FAIL: no binary $BIN"; exit 1; }
[ -x "$ROOT/relay/relay" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
PORT="${ARK_LIAR_PORT:-7779}"
ARM="${ARK_LIAR_ARM:-}"                                     # set: this is one fleet of the three
d=$(mktemp -d)
PA=; PB=; PC=; PD=; PE=; RP=
trap 'if [ -n "${ARK_LIAR_KEEP:-}" ]; then rm -rf "$d/x"; cp -r "$d" "$ARK_LIAR_KEEP"; fi; kill $PA $PB $PC $PD $PE $RP 2>/dev/null; rm -rf "$d"' EXIT
if [ -z "$ARM" ]; then
# the liar: a copy of the tree with its objects, so only what is changed is compiled again
mkdir "$d/x"
tar -C "$ROOT" --exclude=./.git --exclude=./docs --exclude=./android --exclude=./samples -cf - . | tar -C "$d/x" -xf -
python3 "$HERE/ark_liar.py" "$d/x" || { say "FAIL: ark_liar.py does not fit the code"; exit 1; }
make -C "$d/x/boot/linux_x86_64" -j4 EXTRA_CFLAGS="${ARK_LIAR_CFLAGS:--DARK_CUST_TEST_CLOCK}" > "$d/mk.log" 2>&1 \
    || { say "FAIL: the liar does not build"; grep -aE 'error|undefined' "$d/mk.log" | head; exit 1; }
LBIN="$d/x/boot/linux_x86_64/p-kernel"
if cmp -s "$LBIN" "$BIN"; then say "FAIL: the liar is the plain kernel"; exit 1; fi
else LBIN="$ARK_LIAR_LBIN"; fi

if [ -z "$ARM" ] && [ -z "${ARK_LIAR_EXPECT_RED:-}" ]; then
    i=0; ps=""
    for a in plain late keeps; do
        ARK_LIAR_ARM=$a ARK_LIAR_LBIN="$LBIN" ARK_LIAR_PORT=$((PORT + i)) ARK_LIAR_KEEP="${ARK_LIAR_KEEP:+$ARK_LIAR_KEEP.$a}" \
            bash "$HERE/run_ark_liar_live.sh" > "$d/arm.$a" 2>&1 & ps="$ps $!"
        i=$((i + 1))
    done
    wait $ps
    out=0
    for a in plain late keeps; do
        sed "s/^/  $a: /" "$d/arm.$a"
        want="reds=()"; [ "$a" = keeps ] && want="reds=(L1 L3)"
        grep -aqF "[ark-liar-live] arm $a $want" "$d/arm.$a" || { say "FAIL arm $a: want $want"; out=1; }
    done
    if [ "$out" = 0 ]; then say "ALL PASS"; else say "RED"; fi
    exit $out
fi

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
if [ "$ARM" = keeps ]; then node 2 b "$LBIN" LIAR_KEEPS=1 & PB=$!; else node 2 b "$BIN" & PB=$!; fi; exec 8<>"$d/fb"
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
# A2 sees B and the liar before anything is typed: `ark key back` asks the peers it sees
sees() { clean "$L" | grep -aE "^ +$1  [A-Z]" | tail -1 | grep -q ALIVE; }
for i in $(seq 1 60); do
    n=$(count "$L" '^\[swim\] probes '); echo "nodes" >&7; wait_more "$L" '^\[swim\] probes ' 5 "$n"
    sees 1 && sees 3 && break
    sleep 1
done
if ! { sees 1 && sees 3; }; then red see "A2 does not see B and D after 60 tries"; fi
echo "ark key import $KEY" >&7; wait_for "$L" '\[ark-key\] import ' 20
[ "$ARM" = late ] && kill -STOP -- "-$PB"                       # timeout's group: it and the kernel
echo "ark key back" >&7
if [ "$ARM" = late ]; then wait_for "$L" '\[ark-back\] node 1: says it knows' 30; late=$?; kill -CONT -- "-$PB"; fi
wait_for "$L" 'this device tells the others' 60
for i in 1 2 3 4 5 6; do
    grep -aq "\[ark-back\] node 1: knows" "$L" && break
    n=$(count "$L" '\[ark-back\] done '); echo "ark key back 1" >&7; wait_more "$L" '\[ark-back\] done ' 14 "$n"
done
n=$(count "$L" '\[ark-back\] done '); echo "ark key back 2" >&7; wait_more "$L" '\[ark-back\] done ' 14 "$n"

# L1. The lie did reach A2: it says that something answered in C's name. B stopped the one offer,
# once, in its own log. A2's screen has that number if the typed ask is the first that B took.
# It is not when B's answer came too late for it ("not proven"), or when B was not seen yet and the
# custody task told it ("told node 1", no number): B, asked again, has nothing left to stop.
back1() { clean "$L" | grep -aE '\[ark-back\] (told )?node 1(:|$)' | sed -n "$1"; }
DROPS=$(clean "$d/lb.log" | grep -a '\[ark-back\] owner is on node=0 ' | sed -n 's/.* dropped=\([0-9]*\).*/\1/p' | grep -vx 0 | tr '\n' ' ')
case "$(back1 1p)" in *": knows you here now"*) SAID=1 ;; *) SAID='[01]' ;; esac
if echo "$O1" | grep -q 'wait days=180.*wait days=180' && [ "$DROPS" = "1 " ] &&
   back1 '/: knows you here now/p' | head -1 | grep -q "offers stopped=$SAID\$" &&
   [ "$(count "$L" '\[ark-back\] node 2: says it knows')" -ge 1 ] && [ "$(count "$L" '\[ark-back\] node 2: knows')" = 0 ]; then
    ok L1 "B's answer is proven, the one in C's name is not"
else red L1 "before='$O1' b stopped='$DROPS' a2='$(clean "$L" | grep -a '\[ark-back\]' | cut -c1-90 | tr '\n' '|')'"; fi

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
if [ "$ARM" = late ] && [ "$late" != 0 ]; then red late "B was stopped, yet A2 never said 'not proven' for it"; fi
reds="$(echo $bad)"
if [ -n "$ARM" ]; then say "arm $ARM reds=($reds)"; [ -z "$reds" ]; exit; fi
if [ -n "${ARK_LIAR_EXPECT_RED:-}" ]; then
    if [ "$reds" = "$ARK_LIAR_EXPECT_RED" ]; then say "NC RED as expected ($reds)"; exit 0; fi
    say "NC FAIL: red on '$reds', want '$ARK_LIAR_EXPECT_RED'"; exit 1
fi
if [ -z "$reds" ]; then say "ALL PASS"; exit 0; fi
say "RED ($reds)"; exit 1
