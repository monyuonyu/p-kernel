#!/bin/bash
# ===========================================================================
# run_ark_recheck.sh - 30-module/ark-handover.md §8 4d-2: `ark heir check` counts the
# custodians of the deposit that SWIM holds ALIVE; when fewer than k+1 are (arkr_need,
# H5) it rotates the heir key (4d-1) and deposits again over the pinned peers that are
# alive. Relay + 6 nodes: A (node 0, the owner), B C D E (1-4, pinned by A), F (5, the
# heir named in `ark heir set`).
# The lines (fixed before the code, 2026-12-15, ark-handover.md "4d の切り方"):
#  Q1  A deposits over B C D E (n=4 k=3 epoch=1); `ark heir check` says alive=4 need=0
#      and the deposit stays epoch 1 with the same heir key
#  Q2  D is killed -9. A's `ark heir check` (asked again until SWIM sees it) says
#      alive=3 need=1, rotates (a new `ark heir key`) and deposits n=3 k=2 epoch=2
#      over B C E only; B C E keep epoch=2 with the new key
#  Q3  F offers to B and C, their clocks +180 days, F offers again: recover gives
#      A's new heir key and reads the heir record no=1 (A's sum)
#  Q4  (4d-3, the weekly clock) no `ark heir check` typed: A's clock +6 days gives no
#      check by itself; +1 more (7 days since the last check) A checks by itself
#  Q5  (the page) GET /ark/heir on A (consent and the key backup done by curl) gives the
#      deposit as `ark heir depo` says it (n, k, epoch, stale) with the checked time, and
#      the custodians alive now: E is killed -9, nobody types a check, and alive goes down
#      by one within 120 s
#  Q6  (the hold) with E dead (2 of n=3 k=2 alive: need=1) A says nothing for 10 s (the
#      week is not over); then A's clock +7 days: by itself A
#      says it looks again in 10 minutes and does NOT check (no new key on a moment's
#      blink of SWIM); +1 day: A checks (alive=2 need=1; 2 pinned alive, not split again)
# Build with -DARK_CUST_TEST_CLOCK. Negatives (ARK_RCK_EXPECT_RED):
#  -DARK_WK_NC_NO_HOLD (checks and splits again at once)       -> Q6
#  -DARK_WK_NC_EVERY (checks on every tick, not weekly)        -> Q4 Q6
#  -DARK_RCK_NC_COUNT_PINNED (counts the pinned, not the alive) -> Q2 Q3 Q5 Q6 (measured 12-15:
#      the old deposit is k=3, two shares do not recover; the first guess said Q2)
#  -DARK_RCK_NC_NO_ROTATE (deposits again with the same key)    -> Q2
#  -DARK_RCK_NC_DEPO_ALL (deposits over every pinned peer, D too: n=4 k=3)
#      -> Q2 Q3 Q4 Q6 (measured 12-18: with the dead D in the deposit it stays short, so the
#      look at 7 days waits its 10 minutes (Q4) and that wait is over by Q6)
# Usage: tests/host/run_ark_recheck.sh (ARK_RCK_BIN: default boot/linux_x86_64/p-kernel)
# Output: [ark-rck] ALL PASS (0) / RED (1); NC RED as expected (0) / NC FAIL (1). ~4 min.
# ===========================================================================
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BIN="${ARK_RCK_BIN:-$ROOT/boot/linux_x86_64/p-kernel}"
[ -x "$BIN" ] || { echo "[ark-rck] FAIL: no binary $BIN"; exit 1; }
d=$(mktemp -d)
PA=; PB=; PC=; PD=; PE=; PF=; RP=
trap 'if [ -n "${ARK_RCK_KEEP:-}" ]; then cp -r "$d" "$ARK_RCK_KEEP"; fi; kill $PA $PB $PC $PD $PE $PF $RP 2>/dev/null; rm -rf "$d"' EXIT
bad=""
say() { echo "[ark-rck] $1"; }
clean() { tr -d '\r' < "$1" | sed 's/^\(p-kernel> \)*//'; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
count() { clean "$1" | grep -acE "$2"; }
wait_more() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do [ "$(count "$1" "$2")" -gt "$4" ] && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
red() { bad="$bad $1"; say "FAIL $1: $2"; }
ok()  { say "PASS $1: $2"; }

RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
PORT="${ARK_RCK_PORT:-7777}"
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & RP=$!
sleep 1
node() {  # <id> <tag> <dir>
    exec env PKERNEL_NODE_ID="$1" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$d/$3" \
        PKERNEL_RELAY="127.0.0.1:$PORT" timeout 700 "$BIN" < "$d/f$2" >> "$d/l$2.log" 2>&1
}
for t in a b c d e f; do mkdir -p "$d/d$t"; mkfifo "$d/f$t"; done
GP=$((PORT + 1))                                # A's page (Q5)
PKERNEL_GALAXY_PORT=$GP node 1 a da & PA=$!; exec 3<>"$d/fa"
node 2 b db & PB=$!; exec 4<>"$d/fb"
node 3 c dc & PC=$!; exec 5<>"$d/fc"
node 4 d dd & PD=$!; exec 6<>"$d/fd"
node 5 e de & PE=$!; exec 7<>"$d/fe"
node 6 f df & PF=$!; exec 8<>"$d/ff"
for t in a b c d e f; do wait_for "$d/l$t.log" 'P2 version DAG ready' 90; done
sleep 8
for f in 3 4 5 6 7 8; do echo "ark rec new 1 hello" >&$f; done
sleep 3
echo "ark peer self" >&8
wait_for "$d/lf.log" '\[ark-peer\] self node 5 ark [0-9a-f]{64}' 20
FK=$(clean "$d/lf.log" | sed -n 's/.*\[ark-peer\] self node 5 ark \([0-9a-f]\{64\}\).*/\1/p' | tail -1)
for f in 4 5 6 7 8; do echo "ark peer ask 0" >&$f; done
for t in b c d e f; do wait_for "$d/l$t.log" '\[ark-peer\] ask 0: ' 30; done
for p in 1 2 3 4; do echo "ark peer ask $p" >&3; wait_for "$d/la.log" "\\[ark-peer\\] ask $p: " 30; done
echo "ark heir set $FK" >&3
wait_for "$d/la.log" '\[ark-heir\] (set|usage|error)' 20
echo "ark rec new 1 for my heir rk4q here" >&3; sleep 0.5
echo "ark rec vis 1 heir" >&3; sleep 0.5
echo "ark rec sum 1" >&3
wait_for "$d/la.log" '\[ark-rec\] sum no=1 seq=2 ' 20
echo "ark rec sync" >&3
wait_for "$d/la.log" '\[ark-rec\] sync (done|:)' 120
S1=$(clean "$d/la.log" | grep -aoE '\[ark-rec\] sum no=1 seq=2 len=[0-9]+ sha256=[0-9a-f]{64}' | grep -oE '[0-9a-f]{64}$' | tail -1)
echo "ark heir deposit" >&3
for t in b c d e; do wait_for "$d/l$t.log" '\[ark-cust\] kept owner=0 ' 60; done
key() {  # waits for its own answer (the first version read an older line while A was busy)
    local c; c=$(count "$d/la.log" '^\[ark-heir\] key [0-9a-f]{64}'); echo "ark heir key" >&3
    wait_more "$d/la.log" '^\[ark-heir\] key [0-9a-f]{64}' 30 "$c"
    clean "$d/la.log" | grep -aoE '^\[ark-heir\] key [0-9a-f]{64}' | grep -oE '[0-9a-f]{64}$' | tail -1; }

# Q1
K1=$(key)
nc=$(count "$d/la.log" '^\[ark-depo\] check ')
echo "ark heir check" >&3
wait_more "$d/la.log" '^\[ark-depo\] check ' 20 "$nc"
C1=$(clean "$d/la.log" | grep -a '^\[ark-depo\] check ' | tail -1)
DP1=$(clean "$d/la.log" | grep -a '^\[ark-depo\] deposited ' | tail -1)
K1b=$(key)
if echo "$DP1" | grep -q 'n=4 k=3 epoch=1' && echo "$C1" | grep -q 'alive=4 .*need=0' && [ -n "$K1" ] && [ "$K1" = "$K1b" ] \
   && [ "$(count "$d/la.log" '^\[ark-depo\] deposited ')" = 1 ]; then
    ok Q1 "n=4 k=3 epoch=1, check alive=4 need=0, nothing changed"
else red Q1 "deposit='$DP1' check='$C1' key ${K1:0:16} -> ${K1b:0:16}"; fi

# Q2
nb=$(count "$d/lb.log" '\[ark-cust\] kept owner=0 '); ncc=$(count "$d/lc.log" '\[ark-cust\] kept owner=0 ')
ne=$(count "$d/le.log" '\[ark-cust\] kept owner=0 ')
kd=$(ps -o pid= --ppid "$PD" 2>/dev/null); kill -9 $kd "$PD" 2>/dev/null; exec 6>&-; wait "$PD" 2>/dev/null; PD=
i=0
while [ "$i" -lt 24 ]; do
    nc=$(count "$d/la.log" '^\[ark-depo\] check ')
    echo "ark heir check" >&3
    wait_more "$d/la.log" '^\[ark-depo\] check ' 20 "$nc"
    clean "$d/la.log" | grep -a '^\[ark-depo\] check ' | tail -1 | grep -q 'need=1' && break
    sleep 5; i=$((i + 1))
done
C2=$(clean "$d/la.log" | grep -a '^\[ark-depo\] check ' | tail -1)
wait_more "$d/la.log" '^\[ark-depo\] deposited ' 30 1
DP2=$(clean "$d/la.log" | grep -a '^\[ark-depo\] deposited ' | tail -1)
K2=$(key)
NODES=$(clean "$d/la.log" | grep -a '^\[ark-depo\] block x=' | tail -3 | sed -n 's/.* node=\([0-9]*\) .*/\1/p' | tr '\n' ' ')
KB=0; wait_more "$d/lb.log" '\[ark-cust\] kept owner=0 .*epoch=2' 40 0 && KB=1
KC=0; wait_more "$d/lc.log" '\[ark-cust\] kept owner=0 .*epoch=2' 20 0 && KC=1
KE=0; wait_more "$d/le.log" '\[ark-cust\] kept owner=0 .*epoch=2' 20 0 && KE=1
if echo "$C2" | grep -q 'alive=3 .*need=1' && echo "$DP2" | grep -q 'n=3 k=2 epoch=2' && [ "$NODES" = "1 2 4 " ] \
   && [ -n "$K2" ] && [ "$K2" != "$K1" ] && [ "$KB$KC$KE" = 111 ]; then
    ok Q2 "D dead: alive=3 need=1, a new heir key, n=3 k=2 epoch=2 over B C E, all three kept it"
else red Q2 "check='$C2' deposit='$DP2' nodes='$NODES' key ${K1:0:16} -> ${K2:0:16} kept B C E $KB$KC$KE"; fi

# Q3
ans() { clean "$d/lf.log" | grep -a "\[ark-claim\] from=$1 owner=0 " | tail -1; }
na() { count "$d/lf.log" "\\[ark-claim\\] from=$1 owner=0 "; }
offer() { local c; c=$(na "$1"); echo "ark heir claim 0 $1" >&8; wait_more "$d/lf.log" "\\[ark-claim\\] from=$1 owner=0 " 30 "$c"; }
# offer after the clock is past W until the share comes (as run_ark_epoch_live.sh): the answer
# to the offer before the clock moved (wait) can come late and be read as the newer one
got() { local i=0; while [ "$i" -lt 8 ]; do offer "$1"; ans "$1" | grep -q " got " && return 0; sleep 2; i=$((i + 1)); done; return 1; }
offer 1; offer 2
echo "ark heir clock 180" >&4; echo "ark heir clock 180" >&5
wait_for "$d/lb.log" '\[ark-cust\] clock' 10; wait_for "$d/lc.log" '\[ark-cust\] clock' 10
got 1; got 2
nr=$(count "$d/lf.log" '\[ark-claim\] recover owner=0 ')
ng=$(count "$d/lf.log" '^\[ark-heir\] restore (done|error)')
echo "ark heir recover 0" >&8
wait_more "$d/lf.log" '\[ark-claim\] recover owner=0 ' 20 "$nr"
wait_more "$d/lf.log" '^\[ark-heir\] restore (done|error)' 90 "$ng"
R3=$(clean "$d/lf.log" | grep -a '\[ark-claim\] recover owner=0 ' | tail -1)
G1=$(count "$d/lf.log" "^\\[ark-heir\\] got no=1 seq=2 len=[0-9]+ sha256=$S1")
if [ -n "$K2" ] && echo "$R3" | grep -q "recovered shares=2 heir=${K2:0:16}" && [ -n "$S1" ] && [ "$G1" -ge 1 ]; then
    ok Q3 "F recovered A's new heir key from B and C and read no=1"
else red Q3 "b='$(ans 1)' c='$(ans 2)' recover='$R3' key=${K2:0:16} no=1 $G1"; fi

# Q4 (4d-3): nobody types `ark heir check`. A's clock +6 days: no check line by itself
# within 12 s; +1 more day (7 since the last check): A checks by itself within 30 s
nq=$(count "$d/la.log" '^\[ark-depo\] check ')
echo "ark heir clock 6" >&3; wait_for "$d/la.log" '\[ark-cust\] clock' 10
sleep 12
Q6=$(count "$d/la.log" '^\[ark-depo\] check ')
echo "ark heir clock 1" >&3
Q7=0; wait_more "$d/la.log" '^\[ark-depo\] check ' 30 "$Q6" && Q7=1
C4=$(clean "$d/la.log" | grep -a '^\[ark-depo\] check ' | tail -1)
if [ "$Q6" = "$nq" ] && [ "$Q7" = 1 ]; then
    ok Q4 "no check by itself at +6 days; at 7 days A checked by itself ($C4)"
else red Q4 "checks $nq -> +6d $Q6, by itself at 7d $Q7, last='$C4'"; fi

# Q5
TK=$(cat "$d/da/galaxy.token" 2>/dev/null)
pg() { curl -s -m 10 -H "X-Galaxy-Token: $TK" "$@"; }
U="http://127.0.0.1:$GP"
MID=$(curl -s -m 10 -D - -o /dev/null "$U/manifesto" | tr -d '\r' | sed -n 's/^[Xx]-[Mm]anifesto-[Ii]d: //p')
pg -d "ack=1&handle=owner&mid=$MID" "$U/profile" > "$d/p1"; 
for _ in $(seq 20); do                        # 503 while the shell or the tick uses the records
    pg -d "" "$U/ark/key/backup" > "$d/p2"; pg -d "" "$U/ark/key/backup/done" > "$d/p3"
    grep -q "^ok" "$d/p3" && break; sleep 1
done
nd=$(count "$d/la.log" '^\[ark-depo\] depo ')
echo "ark heir depo" >&3; wait_more "$d/la.log" '^\[ark-depo\] depo ' 10 "$nd"
L5=$(clean "$d/la.log" | grep -a '^\[ark-depo\] depo ' | tail -1 | sed 's/.* n=\([0-9]*\) k=\([0-9]*\) epoch=\([0-9]*\) .* stale=\([01]\).*/"n":\1,"k":\2,"epoch":\3,"stale":\4/')
J1=$(pg "$U/ark/heir")
A1=$(echo "$J1" | sed -n 's/.*"alive":\([0-9]*\).*/\1/p')
WL='^\[ark-depo\] a week since the last check: .* looking again in 10 minutes'
ne=$(count "$d/la.log" "$WL")                    # before E dies (Q6)
kd=$(ps -o pid= --ppid "$PE" 2>/dev/null); kill -9 $kd "$PE" 2>/dev/null; exec 7>&-; wait "$PE" 2>/dev/null; PE=
A2=$A1; i=0
while [ -n "$A1" ] && [ "$i" -lt 60 ]; do
    J2=$(pg "$U/ark/heir"); A2=$(echo "$J2" | sed -n 's/.*"alive":\([0-9]*\).*/\1/p')
    [ "$A2" = "$((A1 - 1))" ] && break
    sleep 2; i=$((i + 1))
done
if [ -n "$A1" ] && echo "$J1" | grep -qF "$L5" && echo "$J1" | grep -qE '"checked":[1-9][0-9]{8}' && [ "$A2" = "$((A1 - 1))" ]; then
    ok Q5 "the page's deposit is the shell's ($L5), alive $A1 -> $A2 when E died"
else red Q5 "shell='$L5' json='$J1' alive $A1 -> $A2 (mid '${MID:0:8}' done '$(head -c 60 "$d/p3")')"; fi

# Q6: E is dead but the week is not over: several ticks (2 s each) pass and A says nothing.
# Without this wait EVERY was green here when no tick fell between SWIM seeing E dead and
# the clock below (audit-293: red on Q4 only, 1 of 1)
EARLY=0; wait_more "$d/la.log" "$WL" 10 "$ne" && EARLY=1
nw=$(count "$d/la.log" "$WL"); nq=$(count "$d/la.log" '^\[ark-depo\] check ')
echo "ark heir clock 7" >&3
W6=0; wait_more "$d/la.log" "$WL" 12 "$nw" && W6=1
sleep 4
Q6a=$(count "$d/la.log" '^\[ark-depo\] check ')
echo "ark heir clock 1" >&3
Q6b=0; wait_more "$d/la.log" '^\[ark-depo\] check ' 15 "$Q6a" && Q6b=1
C6=$(clean "$d/la.log" | grep -a '^\[ark-depo\] check ' | tail -1)
if [ "$EARLY" = 0 ] && [ "$W6" = 1 ] && [ "$Q6a" = "$nq" ] && [ "$Q6b" = 1 ] && echo "$C6" | grep -q 'alive=2 .*need=1'; then
    ok Q6 "too few alive: A looked again after 10 minutes before checking ($C6)"
else red Q6 "said so before the week $EARLY, after it $W6, checks at once $nq -> $Q6a, checked later $Q6b, last='$C6'"; fi

for f in 3 4 5 7 8; do { echo "quit" >&$f; } 2>/dev/null; done
reds="$(echo $bad)"
if [ -n "${ARK_RCK_EXPECT_RED:-}" ]; then
    if [ "$reds" = "$ARK_RCK_EXPECT_RED" ]; then say "NC RED as expected ($reds)"; exit 0; fi
    say "NC FAIL: red on '$reds', want '$ARK_RCK_EXPECT_RED'"; exit 1
fi
if [ -z "$reds" ]; then say "ALL PASS"; exit 0; fi
say "RED ($reds)"; exit 1
