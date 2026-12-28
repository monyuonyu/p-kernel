#!/bin/bash
# ===========================================================================
# run_ark_post_liar.sh - K1 of 30-module/research/ark-keys-recovery.md with one liar
# among the peers, and with a record written before the restore (audit-334).
# Relay + A (node 0, the owner), B (1, honest), D (3, the liar: ark_liar.py in a scratch
# copy, never in the product). A is pinned with both, writes three records and breaks.
# The lines (fixed before the repair, 2026-12-27):
#  T1  D has written a record sealed to A's PUBLIC key and gives back a signpost to it,
#      dated 2106, saying nine records. A2 with the 64 hex alone gets A's three, not a word of D's
#  T2  the same with a signpost to an index that is nowhere: A2 gets A's three
#  T3  (no liar) A3 writes one record before `ark rec restore`: restore refuses, as before.
#      The next device A4 with the 64 hex alone gets the three of A, not the one of A3
#  T4  and A4's screen says the whole id of A3's index (the one record is not lost)
#  T5  (audit-337) D says all the time, in the names of all three, that they keep A's signpost,
#      version 4294967295: A leaves it with them all the same, A2 with the 64 hex gets A's three
#  T6  the control: the same kernel at D, saying nothing: the same
# T2, T3 T4, T5 and T6 run in their own fleets side by side with T1.
# Build with -DARK_CUST_TEST_CLOCK. Negatives (ARK_POST_LIAR_EXPECT_RED):
# -DARK_POST_NC_NO_MAC, -DARK_POST_NC_BY_TIME, -DARK_POST_NC_ACK_BARE (which lines: ci.yml).
# Usage: tests/host/run_ark_post_liar.sh [plant|junk|early|ack|ack0] (default: all five;
# ARK_LIAR_CFLAGS: the flags of the build in boot/linux_x86_64, default -DARK_CUST_TEST_CLOCK)
# Output: [ark-post-liar] ALL PASS (0) / RED (1); with ARK_POST_LIAR_EXPECT_RED: NC RED
# as expected (0) / NC FAIL (1). ~1 min.
# ===========================================================================
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BIN="$ROOT/boot/linux_x86_64/p-kernel"
say() { echo "[ark-post-liar] $1"; }
[ -x "$BIN" ] || { say "FAIL: no binary $BIN"; exit 1; }
[ -x "$ROOT/relay/relay" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
PORT="${ARK_POST_LIAR_PORT:-7791}"
HOW="${1:-all}"
if [ "$HOW" = all ]; then
    o=$(mktemp -d); trap 'rm -rf "$o"' EXIT
    # the liar: a copy of the tree with its objects, so only what is changed is compiled again
    mkdir "$o/x"
    tar -C "$ROOT" --exclude=./.git --exclude=./docs --exclude=./android --exclude=./samples -cf - . | tar -C "$o/x" -xf -
    python3 "$HERE/ark_liar.py" "$o/x" || { say "FAIL: ark_liar.py does not fit the code"; exit 1; }
    make -C "$o/x/boot/linux_x86_64" -j4 EXTRA_CFLAGS="${ARK_LIAR_CFLAGS:--DARK_CUST_TEST_CLOCK}" > "$o/mk.log" 2>&1 \
        || { say "FAIL: the liar does not build"; grep -aE 'error|undefined' "$o/mk.log" | head; exit 1; }
    export ARK_POST_LIAR_BIN="$o/x/boot/linux_x86_64/p-kernel"
    if cmp -s "$ARK_POST_LIAR_BIN" "$BIN"; then say "FAIL: the liar is the plain kernel"; exit 1; fi
    ARK_POST_LIAR_PORT=$PORT "$0" plant > "$o/1" 2>&1 & p1=$!
    ARK_POST_LIAR_PORT=$((PORT + 1)) "$0" junk > "$o/2" 2>&1 & p2=$!
    ARK_POST_LIAR_PORT=$((PORT + 2)) "$0" early > "$o/3" 2>&1 & p3=$!
    ARK_POST_LIAR_PORT=$((PORT + 3)) "$0" ack > "$o/4" 2>&1 & p4=$!
    ARK_POST_LIAR_PORT=$((PORT + 4)) "$0" ack0 > "$o/5" 2>&1 & p5=$!
    wait "$p1" "$p2" "$p3" "$p4" "$p5"
    cat "$o"/[1-5]
    n=$(cat "$o"/[1-5] | grep -acE '^\[ark-post-liar\] (PASS|FAIL) T[1-6]: ')
    [ "$n" = 6 ] || { say "FAIL: $n of 6 lines came"; exit 1; }
    reds=$(cat "$o"/[1-5] | sed -n 's/^\[ark-post-liar\] FAIL \(T[1-6]\): .*/\1/p' | tr '\n' ' ' | sed 's/ $//')
    if [ -n "${ARK_POST_LIAR_EXPECT_RED:-}" ]; then
        if [ "$reds" = "$ARK_POST_LIAR_EXPECT_RED" ]; then say "NC RED as expected ($reds)"; exit 0; fi
        say "NC FAIL: red on '$reds', want '$ARK_POST_LIAR_EXPECT_RED'"; exit 1
    fi
    if [ -z "$reds" ]; then say "ALL PASS"; exit 0; fi
    say "RED ($reds)"; exit 1
fi
LBIN="${ARK_POST_LIAR_BIN:?run it without an argument}"
d=$(mktemp -d)
PA=; PB=; PD=; RP=
trap 'if [ -n "${ARK_POST_LIAR_KEEP:-}" ]; then cp -r "$d" "$ARK_POST_LIAR_KEEP.$HOW"; fi; kill $PA $PB $PD $RP 2>/dev/null; rm -rf "$d"' EXIT
clean() { tr -d '\r' < "$1" | sed 's/^\(p-kernel> \)*//'; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 5 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.2; n=$((n + 1)); done; return 1; }
count() { clean "$1" | grep -acE "$2"; }
wait_more() { local n=0; while [ "$n" -lt "$(( $3 * 5 ))" ]; do [ "$(count "$1" "$2")" -gt "$4" ] && return 0; sleep 0.2; n=$((n + 1)); done; return 1; }
red() { say "FAIL $1: $2"; }
ok()  { say "PASS $1: $2"; }
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN LIAR_POST LIAR_PUB LIAR_TAKEN LIAR_ACK
"$ROOT/relay/relay" -p "$PORT" > "$d/relay.log" 2>&1 & RP=$!
sleep 1
node() {  # <id> <tag> <binary> [VAR=value ...]
    local id=$1 t=$2 b=$3; shift 3
    exec env PKERNEL_NODE_ID="$id" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$d/d$t" PKERNEL_RELAY="127.0.0.1:$PORT" "$@" \
        timeout 500 "$b" < "$d/f$t" >> "$d/l$t.log" 2>&1
}
for t in a b d a2 a3 a4; do mkdir -p "$d/d$t"; mkfifo "$d/f$t"; : > "$d/l$t.log"; done
wrote() { local n; n=$(count "$3" '\[ark-rec\] (new|set) no='); echo "ark rec new 1 $2" >&"$1"; wait_more "$3" '\[ark-rec\] (new|set) no=' 20 "$n"; }
synced() { local n; n=$(count "$2" '\[ark-rec\] sync( done|:)'); echo "ark rec sync" >&"$1"; wait_more "$2" '\[ark-rec\] sync( done|:)' 90 "$n"; }
node 1 a "$BIN" & PA=$!; exec 7<>"$d/fa"
node 2 b "$BIN" & PB=$!; exec 8<>"$d/fb"
wait_for "$d/la.log" 'P2 version DAG ready' 90; wait_for "$d/lb.log" 'P2 version DAG ready' 90
sleep 4
wrote 7 "the first day" "$d/la.log"
echo "ark peer self" >&7; wait_for "$d/la.log" 'self node 0 ark [0-9a-f]{64}' 20
AP=$(clean "$d/la.log" | sed -n 's/.*self node 0 ark \([0-9a-f]\{64\}\).*/\1/p' | tail -1)
case $HOW in
    plant) node 4 d "$LBIN" LIAR_POST=plant LIAR_PUB="$AP" & ;;
    junk)  node 4 d "$LBIN" LIAR_POST=junk & ;;
    ack)   node 4 d "$LBIN" LIAR_ACK=1 & ;;
    ack0)  node 4 d "$LBIN" & ;;
    *)     node 4 d "$BIN" & ;;
esac
PD=$!; exec 6<>"$d/fd"
wait_for "$d/ld.log" 'P2 version DAG ready' 90; sleep 6
wrote 8 "mine" "$d/lb.log"
wrote 6 "I NEVER WROTE THIS" "$d/ld.log"
for p in 1 3; do echo "ark peer ask $p" >&7; wait_for "$d/la.log" "\\[ark-peer\\] ask $p: " 30; done
echo "ark peer ask 0" >&8; echo "ark peer ask 0" >&6
wait_for "$d/lb.log" '\[ark-peer\] ask 0: ' 30; wait_for "$d/ld.log" '\[ark-peer\] ask 0: ' 30
wrote 7 "the second day" "$d/la.log"
wrote 7 "the third day" "$d/la.log"
synced 7 "$d/la.log"; synced 6 "$d/ld.log"
sleep 5                                                    # two looks of the custody task
KEY=$(od -An -v -tx1 "$d/da/ark.key" | tr -d ' \n')
stop() { kill "$1" 2>/dev/null; wait "$1" 2>/dev/null; }
stop "$PA"; PA=
revive() {  # <tag> [a record written before the restore] -> G: what records 0..3 say
    local l="$d/l$1.log" p i n
    node 1 "$1" "$BIN" & PA=$!; exec 7<>"$d/f$1"
    wait_for "$l" 'P2 version DAG ready' 90
    echo "ark key import $KEY" >&7; wait_for "$l" '\[ark-key\] import ' 20
    [ -z "${2:-}" ] || wrote 7 "$2" "$l"
    for p in 1 3; do for i in 1 2 3 4 5 6; do              # until each has answered (just started)
        grep -aqE "\[ark-back\] node $p: (says it )?knows" "$l" && break
        n=$(count "$l" '\[ark-back\] done '); echo "ark key back $p" >&7; wait_more "$l" '\[ark-back\] done ' 14 "$n"
    done; done
    sleep 1
    echo "ark rec restore" >&7; wait_for "$l" '\[ark-rec\] (restore (done|error|cannot)|error)' 60
    for i in 0 1 2 3; do echo "ark rec get $i" >&7; done
    sleep 2
    G=$(clean "$l" | grep -av '^ark rec new' | grep -aoE 'the (first|second|third) day|I NEVER WROTE THIS|written too early' | sort -u | tr '\n' '|')
    clean "$l" | grep -aE '^\[ark-(post|rec)\]' | sed "s/^/    $HOW $1: /" | cut -c1-190; }
THREE='the first day|the second day|the third day|'
if [ "${HOW#ack}" != "$HOW" ]; then
    T=T5; [ "$HOW" = ack0 ] && T=T6
    revive a2
    g=$(count "$d/ld.log" '\[liar\] kept, said'); k="B kept $(count "$d/lb.log" '\[ark-post\] kept node=0 '), D $(count "$d/ld.log" '\[ark-post\] kept node=0 ')"
    if [ "$G" = "$THREE" ] && { [ "$HOW" = ack0 ] || [ "$g" = 1 ]; }; then ok $T "the three days are back ($HOW; $k)"
    else red $T "said=$g $k got='$G'"; fi
elif [ "$HOW" != early ]; then
    T=T1; [ "$HOW" = junk ] && T=T2
    revive a2
    g=$(count "$d/ld.log" '\[liar\] a signpost of its own given')
    if [ "$g" -ge 1 ] && [ "$G" = "$THREE" ]; then ok $T "a forged signpost ($HOW) was not followed"
    else red $T "given=$g got='$G'"; fi
else
    revive a3 "written too early"
    ID3=$(clean "$d/la3.log" | sed -n 's/.*\[ark-rec\] ls.*sealed=\([0-9a-f]\{64\}\).*/\1/p' | tail -1)
    if [ -z "$ID3" ]; then echo "ark rec ls" >&7; wait_for "$d/la3.log" 'sealed=[0-9a-f]{64}' 10
        ID3=$(clean "$d/la3.log" | sed -n 's/.*sealed=\([0-9a-f]\{64\}\).*/\1/p' | tail -1); fi
    R3=$(clean "$d/la3.log" | grep -a '\[ark-rec\] restore error' | tail -1)
    synced 7 "$d/la3.log"; sleep 5
    stop "$PA"; PA=
    revive a4
    if echo "$R3" | grep -q 'already has records' && [ "$G" = "$THREE" ]; then ok T3 "a record written too early does not hide the older three"
    else red T3 "a3='$R3' got='$G'"; fi
    if [ -n "$ID3" ] && clean "$d/la4.log" | grep -a '\[ark-rec\]' | grep -q "$ID3"; then ok T4 "the other index is named in full"
    else red T4 "id3='$ID3'"; fi
fi
for f in 7 8 6; do echo "quit" >&$f 2>/dev/null; done
exit 0
