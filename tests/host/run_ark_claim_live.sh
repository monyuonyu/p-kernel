#!/bin/bash
# ===========================================================================
# run_ark_claim_live.sh - 30-module/ark-handover.md §8 4c-3b: the heir offers
# (`ark heir claim <owner> <custodian>`), each custodian waits W by its own
# clock (ark_heir: H2-H4) and then gives its share wrapped to the heir's key
# (AKSG); the heir combines (`ark heir recover <owner>`) and compares the key
# with the heir key the owner signed (arkd_recover + AKSL).
# Relay + 5 nodes: A (node 0, the owner), B C D (1 2 3, custodians), E (4, the
# heir: A names E's ark public key in `ark heir set`).
# The lines (fixed before the code, 2026-12-14, ark-handover.md):
#  R1  offers before W: B C D answer wait days=180; recover is few
#  R2  B's and C's clocks +180 days, offer again: two shares come, recover
#      gives A's `ark heir key`
#  R3  after E's offer to D, A writes a new record and `ark heir life`; D's
#      clock +180 days, offer again: no share, the wait starts over (days=180)
#  R4  B (not an heir) offers to C: refused
#  R5  (4c-3c) R2's recover also reads A's chain from the head in A's signed
#      note with the key given back: the heir record no=1 seq=2 with A's sum,
#      not the self record no=0 (checked right after R2, printed in run order)
#  R6  (4c-4) A writes a new heir record no=3 without `ark heir life`: B and C
#      keep a newer note by themselves, E's next offer to B waits 180 days
#      again, and after +180 more days E's recover reads no=3 (A's sum)
#  R8  (ARK-ROTATE-HEAD, run before R7) A does `ark heir rotate` by hand and
#      writes a record before depositing again: the note that goes out by
#      itself is still for the deposited (old) key, so it must carry the old
#      chain's head; after +180 days E's recover with the old key reads no=3
#      again (the head of the new chain does not open with it)
#  R7  (4c-5) A clears the heir without `life`: C keeps a note with no heirs
#      by itself, and E offering C again is refused
# Build with -DARK_CUST_TEST_CLOCK (`ark heir clock <days>`). Negatives:
# -DARKH_NC_NO_WAIT -> R1 R3, -DARKH_NC_NO_NEWER -> R3,
# -DARK_HEIR_NC_SELF_TOO -> R5, -DARK_LIFE_NC_NO_AUTO -> R6, -DARK_CUST_NC_CLEAR_SILENT -> R7,
# -DARK_ROT_NC_NEW_HEAD -> R8
# (ARK_CLAIM_EXPECT_RED).
# Usage: tests/host/run_ark_claim_live.sh (ARK_CLAIM_BIN: default boot/linux_x86_64/p-kernel)
# Output: [ark-claim-live] ALL PASS (0) / RED (1); with ARK_CLAIM_EXPECT_RED: NC
# RED as expected (0) / NC FAIL (1). ~3 min.
# ===========================================================================
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BIN="${ARK_CLAIM_BIN:-$ROOT/boot/linux_x86_64/p-kernel}"
[ -x "$BIN" ] || { echo "[ark-claim-live] FAIL: no binary $BIN"; exit 1; }
d=$(mktemp -d)
PA=; PB=; PC=; PD=; PE=; RP=
trap 'if [ -n "${ARK_CLAIM_KEEP:-}" ]; then cp -r "$d" "$ARK_CLAIM_KEEP"; fi; kill $PA $PB $PC $PD $PE $RP 2>/dev/null; rm -rf "$d"' EXIT
bad=""
say() { echo "[ark-claim-live] $1"; }
clean() { tr -d '\r' < "$1" | sed 's/^\(p-kernel> \)*//'; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
count() { clean "$1" | grep -acE "$2"; }
wait_more() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do [ "$(count "$1" "$2")" -gt "$4" ] && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
red() { bad="$bad $1"; say "FAIL $1: $2"; }
ok()  { say "PASS $1: $2"; }

RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
PORT="${ARK_CLAIM_PORT:-7767}"
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & RP=$!
sleep 1
node() {  # <id> <tag> <dir>
    exec env PKERNEL_NODE_ID="$1" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$d/$3" \
        PKERNEL_RELAY="127.0.0.1:$PORT" timeout 500 "$BIN" < "$d/f$2" >> "$d/l$2.log" 2>&1
}
mkdir -p "$d/da" "$d/db" "$d/dc" "$d/dd" "$d/de"
mkfifo "$d/fa" "$d/fb" "$d/fc" "$d/fd" "$d/fe"
node 1 a da & PA=$!; exec 7<>"$d/fa"
node 2 b db & PB=$!; exec 8<>"$d/fb"
node 3 c dc & PC=$!; exec 9<>"$d/fc"
node 4 d dd & PD=$!; exec 6<>"$d/fd"
node 5 e de & PE=$!; exec 5<>"$d/fe"
for t in a b c d e; do wait_for "$d/l$t.log" 'P2 version DAG ready' 90; done
sleep 8
echo "ark rec new 1 hello from a" >&7
echo "ark rec new 1 hello from b" >&8
echo "ark rec new 1 hello from c" >&9
echo "ark rec new 1 hello from d" >&6
echo "ark rec new 1 hello from e" >&5
sleep 3
echo "ark heir key" >&7
wait_for "$d/la.log" '\[ark-heir\] key [0-9a-f]{64}' 20
HK=$(clean "$d/la.log" | sed -n 's/.*\[ark-heir\] key \([0-9a-f]\{64\}\).*/\1/p' | tail -1)
echo "ark peer self" >&5
wait_for "$d/le.log" '\[ark-peer\] self node 4 ark [0-9a-f]{64}' 20
EK=$(clean "$d/le.log" | sed -n 's/.*\[ark-peer\] self node 4 ark \([0-9a-f]\{64\}\).*/\1/p' | tail -1)
echo "ark peer ask 0" >&8; echo "ark peer ask 0" >&9; echo "ark peer ask 0" >&6; echo "ark peer ask 0" >&5
for t in b c d e; do wait_for "$d/l$t.log" '\[ark-peer\] ask 0: ' 30; done
for p in 1 2 3; do echo "ark peer ask $p" >&7; wait_for "$d/la.log" "\\[ark-peer\\] ask $p: " 30; done
echo "ark heir set $EK" >&7
wait_for "$d/la.log" '\[ark-heir\] (set|usage|error)' 20
# 4c-3c: a record for the heir (no=1, vis heir -> seq 2) before the deposit: its AKSH is the head
echo "ark rec new 1 for my heir zq7k here" >&7; sleep 0.5
echo "ark rec vis 1 heir" >&7; sleep 0.5
echo "ark rec sum 1" >&7
wait_for "$d/la.log" '\[ark-rec\] sum no=1 seq=2 ' 20
echo "ark rec sync" >&7
wait_for "$d/la.log" '\[ark-rec\] sync (done|:)' 120
S1=$(clean "$d/la.log" | grep -aoE '\[ark-rec\] sum no=1 seq=2 len=[0-9]+ sha256=[0-9a-f]{64}' | grep -oE '[0-9a-f]{64}$' | tail -1)
echo "ark heir deposit" >&7
for t in b c d; do wait_for "$d/l$t.log" '\[ark-cust\] kept owner=0 ' 60; done

ans() { clean "$d/le.log" | grep -a "\[ark-claim\] from=$1 owner=0 " | tail -1; }
na() { count "$d/le.log" "\\[ark-claim\\] from=$1 owner=0 "; }
offer() {  # <custodian>: offer and wait for a new answer from it
    local c; c=$(na "$1"); echo "ark heir claim 0 $1" >&5; wait_more "$d/le.log" "\\[ark-claim\\] from=$1 owner=0 " 30 "$c"; }

# R1
for c in 1 2 3; do offer "$c"; done
nr=$(count "$d/le.log" '\[ark-claim\] recover owner=0 ')
echo "ark heir recover 0" >&5
wait_more "$d/le.log" '\[ark-claim\] recover owner=0 ' 20 "$nr"
R1=$(clean "$d/le.log" | grep -a '\[ark-claim\] recover owner=0 ' | tail -1)
if ans 1 | grep -q 'wait days=180' && ans 2 | grep -q 'wait days=180' && ans 3 | grep -q 'wait days=180' && echo "$R1" | grep -q ' few '; then
    ok R1 "B C D wait 180 days, recover few"
else red R1 "b='$(ans 1)' c='$(ans 2)' d='$(ans 3)' recover='$R1'"; fi

# R2
echo "ark heir clock 180" >&8; echo "ark heir clock 180" >&9
wait_for "$d/lb.log" '\[ark-cust\] clock' 10; wait_for "$d/lc.log" '\[ark-cust\] clock' 10
offer 1; offer 2
nr=$(count "$d/le.log" '\[ark-claim\] recover owner=0 ')
echo "ark heir recover 0" >&5
wait_more "$d/le.log" '\[ark-claim\] recover owner=0 ' 20 "$nr"
R2=$(clean "$d/le.log" | grep -a '\[ark-claim\] recover owner=0 ' | tail -1)
if ans 1 | grep -q " got x=1 k=2 heir=${HK:0:16}" && ans 2 | grep -q " got x=2 k=2 heir=${HK:0:16}" \
   && [ -n "$HK" ] && echo "$R2" | grep -q "recovered shares=2 heir=${HK:0:16}"; then
    ok R2 "B C released after 180 days, recover gave A's heir key"
else red R2 "b='$(ans 1)' c='$(ans 2)' recover='$R2' key=${HK:0:16}"; fi
# R5 (4c-3c): the same recover read the chain from the signed head with the key given back
wait_for "$d/le.log" '\[ark-heir\] restore (done|error)' 90
G1=$(count "$d/le.log" "^\\[ark-heir\\] got no=1 seq=2 len=[0-9]+ sha256=$S1")
G0=$(count "$d/le.log" '^\[ark-heir\] got no=0 ')
RD=$(clean "$d/le.log" | grep -a '\[ark-heir\] restore ' | tail -1)
if [ -n "$S1" ] && [ "$G1" -ge 1 ] && [ "$G0" = 0 ] && echo "$RD" | grep -qE 'restore done versions=[1-9]'; then
    ok R5 "E read A's heir record (no=1, sum = A's) with the key given back; the self record no=0 not"
else red R5 "no=1 $G1 no=0 $G0 sum='${S1:0:16}' last='$RD'"; fi

# R3
nd=$(count "$d/ld.log" '\[ark-cust\] kept owner=0 ')
echo "ark rec new 1 a new day for a" >&7; sleep 3
echo "ark heir life" >&7
wait_more "$d/ld.log" '\[ark-cust\] kept owner=0 ' 40 "$nd"
echo "ark heir clock 180" >&6; wait_for "$d/ld.log" '\[ark-cust\] clock' 10
offer 3
if ans 3 | grep -q 'wait days=180' && [ "$(clean "$d/le.log" | grep -ac '\[ark-claim\] from=3 owner=0  *got')" = 0 ]; then
    ok R3 "D: a newer version dropped the offer, the new one waits 180 days again"
else red R3 "d='$(ans 3)'"; fi

# R4
nb=$(count "$d/lb.log" '\[ark-claim\] from=2 owner=0 ')
echo "ark heir claim 0 2" >&8
wait_more "$d/lb.log" '\[ark-claim\] from=2 owner=0 ' 30 "$nb"
R4=$(clean "$d/lb.log" | grep -a '\[ark-claim\] from=2 owner=0 ' | tail -1)
if echo "$R4" | grep -q ' refused'; then ok R4 "B is not an heir: refused"
else red R4 "b='$R4'"; fi

# R6 (4c-4): A writes a new heir record and does NOT say `ark heir life`. The note goes
# out by itself: B and C keep a newer note, E's next offer to B waits 180 days again,
# and after B's and C's clocks +180 more days E's recover reads the new record no=3
nb=$(count "$d/lb.log" '\[ark-cust\] kept owner=0 '); nc=$(count "$d/lc.log" '\[ark-cust\] kept owner=0 ')
echo "ark rec new 1 the second note qx9w for my heir" >&7; sleep 0.5
echo "ark rec vis 3 heir" >&7; sleep 0.5
echo "ark rec sum 3" >&7
wait_for "$d/la.log" '\[ark-rec\] sum no=3 seq=2 ' 20
ns=$(count "$d/la.log" '\[ark-rec\] sync (done|:)')
echo "ark rec sync" >&7
wait_more "$d/la.log" '\[ark-rec\] sync (done|:)' 120 "$ns"
S3=$(clean "$d/la.log" | grep -aoE '\[ark-rec\] sum no=3 seq=2 len=[0-9]+ sha256=[0-9a-f]{64}' | grep -oE '[0-9a-f]{64}$' | tail -1)
K6=0; wait_more "$d/lb.log" '\[ark-cust\] kept owner=0 ' 40 "$nb" && wait_more "$d/lc.log" '\[ark-cust\] kept owner=0 ' 20 "$nc" && K6=1
offer 1; W6=$(ans 1)
echo "ark heir clock 180" >&8; echo "ark heir clock 180" >&9; sleep 1
offer 1; offer 2
ng=$(count "$d/le.log" '^\[ark-heir\] restore (done|error)')
nr=$(count "$d/le.log" '\[ark-claim\] recover owner=0 ')
echo "ark heir recover 0" >&5
wait_more "$d/le.log" '\[ark-claim\] recover owner=0 ' 20 "$nr"
wait_more "$d/le.log" '^\[ark-heir\] restore (done|error)' 90 "$ng"
G3=$(count "$d/le.log" "^\\[ark-heir\\] got no=3 seq=2 len=[0-9]+ sha256=$S3")
if [ "$K6" = 1 ] && echo "$W6" | grep -q 'wait days=180' && [ -n "$S3" ] && [ "$G3" -ge 1 ]; then
    ok R6 "no 'life': B and C kept the newer note by themselves, B's wait started over, E read no=3"
else red R6 "kept=$K6 b='$W6' no=3 $G3 sum='${S3:0:16}'"; fi

# R8 (ARK-ROTATE-HEAD): A rotates the heir key by hand and, before depositing again,
# writes a record. The note goes out by itself for the deposit (the old key, epoch 1):
# its head must be the old chain's. E offers B and C again (the newer note restarts
# the wait), +180 days, recover with the shares (the old key) reads no=3 again
nb=$(count "$d/lb.log" '\[ark-cust\] kept owner=0 '); nc=$(count "$d/lc.log" '\[ark-cust\] kept owner=0 ')
echo "ark heir rotate" >&7
wait_for "$d/la.log" '\[ark-heir\] (rotated key|rotate error)' 30
RT=$(clean "$d/la.log" | grep -a '\[ark-heir\] rotate' | tail -1)
echo "ark rec new 1 after the rotate" >&7
K8=0; wait_more "$d/lb.log" '\[ark-cust\] kept owner=0 ' 40 "$nb" && wait_more "$d/lc.log" '\[ark-cust\] kept owner=0 ' 20 "$nc" && K8=1
offer 1; offer 2
echo "ark heir clock 180" >&8; echo "ark heir clock 180" >&9; sleep 1
offer 1; offer 2
g3=$(count "$d/le.log" "^\\[ark-heir\\] got no=3 seq=2 len=[0-9]+ sha256=$S3")
ng=$(count "$d/le.log" '^\[ark-heir\] restore (done|error)')
nr=$(count "$d/le.log" '\[ark-claim\] recover owner=0 ')
echo "ark heir recover 0" >&5
wait_more "$d/le.log" '\[ark-claim\] recover owner=0 ' 20 "$nr"
wait_more "$d/le.log" '^\[ark-heir\] restore (done|error)' 90 "$ng"
G8=$(count "$d/le.log" "^\\[ark-heir\\] got no=3 seq=2 len=[0-9]+ sha256=$S3")
RD8=$(clean "$d/le.log" | grep -a '^\[ark-heir\] restore ' | tail -1)
if echo "$RT" | grep -q 'rotated key' && [ "$K8" = 1 ] && [ -n "$S3" ] && [ "$G8" -gt "$g3" ] \
   && echo "$RD8" | grep -q 'restore done'; then
    ok R8 "after a rotate by hand, the note for the old deposit carried the old head: E read no=3 again"
else red R8 "rotate='$RT' kept=$K8 no=3 $g3->$G8 last='$RD8'"; fi

# R7 (4c-5): A clears the heir (`ark heir clear`, no `life`). C keeps a newer note with no
# heirs by itself, and E (C released to E in R6, the clock is past W) offering again is refused
nc=$(count "$d/lc.log" '\[ark-cust\] kept owner=0 ')
echo "ark heir clear" >&7
wait_for "$d/la.log" '\[ark-heir\] cleared' 20
K7=0; wait_more "$d/lc.log" '\[ark-cust\] kept owner=0 ' 40 "$nc" && K7=1
offer 2; A7=$(ans 2)
if [ "$K7" = 1 ] && echo "$A7" | grep -q ' refused'; then
    ok R7 "the heir cleared without 'life': C kept the note by itself, E's offer is refused"
else red R7 "kept=$K7 c='$A7'"; fi

for f in 7 8 9 6 5; do echo "quit" >&$f 2>/dev/null; done
reds="$(echo $bad)"
if [ -n "${ARK_CLAIM_EXPECT_RED:-}" ]; then
    if [ "$reds" = "$ARK_CLAIM_EXPECT_RED" ]; then say "NC RED as expected ($reds)"; exit 0; fi
    say "NC FAIL: red on '$reds', want '$ARK_CLAIM_EXPECT_RED'"; exit 1
fi
if [ -z "$reds" ]; then say "ALL PASS"; exit 0; fi
say "RED ($reds)"; exit 1
