#!/bin/bash
# ===========================================================================
# tests/host/run_ark_give.sh - ark-handover.md 4e: the shares of the heir key are
# deposited from the page, over the devices the PERSON picked (relay + 5 nodes).
# Fixed before the code.
#  A (node 0, the page) and B C D E (nodes 1..4), each with an ark key.
#  G1  GET /ark/heir/peers lists 1 2 3 4 alive and not pinned (me=0, state idle)
#  G2  refused, and nothing is asked or deposited: no heir chosen (409); then, with an
#      heir: two devices, the same one twice, this node itself, six devices (400)
#  G3  "1 2 3 9" (no node 9): 200, then state=noanswer node=9, and NOTHING is
#      deposited (not over the three that answered: the person asked for four), and 1 2 3
#      are not left pinned (2026-12-18: a later split again would give them a share)
#  G4  E is pinned from the shell too; "1 2 3" from the page: state=done, the deposit is
#      n=3 k=2 over exactly 1 2 3, B C D keep the sign of life and E does not
#  G5  "1 2 4 9" after that: noanswer 9 again, and the pins that were there before this
#      request (1 2 3 4) stay
#  G6  (ARK-RESPLIT-PICKED) D, one of the three picked, dies; `ark heir check`: only 2
#      picked devices run, so it does NOT split again (not over E, pinned but never
#      picked): "pick again", no new deposit, GET /ark/heir says "repick":1
#  G7  "1 2 4" from the page: deposited over exactly 1 2 4, "repick":0
# Negatives (ARK_GIVE_EXPECT_RED):
#  -DARK_GIVE_NC_KEEP_PINS  (a stopped request leaves its pins)             -> G3
#  -DARK_GIVE_NC_DROP_ALL   (it drops the pins it did not make too)         -> G5
#  -DARK_GIVE_NC_ANYWAY     (one did not answer: deposits over the others) -> G3 G6
#      (G6: G5 then deposits over 1 2 4, so D's death needs no new split; measured)
#  -DARK_GIVE_NC_ALL_PINNED (over every pinned peer, not the picked ones)   -> G4 G6 G7
#  -DARK_PICK_NC_ALL_PINNED (the check splits again over every pinned peer
#                            alive, the picks forgotten = before 2026-12-18)  -> G6
#      (predicted G6 G7; measured G6: G7 picks again from the page, which deposits
#       over 1 2 4 with or without the mark, and repick is never set under it)
# Usage: tests/host/run_ark_give.sh (ARK_GIVE_BIN: default boot/linux_x86_64/p-kernel)
# Output: [ark-give] ALL PASS (0) / RED (1); NC RED as expected (0) / NC FAIL (1). ~1.5 min.
# ===========================================================================
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BIN="${ARK_GIVE_BIN:-$ROOT/boot/linux_x86_64/p-kernel}"
[ -x "$BIN" ] || { echo "[ark-give] FAIL: no binary $BIN"; exit 1; }
d=$(mktemp -d)
PA=; PB=; PC=; PD=; PE=; RP=
trap 'if [ -n "${ARK_GIVE_KEEP:-}" ]; then cp -r "$d" "$ARK_GIVE_KEEP"; fi; kill $PA $PB $PC $PD $PE $RP 2>/dev/null; rm -rf "$d"' EXIT
bad=""
say() { echo "[ark-give] $1"; }
clean() { tr -d '\r' < "$1" | sed 's/^\(p-kernel> \)*//'; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
count() { clean "$1" | grep -acE "$2"; }
wait_more() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do [ "$(count "$1" "$2")" -gt "$4" ] && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
red() { bad="$bad $1"; say "FAIL $1: $2"; }
ok()  { say "PASS $1: $2"; }

RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
PORT="${ARK_GIVE_PORT:-7787}"; GP=$((PORT + 1))
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & RP=$!
sleep 1
node() {  # <id> <tag>
    exec env PKERNEL_NODE_ID="$1" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$d/d$2" \
        PKERNEL_RELAY="127.0.0.1:$PORT" timeout 500 "$BIN" < "$d/f$2" >> "$d/l$2.log" 2>&1
}
for t in a b c d e; do mkdir -p "$d/d$t"; mkfifo "$d/f$t"; done
PKERNEL_GALAXY_PORT=$GP node 1 a & PA=$!; exec 3<>"$d/fa"
node 2 b & PB=$!; exec 4<>"$d/fb"
node 3 c & PC=$!; exec 5<>"$d/fc"
node 4 d & PD=$!; exec 6<>"$d/fd"
node 5 e & PE=$!; exec 7<>"$d/fe"
for t in a b c d e; do wait_for "$d/l$t.log" 'P2 version DAG ready' 90; done
# every node keeps a record (= an ark key); the custodians pin the owner (its sign of life)
for f in 3 4 5 6 7; do echo "ark rec new 1 hello" >&$f; done
for t in a b c d e; do wait_for "$d/l$t.log" '\[ark-rec\] .*no=0' 30; done
for f in 4 5 6 7; do echo "ark peer ask 0" >&$f; done
for t in b c d e; do wait_for "$d/l$t.log" '\[ark-peer\] ask 0: NEW' 30; done

TK=$(cat "$d/da/galaxy.token" 2>/dev/null); U="http://127.0.0.1:$GP"
pg() { curl -s -m 10 -H "X-Galaxy-Token: $TK" "$@"; }
MID=$(curl -s -m 10 -D - -o /dev/null "$U/manifesto" | tr -d '\r' | sed -n 's/^[Xx]-[Mm]anifesto-[Ii]d: //p')
pg -d "ack=1&handle=owner&mid=$MID" "$U/profile" > /dev/null; 
for _ in $(seq 20); do                        # 503 while the shell or the tick uses the records
    pg -d "" "$U/ark/key/backup" > /dev/null; pg -d "" "$U/ark/key/backup/done" | grep -q "^ok" && break; sleep 1
done
code() { pg -o /dev/null -w '%{http_code}' -d "$1" "$U/ark/heir/deposit"; }
peers() { pg "$U/ark/heir/peers"; }
ndep() { count "$d/la.log" '^\[ark-depo\] deposited '; }
state() {  # waits for the end of the request: not idle, not asking
    local i=0 s=
    while [ "$i" -lt 90 ]; do
        s=$(peers | sed -n 's/.*"state":"\([a-z]*\)","at":\([0-9]*\).*/\1 \2/p')
        case "$s" in ""|idle*|asking*) ;; *) break ;; esac
        sleep 0.5; i=$((i + 1))
    done
    echo "$s"
}

# G1
i=0; J=
while [ "$i" -lt 60 ]; do
    J=$(peers)
    [ "$(echo "$J" | grep -oE '\{"node":[1-4],"alive":1,"pinned":0\}' | sort -u | wc -l)" = 4 ] && break
    sleep 1; i=$((i + 1))
done
if [ "$(echo "$J" | grep -oE '\{"node":[0-9]+,"alive":1,"pinned":0\}' | sort -u | wc -l)" = 4 ] && echo "$J" | grep -q '^{"me":0,"state":"idle",'; then
    ok G1 "the page sees the four devices alive, none pinned"
else red G1 "peers='$J'"; fi

# G2
c0=$(code "1 2 3")
pg -d "$(printf '9a%.0s' $(seq 32))" "$U/ark/heir" > /dev/null
c1=$(code "1 2"); c2=$(code "1 1 2"); c3=$(code "0 1 2"); c4=$(code "1 2 3 4 5 6")
sleep 3
np=$(count "$d/lb.log" '\[ark-peer\] asked by ')
if [ "$c0 $c1 $c2 $c3 $c4" = "409 400 400 400 400" ] && [ "$(ndep)" = 0 ] && [ "$np" = 0 ]; then
    ok G2 "refused: no heir 409; two, twice the same, itself, six 400; nothing asked"
else red G2 "codes $c0 $c1 $c2 $c3 $c4 deposits $(ndep) B asked $np"; fi

# G3
pins() { peers | grep -oE '"node":[0-9]+,"alive":[01],"pinned":1' | sed 's/^"node":\([0-9]*\).*/\1/' | tr '\n' ' '; }
c5=$(code "1 2 3 9"); s3=$(state); sleep 2; p3=$(pins)
if [ -z "$p3" ] && [ "$c5" = 200 ] && [ "$s3" = "noanswer 9" ] && [ "$(ndep)" = 0 ] && pg "$U/ark/heir" | grep -q '"deposit":null'; then
    ok G3 "node 9 did not answer: the page says which, nothing deposited, nobody left pinned"
else red G3 "code $c5 state '$s3' deposits $(ndep) pinned '$p3'"; fi

# G4
echo "ark peer ask 4" >&3; wait_for "$d/la.log" '\[ark-peer\] ask 4: ' 30
n0=$(ndep); ke=$(count "$d/le.log" '\[ark-cust\] kept owner=0 ')
kb=$(count "$d/lb.log" '\[ark-cust\] kept owner=0 '); kc=$(count "$d/lc.log" '\[ark-cust\] kept owner=0 '); kd=$(count "$d/ld.log" '\[ark-cust\] kept owner=0 ')
c6=$(code "1 2 3"); wait_more "$d/la.log" '^\[ark-depo\] deposited ' 40 "$n0"; s4=$(state)
DP=$(clean "$d/la.log" | grep -a '^\[ark-depo\] deposited ' | tail -1)
NODES=$(clean "$d/la.log" | awk '/^\[ark-depo\] deposited /{s=""} /^\[ark-depo\] block x=/{for(i=1;i<=NF;i++) if($i ~ /^node=/) s=s substr($i,6) " "} END{print s}')
K=
wait_more "$d/lb.log" '\[ark-cust\] kept owner=0 ' 30 "$kb" && K=${K}B
wait_more "$d/lc.log" '\[ark-cust\] kept owner=0 ' 20 "$kc" && K=${K}C
wait_more "$d/ld.log" '\[ark-cust\] kept owner=0 ' 20 "$kd" && K=${K}D
sleep 2; [ "$(count "$d/le.log" '\[ark-cust\] kept owner=0 ')" -gt "$ke" ] && K=${K}E
if [ "$c6" = 200 ] && [ "$s4" = "done 0" ] && echo "$DP" | grep -q 'n=3 k=2 ' && [ "$NODES" = "1 2 3 " ] && [ "$K" = BCD ] \
   && pg "$U/ark/heir" | grep -q '"deposit":{"n":3,"k":2,'; then
    ok G4 "deposited over exactly the three picked; B C D keep the sign of life, E (pinned, not picked) does not"
else red G4 "code $c6 state '$s4' deposit '$DP' nodes '$NODES' kept '$K'"; fi

# G5
p4=$(pins); c7=$(code "1 2 4 9"); sleep 1; s5=$(state); p5=$(pins)
if [ "$c7" = 200 ] && [ "$s5" = "noanswer 9" ] && [ "$p4" = "1 2 3 4 " ] && [ "$p5" = "1 2 3 4 " ]; then
    ok G5 "a stopped request keeps the pins that were there before it"
else red G5 "code $c7 state '$s5' pinned '$p4' -> '$p5'"; fi

# G6
dep() { pg "$U/ark/heir" | sed -n 's/.*"deposit":\(.*\)}$/\1/p'; }
alive() { local i=0 a=; while [ "$i" -lt 90 ]; do a=$(dep | sed -n 's/.*"alive":\([0-9]*\).*/\1/p'); [ "$a" = "$1" ] && return 0; sleep 1; i=$((i + 1)); done; return 1; }
picked() { clean "$d/la.log" | awk '/^\[ark-depo\] deposited /{s=""} /^\[ark-depo\] block x=/{for(i=1;i<=NF;i++) if($i ~ /^node=/) s=s substr($i,6) " "} END{print s}'; }
kd=$(ps -o pid= --ppid "$PD" 2>/dev/null); kill -9 $kd "$PD" 2>/dev/null; wait "$PD" 2>/dev/null; PD=
alive 2 || say "note: alive 2 not seen"
n6=$(ndep); c=$(count "$d/la.log" '^\[ark-depo\] check: ')
echo "ark heir check" >&3; wait_more "$d/la.log" '^\[ark-depo\] check: ' 20 "$c"; sleep 3
CK=$(clean "$d/la.log" | grep -aE '^\[ark-depo\] check: ' | tail -1); D6=$(dep)
if [ "$(ndep)" = "$n6" ] && echo "$CK" | grep -q 'picked device(s) alive, need 3: pick again' \
   && echo "$D6" | grep -q '"repick":1' && [ "$(picked)" = "1 2 3 " ]; then
    ok G6 "a picked device died: not split again over the pinned E, the page says pick again"
else red G6 "deposits $n6 -> $(ndep) (now over '$(picked)') check '$CK' deposit '$D6'"; fi

# G7
c8=$(code "1 2 4"); wait_more "$d/la.log" '^\[ark-depo\] deposited ' 40 "$(ndep)"; s7=$(state); D7=$(dep)
if [ "$c8" = 200 ] && [ "$s7" = "done 0" ] && [ "$(picked)" = "1 2 4 " ] && echo "$D7" | grep -q '"repick":0'; then
    ok G7 "picked again from the page: deposited over 1 2 4, nothing to pick again"
else red G7 "code $c8 state '$s7' over '$(picked)' deposit '$D7'"; fi

for f in 3 4 5 6 7; do { echo "quit" >&$f; } 2>/dev/null; done
bad="${bad# }"
if [ -n "${ARK_GIVE_EXPECT_RED:-}" ]; then
    if [ "$bad" = "$ARK_GIVE_EXPECT_RED" ]; then say "NC RED as expected ($bad)"; exit 0; fi
    say "NC FAIL: red='$bad' want='$ARK_GIVE_EXPECT_RED'"; exit 1
fi
if [ -z "$bad" ]; then say "ALL PASS"; exit 0; fi
say "RED ($bad)"; exit 1
