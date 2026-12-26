#!/bin/bash
# tests/host/run_mw_epoch0.sh — #62-5: the Path W fold must not fold a peer
# that has never slept (merge_epoch 0). Its rw[] holds nothing learned, so
# folding it pulls the folder's weights back toward the substrate: on master
# 12d92680 (5 nodes, 2026-12-24) the teacher of "sky green" consolidated,
# folded 3 peers at epoch 0 and answered "smooth", its record still green.
#
# Expectations fixed before the code ran (5 hosted nodes over one relay):
#   E0 node 1 alone: `mind teach sky green`, `mind wait` -> [teach-consolidated] PASS
#   E1 nodes 2..5 join, started with PKERNEL_TEST_SLEEPLESS=1 (test build
#      -DMW_TEST_SLEEPLESS: they never consolidate = a peer that has not slept
#      yet, made deterministic); node 1 reassembles the rw[] of >= 2 of them at epoch 0
#      (else the situation did not arise and the run proves nothing -> FAIL)
#   E2 after `mind merge` pulses on node 1, node 1 still answers sky -> green
#   E3 node 1 printed "fold: skip row ... at epoch 0" (the guard acted)
#   E4 (MWE0-LOCKOUT-TEST, audit-314's E4) the skipped peer is not locked
#      out: node 2 is restarted WITHOUT sleepless, learns, sleeps, reaches
#      epoch >= 1, and node 1 then folds it (a FOLD of >= 1 peer) before it
#      reassembles a newer epoch of node 2 (MWF-APPLY-TEST, audit-323 Y2)
#   E5 node 1 still answers sky -> green after that fold
# Falsifier "nc": -DMW_NC_FOLD_EPOCH0 (the old fold) must turn E2 and E3 red
# (E4 E5 are not run). Falsifier "lockout": -DMW_NC_FOLD_LOCKOUT (the skip
# marks the row folded for good, audit-314 Y1) must turn E4 red, E0..E3 green.
# Output: "[mw-epoch0] <E> PASS|FAIL ...", then ALL PASS (exit 0) or RED (1);
# with "nc"/"lockout": "[mw-epoch0] NC RED as expected" (exit 0).
# Note: the log's "peer N" is node N+1 (row = node id - 1).
# Rebuilds boot/linux* with EXTRA_CFLAGS and cleans it afterwards.
# Env: MWE_PORT (default 7633).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
MODE="${1:-plain}"
CF="-DMW_TEST_SLEEPLESS"
[ "$MODE" = nc ] && CF="$CF -DMW_NC_FOLD_EPOCH0"
[ "$MODE" = lockout ] && CF="$CF -DMW_NC_FOLD_LOCKOUT"
WORK="$(mktemp -d /tmp/mwe0.XXXXXX)"
make -C "$BOOT" clean >/dev/null 2>&1
make -C "$BOOT" EXTRA_CFLAGS="$CF" > "$WORK/build.log" 2>&1 \
    || { echo "[mw-epoch0] build FAIL"; tail -20 "$WORK/build.log"; exit 1; }
[ -x "$ROOT/relay/relay" ] || make -C "$ROOT/relay" >/dev/null || exit 1
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
PORT="${MWE_PORT:-7633}"
LOG="$WORK/logs"; mkdir -p "$LOG"
declare -A PID
RELAY=0; REDS=""
res() { echo "[mw-epoch0] $1 $2${3:+ $3}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
cleanup() {
    for i in 1 2 3 4 5; do
        [ "${PID[$i]:-0}" != 0 ] && kill -9 "${PID[$i]}" 2>/dev/null
        eval "exec $((i + 2))>&-" 2>/dev/null
    done
    [ "$RELAY" != 0 ] && kill -9 "$RELAY" 2>/dev/null
    wait 2>/dev/null
    make -C "$BOOT" clean >/dev/null 2>&1
    [ -n "${MWE_KEEP:-}" ] && cp -r "$LOG" "$MWE_KEEP"
    rm -rf "$WORK"
}
trap cleanup EXIT
wait_for() {  # <file> <ERE> <secs>
    local n=0
    while [ "$n" -lt "$(( $3 * 2 ))" ]; do
        grep -aqE "$2" "$1" 2>/dev/null && return 0
        sleep 0.5; n=$((n + 1))
    done
    return 1
}
start_node() {  # <i> [sleepless]
    local i="$1" fifo="$WORK/f$1" sl=""
    [ "${2:-}" = sleepless ] && sl="PKERNEL_TEST_SLEEPLESS=1"
    mkfifo "$fifo"; mkdir -p "$WORK/d$i"
    env $sl PKERNEL_NODE_ID="$i" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$WORK/d$i" PKERNEL_RELAY="127.0.0.1:$PORT" \
        "$BOOT/p-kernel" < "$fifo" > "$LOG/node$i.log" 2>&1 &
    PID[$i]=$!
    eval "exec $((i + 2))<>\"$fifo\""
}
send() { local i="$1"; shift; printf '%s\n' "$*" >&$((i + 2)); }
answer() {  # <node>: the last answer word for sky
    grep -a 'ask "sky" ->' "$LOG/node$1.log" | tail -1 | grep -aoE -- '-> "[a-z]+"' | tr -d '">-' | tr -d ' '
}

"$ROOT/relay/relay" -p "$PORT" > "$LOG/relay.log" 2>&1 & RELAY=$!
sleep 1
start_node 1
wait_for "$LOG/node1.log" 'mind_net_task up' 90
send 1 "mind teach sky green"
wait_for "$LOG/node1.log" 'teacher_agree' 60
send 1 "mind wait 90"
wait_for "$LOG/node1.log" 'wait: drained' 120
send 1 "mind ask sky"
wait_for "$LOG/node1.log" '\[teach-consolidated\]' 60
if grep -aqF '[teach-consolidated] PASS' "$LOG/node1.log"; then res E0 PASS "teacher answers $(answer 1)"
else res E0 FAIL "teacher did not consolidate alone"; fi

for i in 2 3 4 5; do start_node "$i" sleepless; done
# node 1 must see the joiners' rw[] at epoch 0 (>= 2 of them). 240 s, not 90:
# audit-314 saw 90 s miss twice at load 11-12 (the reassembly came later; E2 E3
# still read it). The loop leaves as soon as 2 are seen.
n=0; seen=0
while [ "$n" -lt 240 ]; do
    seen=$(grep -aE 'peer [0-9]+ epoch=0: ALL 22 chunks reassembled' "$LOG/node1.log" | grep -aoE 'peer [0-9]+' | sort -u | wc -l)
    [ "$seen" -ge 2 ] && break
    sleep 1; n=$((n + 1))
done
if [ "$seen" -ge 2 ]; then res E1 PASS "$seen joiners reassembled at epoch 0"
else res E1 FAIL "only $seen joiner(s) at epoch 0 reassembled"; fi
for k in 1 2 3 4 5 6; do send 1 "mind merge"; sleep 4; done
send 1 "mind ask sky"; sleep 6
a=$(answer 1)
[ "$a" = green ] && res E2 PASS "node 1 answers $a" || res E2 FAIL "node 1 answers $a (record: green)"
grep -aqE 'fold: skip row [0-9]+ at epoch 0' "$LOG/node1.log" && res E3 PASS || res E3 FAIL "no epoch-0 skip line"
grep -aE '\[onemind\] FOLD' "$LOG/node1.log" | tr -d '\r' | sed 's/^/[mw-epoch0]   node1 /'

if [ "$MODE" = nc ]; then
    case " $REDS " in *" E2 "*) case " $REDS " in *" E3 "*)
        case " $REDS " in *" E0 "*|*" E1 "*) echo "[mw-epoch0] NC precondition red:$REDS"; exit 1 ;; esac
        echo "[mw-epoch0] NC RED as expected:$REDS"; exit 0 ;; esac ;; esac
    echo "[mw-epoch0] NC did not go red as expected:$REDS"; exit 1
fi

# ---- E4/E5 (MWE0-LOCKOUT-TEST): the skipped peer is not locked out ----
mark=$(wc -l < "$LOG/node1.log")
kill -9 "${PID[2]}" 2>/dev/null; eval "exec 4>&-"; PID[2]=0; rm -f "$WORK/f2"
sleep 2
start_node 2
wait_for "$LOG/node2.log" 'mind_net_task up' 90
send 2 "mind wait 90"
got=0; n=0
while [ "$n" -lt 60 ]; do
    send 1 "mind merge"; sleep 4; n=$((n + 1))
    if tail -n +"$mark" "$LOG/node1.log" | grep -aqE 'peer 1 epoch=[1-9][0-9]*: ALL 22 chunks reassembled'; then
        send 1 "mind merge"; sleep 5; got=1; break
    fi
done
ep2=$(grep -aoE 'merge_epoch=[0-9]+' "$LOG/node2.log" | tail -1)
# MWF-APPLY-TEST (audit-323 Y2: skipping a peer at epoch 1 too, and folding
# it only at a later epoch, left E4 green): count only the FOLD lines between
# the first "peer 1 epoch=E>=1 reassembled" and a reassembly of a newer epoch
folds=$(tail -n +"$mark" "$LOG/node1.log" | tr -d '\r' | awk '
    match($0, /peer 1 epoch=[0-9]+: ALL 22 chunks reassembled/) {
        e = substr($0, RSTART + 13) + 0
        if (first == 0 && e >= 1) first = e; else if (first && e > first) stop = 1
        next }
    /\[onemind\] FOLD: merged \{self\} U [1-9]/ { if (first && !stop) n++ }
    END { print n + 0 }')
if [ "$got" = 1 ] && [ "$folds" -ge 1 ]; then res E4 PASS "node 2 restarted, reached epoch>=1 ($ep2 in its own log), node 1 folded it at the first epoch>=1 it reassembled ($folds FOLD lines)"
else res E4 FAIL "reassembled at epoch>=1: $got, FOLD lines before a newer epoch: $folds, node 2 $ep2"; fi
tail -n +"$mark" "$LOG/node1.log" | grep -aE 'peer 1 epoch=|FOLD|skip row 1 ' | tr -d '\r' | tail -6 | sed 's/^/[mw-epoch0]   e4 /'
send 1 "mind ask sky"; sleep 6
a=$(answer 1)
[ "$a" = green ] && res E5 PASS "node 1 still answers $a" || res E5 FAIL "node 1 answers $a (record: green)"

if [ "$MODE" = lockout ]; then
    case " $REDS " in *" E0 "*|*" E1 "*|*" E2 "*|*" E3 "*) echo "[mw-epoch0] NC precondition red:$REDS"; exit 1 ;; esac
    case " $REDS " in *" E4 "*) echo "[mw-epoch0] NC RED as expected:$REDS"; exit 0 ;; esac
    echo "[mw-epoch0] NC did not go red as expected:$REDS"; exit 1
fi
[ -z "$REDS" ] && { echo "[mw-epoch0] ALL PASS"; exit 0; }
echo "[mw-epoch0] RED:$REDS"; exit 1
