#!/bin/bash
# ===========================================================================
# run_ark_move_live.sh - K2 of 30-module/research/ark-keys-recovery.md: the
# owner's device breaks, the owner comes back on another one with the
# written-down key (`ark key import`) and says so (`ark key back`).
# Relay + A (node 0, the owner), B C D (1 2 3, custodians), E (4, the heir).
# A2 = the owner on a new device with the same number, A3 = on another new device
# with another number (node 6: a device that is not told its number gets a new one).
# The lines (fixed before the code, 2026-12-27):
#  M1  E's offer waits at B and C (80 days left); A breaks; A2 imports the key and
#      says `ark key back`; +100 days later E gets nothing: B and C answer
#      wait days=180 (without K2's repair: the shares, E "inherits" from a living owner)
#  M2  the owner is gone again before depositing anew: +180 days, E gets the shares
#      of the old deposit and recovers the OLD heir key (the note under the broken
#      device's key still counts at the heir). Green before the repair as well
#  M3  A2 deposits anew: B C D keep owner=0 with A2's heir key, though A2 counts its
#      notes from 1 and A had come further. C's person had already typed `ark peer
#      forget 0` and `ask 0` (what the console says to a refused key): C has A2's key
#      before the proof, and still the old numbers
#  M4  after the wait E recovers A2's heir key
#  M5  (its own fleet) A breaks; A3 (another number) says `ark key back`: E's offer
#      for owner 0, already past its wait, gets no share: wait days=180
#  M6  A3 deposits under its own number 60 days later: that is a sign of life for
#      owner 0's old deposit too (wait days=180 again, not 120)
#  M7  D, who is not the owner, says `ark key back`: B knows no such ark key, and
#      E's waiting offer keeps its clock
#  M8  D was off when the owner came back; started again, it is told by itself
# Build with -DARK_CUST_TEST_CLOCK (`ark heir clock <days>`). Negatives
# (ARK_MOVE_EXPECT_RED): -DARKH_NC_ALIVE_KEEPS, -DARKL_NC_MOVE_NUMS,
# -DARK_CUST_NC_NO_WAS, -DARK_CUST_NC_NO_LINK, -DARK_BACK_NC_ONCE (which lines: ci.yml).
# Two fleets that share nothing, side by side: `same` (M1 M8 M7 M2 M3 M4) and `other`
# (M5 M6).
# Usage: tests/host/run_ark_move_live.sh [same|other] (default: both;
# ARK_MOVE_BIN: default boot/linux_x86_64/p-kernel)
# Output: [ark-move-live] ALL PASS (0) / RED (1); with ARK_MOVE_EXPECT_RED: NC RED
# as expected (0) / NC FAIL (1). ~2 min.
# ===========================================================================
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BIN="${ARK_MOVE_BIN:-$ROOT/boot/linux_x86_64/p-kernel}"
[ -x "$BIN" ] || { echo "[ark-move-live] FAIL: no binary $BIN"; exit 1; }
say() { echo "[ark-move-live] $1"; }
verdict() {  # <reds>
    if [ -n "${ARK_MOVE_EXPECT_RED:-}" ]; then
        if [ "$1" = "$ARK_MOVE_EXPECT_RED" ]; then say "NC RED as expected ($1)"; exit 0; fi
        say "NC FAIL: red on '$1', want '$ARK_MOVE_EXPECT_RED'"; exit 1
    fi
    if [ -z "$1" ]; then say "ALL PASS"; exit 0; fi
    say "RED ($1)"; exit 1
}
[ -x "$ROOT/relay/relay" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
PORT="${ARK_MOVE_PORT:-7771}"
PART="${1:-both}"
if [ "$PART" = both ]; then
    o=$(mktemp -d); trap 'rm -rf "$o"' EXIT
    "$0" same > "$o/same" 2>&1 & p1=$!
    ARK_MOVE_PORT=$((PORT + 1)) "$0" other > "$o/other" 2>&1 & p2=$!
    wait "$p1"; wait "$p2"
    cat "$o/same" "$o/other" | grep -av '^\[ark-move-live\] \(ALL PASS\|RED\|NC \)'
    # a part that ended early has not said how each of its lines went
    n=$(cat "$o/same" "$o/other" | grep -acE '^\[ark-move-live\] (PASS|FAIL) M[1-8]: ')
    [ "$n" = 8 ] || { say "FAIL: $n of 8 lines came"; exit 1; }
    verdict "$(cat "$o/same" "$o/other" | sed -n 's/^\[ark-move-live\] FAIL \(M[1-8]\): .*/\1/p' | tr '\n' ' ' | sed 's/ $//')"
fi
d=$(mktemp -d)
PA=; PB=; PC=; PD=; PE=; PA2=; PA3=; RP=
trap 'if [ -n "${ARK_MOVE_KEEP:-}" ]; then cp -r "$d" "$ARK_MOVE_KEEP.$PART"; fi; kill $PA $PB $PC $PD $PE $PA2 $PA3 $RP 2>/dev/null; rm -rf "$d"' EXIT
bad=""
clean() { tr -d '\r' < "$1" | sed 's/^\(p-kernel> \)*//'; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
count() { clean "$1" | grep -acE "$2"; }
wait_more() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do [ "$(count "$1" "$2")" -gt "$4" ] && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
red() { bad="$bad $1"; say "FAIL $1: $2"; }
ok()  { say "PASS $1: $2"; }

RELAY="$ROOT/relay/relay"
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & RP=$!
sleep 1
node() {  # <id> <tag> <dir>
    exec env PKERNEL_NODE_ID="$1" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$d/$3" \
        PKERNEL_RELAY="127.0.0.1:$PORT" timeout 700 "$BIN" < "$d/f$2" >> "$d/l$2.log" 2>&1
}
for t in a b c d e a2 a3; do mkdir -p "$d/d$t"; mkfifo "$d/f$t"; : > "$d/l$t.log"; done
node 1 a da & PA=$!; exec 7<>"$d/fa"
node 2 b db & PB=$!; exec 8<>"$d/fb"
node 3 c dc & PC=$!; exec 9<>"$d/fc"
node 4 d dd & PD=$!; exec 6<>"$d/fd"
node 5 e de & PE=$!; exec 5<>"$d/fe"
for t in a b c d e; do wait_for "$d/l$t.log" 'P2 version DAG ready' 90; done
sleep 8
for f in 7 8 9 6 5; do echo "ark rec new 1 hello" >&$f; done
sleep 3
heirkey() {  # <fd> <log>: the node's heir public key
    echo "ark heir key" >&"$1"; wait_for "$2" '\[ark-heir\] key [0-9a-f]{64}' 20
    clean "$2" | sed -n 's/.*\[ark-heir\] key \([0-9a-f]\{64\}\).*/\1/p' | tail -1; }
give() {  # <fd> <log>: ask B C D, name E, deposit
    local p; for p in 1 2 3; do echo "ark peer ask $p" >&"$1"; wait_for "$2" "\\[ark-peer\\] ask $p: " 30; done
    echo "ark heir set $EK" >&"$1"; wait_for "$2" '\[ark-heir\] (set|usage|error)' 20
    echo "ark heir deposit" >&"$1"; wait_for "$2" '\[ark-life\] (sent|not sent)' 30; }
HK=$(heirkey 7 "$d/la.log")
echo "ark peer self" >&5
wait_for "$d/le.log" '\[ark-peer\] self node 4 ark [0-9a-f]{64}' 20
EK=$(clean "$d/le.log" | sed -n 's/.*\[ark-peer\] self node 4 ark \([0-9a-f]\{64\}\).*/\1/p' | tail -1)
echo "ark peer ask 0" >&8; echo "ark peer ask 0" >&9; echo "ark peer ask 0" >&6; echo "ark peer ask 0" >&5
for t in b c d e; do wait_for "$d/l$t.log" '\[ark-peer\] ask 0: ' 30; done
give 7 "$d/la.log"
for t in b c d; do wait_for "$d/l$t.log" '\[ark-cust\] kept owner=0 ' 60; done
# A comes further: more versions, more notes (each version sends one)
for i in 1 2 3 4 5; do echo "ark rec new 1 day $i of a" >&7; sleep 1; done
wait_for "$d/lb.log" '\[ark-cust\] kept owner=0 seq=6 ' 40; wait_for "$d/lc.log" '\[ark-cust\] kept owner=0 seq=6 ' 20

ans() { clean "$d/le.log" | grep -a "\[ark-claim\] from=$1 owner=${2:-0} " | tail -1; }
offer() {  # <custodian> [owner]: offer and wait for a new answer from it
    local o="${2:-0}" c; c=$(count "$d/le.log" "\\[ark-claim\\] from=$1 owner=$o "); echo "ark heir claim $o $1" >&5
    wait_more "$d/le.log" "\\[ark-claim\\] from=$1 owner=$o " 30 "$c"; }
clock() {  # <days>: B's and C's clocks on
    local b c; b=$(count "$d/lb.log" '\[ark-cust\] clock'); c=$(count "$d/lc.log" '\[ark-cust\] clock')
    echo "ark heir clock $1" >&8; echo "ark heir clock $1" >&9
    wait_more "$d/lb.log" '\[ark-cust\] clock' 10 "$b"; wait_more "$d/lc.log" '\[ark-cust\] clock' 10 "$c"; }
recover() {  # -> R
    local n; n=$(count "$d/le.log" '\[ark-claim\] recover owner=0 ')
    echo "ark heir recover 0" >&5; wait_more "$d/le.log" '\[ark-claim\] recover owner=0 ' 20 "$n"
    R=$(clean "$d/le.log" | grep -a '\[ark-claim\] recover owner=0 ' | tail -1); }
back() {  # <fd> <log>: import the key; tell B, C and E by number until each has answered (a
          # node just started reaches nobody yet), then the plain form
    local p i; echo "ark key import $KEY" >&"$1"; wait_for "$2" '\[ark-key\] import ' 20
    [ -z "${3:-}" ] || "$3"
    for p in 1 2 4; do                                     # E holds no deposit: it cannot prove its answer
        local kn=knows; [ "$p" = 4 ] && kn="says it knows"
        for i in 1 2 3 4 5 6; do
            grep -aq "\[ark-back\] node $p: $kn" "$2" && break
            local n; n=$(count "$2" '\[ark-back\] done '); echo "ark key back $p" >&"$1"
            wait_more "$2" '\[ark-back\] (done |no )|usage' 12 "$n" || break 2
        done
    done
    p=$(count "$2" 'this device tells the others'); echo "ark key back" >&"$1"
    wait_more "$2" 'this device tells the others' 40 "$p"; }
stop() { kill "$1" 2>/dev/null; wait "$1" 2>/dev/null; sleep 1; }
W180='wait days=180'

KEY=$(od -An -v -tx1 "$d/da/ark.key" | tr -d ' \n')
offer 1; offer 2
O1="$(ans 1) / $(ans 2)"
stop "$PA"; PA=
if [ "$PART" = same ]; then
clock 100
stop "$PD"; PD=
node 1 a2 da2 & PA2=$!; exec 7<>"$d/fa2"
wait_for "$d/la2.log" 'P2 version DAG ready' 90
repin() {  # C's person takes A2's key by hand (A2 may not be seen yet: again)
    local i; for i in 1 2 3 4 5 6; do
        echo "ark peer forget 0" >&9; echo "ark peer ask 0" >&9
        wait_for "$d/lc.log" '\[ark-peer\] forgot 0' 10
        F=$(count "$d/lc.log" '\[ark-peer\] ask 0: NEW ark'); [ "$F" -ge 2 ] && return
        wait_more "$d/lc.log" '\[ark-peer\] ask 0: ' 12 "$i"
        F=$(count "$d/lc.log" '\[ark-peer\] ask 0: NEW ark'); [ "$F" -ge 2 ] && return
    done; }
F=0
back 7 "$d/la2.log" repin
clean "$d/la2.log" | grep -a '\[ark-back\]' | sed 's/^/    A2: /'

# M1
clock 100; offer 1; offer 2
if echo "$O1" | grep -q "$W180.*$W180" && ans 1 | grep -q "$W180" && ans 2 | grep -q "$W180"; then
    ok M1 "the owner back on a new device stopped the offer; a new one waits 180 days"
else red M1 "before='$O1' b='$(ans 1)' c='$(ans 2)'"; fi

# M8: a new process on D's own data
up=$(count "$d/ld.log" 'P2 version DAG ready'); hd=$(count "$d/ld.log" '\[ark-back\] owner is on node=0 ')
exec 6<>"$d/fd"; node 4 d dd & PD=$!
wait_more "$d/ld.log" 'P2 version DAG ready' 60 "$up"
if wait_more "$d/ld.log" '\[ark-back\] owner is on node=0 ' 60 "$hd"; then ok M8 "D, off at the time, was told when it came back"
else red M8 "d='$(clean "$d/ld.log" | grep -a 'ark-back' | tail -1)'"; fi

# M7
echo "ark key back 1" >&6; wait_for "$d/ld.log" '\[ark-back\] done ' 30
M7=$(clean "$d/ld.log" | grep -a '\[ark-back\] node 1: ' | tail -1)
clock 30; offer 1
if echo "$M7" | grep -q 'does not know' && ans 1 | grep -q 'wait days=150'; then ok M7 "D is not the owner: not known, E's clock goes on"
else red M7 "d='$M7' b='$(ans 1)'"; fi

# M2
clock 180; offer 1; offer 2; recover
if ans 1 | grep -q " got .*heir=${HK:0:16}" && [ -n "$HK" ] && echo "$R" | grep -q "recovered shares=2 heir=${HK:0:16}"; then
    ok M2 "gone again before a new deposit: E recovered the old heir key"
else red M2 "b='$(ans 1)' recover='$R' key=${HK:0:16}"; fi

# M3
HK2=$(heirkey 7 "$d/la2.log")
give 7 "$d/la2.log"
K3=0; for t in b c d; do wait_for "$d/l$t.log" "\\[ark-cust\\] kept owner=0 .*heir=${HK2:0:16}" 30 && K3=$((K3 + 1)); done
if [ "$K3" = 3 ] && [ "$F" -ge 2 ] && [ "$(count "$d/lc.log" 'owner is on node=0 \(known key\)')" -ge 1 ] && [ -n "$HK2" ] && [ "$HK2" != "$HK" ]; then ok M3 "B C D keep the new device's deposit"
else red M3 "kept=$K3 repinned=$F c='$(clean "$d/lc.log" | grep -a "\[ark-cust\] [krs]" | tail -1)' b='$(clean "$d/lb.log" | grep -a '\[ark-cust\] [krs]' | tail -1)'"; fi

# M4
offer 1; offer 2; clock 180; offer 1; offer 2; recover
if [ -n "$HK2" ] && echo "$R" | grep -q "recovered shares=2 heir=${HK2:0:16}"; then ok M4 "E recovered the new device's heir key after the wait"
else red M4 "b='$(ans 1)' recover='$R' key2=${HK2:0:16}"; fi

else
# M5: another number. E's offers are past their wait here
clock 200
node 7 a3 da3 & PA3=$!; exec 7<>"$d/fa3"
wait_for "$d/la3.log" 'P2 version DAG ready' 90
back 7 "$d/la3.log"
clean "$d/la3.log" | grep -a '\[ark-back\]' | sed 's/^/    A3: /'
offer 1; offer 2
if echo "$O1" | grep -q "$W180.*$W180" && ans 1 | grep -q "$W180" && ans 2 | grep -q "$W180"; then ok M5 "back under another number: owner 0's offer is stopped"
else red M5 "b='$(ans 1)' c='$(ans 2)'"; fi

# M6
clock 60
give 7 "$d/la3.log"
K6=0; for t in b c; do wait_for "$d/l$t.log" '\[ark-cust\] kept owner=6 ' 40 && K6=$((K6 + 1)); done
offer 1; offer 2
if [ "$K6" = 2 ] && ans 1 | grep -q "$W180" && ans 2 | grep -q "$W180"; then ok M6 "a note under the new number is a sign of life for the old deposit"
else red M6 "kept=$K6 b='$(ans 1)' c='$(ans 2)'"; fi
fi

for f in 7 8 9 6 5; do echo "quit" >&$f 2>/dev/null; done
verdict "$(echo $bad)"
