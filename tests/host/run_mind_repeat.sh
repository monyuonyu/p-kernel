#!/bin/bash
# tests/host/run_mind_repeat.sh — audit-264's hole test for `mind undo` (1-7)
# and `mind history` (1-4) when the SAME revision happens twice.
# mc_add folds a revision identical to a kept one (same key, lost value,
# teacher, new value) into the old record ("conflict again": n++), keeping the
# old record's lost_seq and ring position. So after blue -> green -> blue ->
# green, the history had no line for the second blue (seq 3), and `mind undo`
# took the newest record by ring position (green -> blue, seq 2), whose new
# value is not the value held now, and refused (audit-264 probe; with an undo
# in the middle it said "already an undo").
#
# One node on a durable dir. Life 1 (FIFO): teach sky blue, green, blue, green
# (four teaches, no undo), mind history, mind undo sky, mind explain sky; kill -9.
# Life 2 (same dir, piped): mind history.
#   r1 history  life 1: seq 3 "sky" -> "blue" ... superseded by "green" is a line
#               of the history (every value held, oldest first) and the footer
#               counts 4 values
#   r2 undo     life 1: `mind undo sky` takes the held green back to blue
#               ("[mind] undo "sky": "green" -> "blue"") and explain then holds blue
#   r3 life2    life 2 (after kill -9): the history still has the seq 3 line
#   r4 undo-mark life 2: the value the undo took back (seq 4 green) is a history
#               line "superseded by "blue" ..., by mind undo" (MHS's open point 3,
#               decided "add" by audit-264: m_history shows the reason too)
#   r5 newest   life 1 (audit-266): sea calm, rough, deep, rough; `mind undo sea`
#               takes the held rough back to deep (the newest revision), not to
#               calm (the oldest record whose new value is also rough). r2 alone
#               cannot tell newest from oldest (both sky records end in green)
# Output: "[mrep] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
# Env: MR_KERNEL (binary to test), MR_LOGDIR (default mktemp).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${MR_KERNEL:-$BOOT/p-kernel}"
if [ -z "${MR_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[mrep] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[mrep] FATAL: no kernel at $KERNEL"; exit 1; }
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET
LOGDIR="${MR_LOGDIR:-$(mktemp -d /tmp/mrep.XXXXXX)}"
mkdir -p "$LOGDIR"
REDS=""
res() { echo "[mrep] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
KPID=""
stop_kernel() {
    if [ -n "$KPID" ]; then kill -9 "$KPID" 2>/dev/null; wait "$KPID" 2>/dev/null; fi
    KPID=""; exec 7>&- 2>/dev/null
}
trap stop_kernel EXIT
start_kernel() {  # <dir> <log>
    local fifo="$LOGDIR/in.$$"
    rm -f "$fifo"; mkfifo "$fifo" || return 1
    PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$1" "$KERNEL" <"$fifo" >"$2" 2>&1 &
    KPID=$!; exec 7>"$fifo"; rm -f "$fifo"
}
send() { printf '%s\n' "$1" >&7; }
cnt() { grep -acE "$2" "$1" 2>/dev/null; }
wait_count() {  # <file> <ERE> <count> <secs>
    local n=0
    while [ "$n" -lt "$(( $4 * 2 ))" ]; do
        [ "$(cnt "$1" "$2")" -ge "$3" ] && return 0
        sleep 0.5; n=$((n + 1))
    done
    return 1
}
REV='conflict (recorded|again)'
S3='seq 3 "sky" -> "blue" .*superseded by "green"'
FOOT='history: 4 value'
UNDO='\[mind\] undo "sky": "green" -> "blue"'

echo "[mrep] kernel=$KERNEL logs=$LOGDIR"
D="$LOGDIR/d"; rm -rf "$D"; mkdir -p "$D"
L1="$LOGDIR/life1.log"
start_kernel "$D" "$L1"; sleep 2
send 'mind teach sky blue';    wait_count "$L1" 'teach "sky"->"blue"' 1 120
send 'mind teach sky green';   wait_count "$L1" "$REV" 1 120
send 'mind teach sky blue';    wait_count "$L1" "$REV" 2 120
send 'mind teach sky green';   wait_count "$L1" "$REV" 3 120
send 'mind history';           wait_count "$L1" 'history: [0-9]+ value|usage: mind' 1 30
send 'mind undo sky';          wait_count "$L1" '\[mind\] undo "sky"|usage: mind' 1 120
send 'mind explain sky';       wait_count "$L1" 'revisions kept|usage: mind' 1 60
# r5 (audit-266): three different values, so "the newest" is not "any record
# whose new value is held": calm -> rough -> deep -> rough, undo takes back the
# held rough to deep (the oldest record calm -> rough would give calm).
c0=$(cnt "$L1" "$REV")
send 'mind teach sea calm';    wait_count "$L1" 'teach "sea"->"calm"' 1 120
send 'mind teach sea rough';   wait_count "$L1" "$REV" $((c0 + 1)) 120
send 'mind teach sea deep';    wait_count "$L1" "$REV" $((c0 + 2)) 120
send 'mind teach sea rough';   wait_count "$L1" "$REV" $((c0 + 3)) 120
send 'mind undo sea';          wait_count "$L1" '\[mind\] undo "sea"|usage: mind' 1 120
send 'mind explain sea';       wait_count "$L1" 'current: "sea"|usage: mind' 1 60
sleep 2
if grep -aqE "$S3" "$L1" && grep -aqE "$FOOT" "$L1"; then res r1-history PASS
else res r1-history FAIL "life 1: seq 3 line $(cnt "$L1" "$S3"), footer: $(grep -a 'history: [0-9]* value' "$L1" | head -1 | tr -d '\r' | cut -c1-60)"; fi
if grep -aqE "$UNDO" "$L1" && grep -aqF 'current: "sky" -> "blue"' "$L1"; then res r2-undo PASS
else res r2-undo FAIL "life 1: $(grep -a '\[mind\] undo "sky"' "$L1" | head -1 | tr -d '\r' | cut -c1-120)"; fi
if grep -aqE '\[mind\] undo "sea": "rough" -> "deep"' "$L1" && grep -aqF 'current: "sea" -> "deep"' "$L1"; then res r5-newest PASS
else res r5-newest FAIL "life 1: $(grep -a '\[mind\] undo "sea"' "$L1" | head -1 | tr -d '\r' | cut -c1-120)"; fi
stop_kernel

L2="$LOGDIR/life2.log"
{ sleep 2; printf '%s\n' 'mind history' 'exit'; } \
    | timeout 300 env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$D" "$KERNEL" >"$L2" 2>&1
if grep -aqE "$S3" "$L2"; then res r3-life2 PASS
else res r3-life2 FAIL "life 2: no seq 3 line ($(grep -a 'history: [0-9]* value' "$L2" | head -1 | tr -d '\r' | cut -c1-60))"; fi
S4U='seq 4 "sky" -> "green" .*superseded by "blue" .*, by mind undo'
if grep -aqE "$S4U" "$L2"; then res r4-undo-mark PASS
else res r4-undo-mark FAIL "life 2: $(grep -a 'seq 4 "sky"' "$L2" | head -1 | tr -d '\r' | cut -c1-120)"; fi

echo "[mrep] logs: $LOGDIR"
if [ -z "$REDS" ]; then echo "[mrep] ALL PASS"; exit 0; fi
echo "[mrep] RED:$REDS"; exit 1
