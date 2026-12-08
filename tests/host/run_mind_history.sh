#!/bin/bash
# tests/host/run_mind_history.sh — ROADMAP 1-4, `mind history`
# (docs/architecture/30-module/mind-explain.md §history): every value this
# node held, in the order it learned them (local seq, which mind.fq carries
# across lives), with what became of it: held now, superseded by another
# value, or forgotten (evicted). Read-only, from the records only (mind.fq,
# mind.mc, mind.mf). Pass lines fixed before the implementation; on master
# `mind history` does not exist, so h1..h3 are red.
#
# One node on a durable dir. Life 1 (FIFO): teach sea green (until RETAINED),
# sky blue, sky green (a revision), sun red, grass yellow (queue full), night
# black (evicts sea, the oldest RETAINED), then `mind history`; kill -9.
# Life 2 (same dir, piped): `mind history` twice.
#   h0 evict    VOID guard: life 1 evicted seq 1 (sea)
#   h1 life1    the history has, in this order: seq 1 "sea" -> "green"
#               forgotten; seq 2 "sky" -> "blue" superseded by "green";
#               seq 3 "sky" -> "green" held now; and "night" -> "black" held now
#   h2 life2    the same four lines in the same order after kill -9
#   h3 readonly the two histories of life 2 are the same bytes (deterministic;
#               not a proof of read-only: salience is not printed)
# Negative control (built by the implementation): -DMIND_HISTORY_NOSORT -> h1, h2 red.
# Output: "[mhist] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
# Env: MH_KERNEL (binary to test), MH_LOGDIR (default mktemp).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${MH_KERNEL:-$BOOT/p-kernel}"
if [ -z "${MH_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[mhist] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[mhist] FATAL: no kernel at $KERNEL"; exit 1; }
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET
LOGDIR="${MH_LOGDIR:-$(mktemp -d /tmp/mhist.XXXXXX)}"
mkdir -p "$LOGDIR"
REDS=""
res() { echo "[mhist] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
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
retained() {  # <log> <key> <secs> (as run_survival4_forget.sh)
    local n0 n=0
    n0=$(cnt "$1" 'consolidated: RETAINED')
    while [ "$n" -lt "$3" ]; do
        send "mind explain $2"
        sleep 3; n=$((n + 3))
        [ "$(cnt "$1" 'consolidated: RETAINED')" -gt "$n0" ] && return 0
    done
    echo "[mhist] note: $2 not RETAINED in $3 s"; return 1
}
# the four lines, in order (ERE); the history lines start "[mind]   seq N"
P1='seq 1 "sea" -> "green" .*forgotten'
P2='seq 2 "sky" -> "blue" .*superseded by "green"'
P3='seq 3 "sky" -> "green" .*held now'
P4='seq [0-9]+ "night" -> "black" .*held now'
# in_order <file>: the line numbers of P1..P4 in the LAST history block rise
in_order() {
    awk -v p1="$P1" -v p2="$P2" -v p3="$P3" -v p4="$P4" '
        /\[mind\] history of/ { n = 0; a = b = c = d = 0 }
        { n++ }
        $0 ~ p1 && !a { a = n } $0 ~ p2 && !b { b = n }
        $0 ~ p3 && !c { c = n } $0 ~ p4 && !d { d = n }
        END { if (a && b && c && d && a < b && b < c && c < d) print "ok";
              else printf "positions %d %d %d %d\n", a, b, c, d }' "$1"
}

echo "[mhist] kernel=$KERNEL logs=$LOGDIR"
D="$LOGDIR/d"; rm -rf "$D"; mkdir -p "$D"
L1="$LOGDIR/life1.log"
start_kernel "$D" "$L1"; sleep 2
send 'mind teach sea green';        retained "$L1" sea 240
send 'mind teach sky blue';         wait_count "$L1" 'teach "sky"->"blue"' 1 120
send 'mind teach sky green';        wait_count "$L1" 'conflict recorded' 1 120
send 'mind teach sun red';          wait_count "$L1" 'teach "sun"->"red"' 1 120
send 'mind teach grass yellow';     wait_count "$L1" 'teach "grass"->"yellow"' 1 120
send 'mind teach night black';      wait_count "$L1" '\[r3-fq\] EVICT fact' 1 120
sleep 2
send 'mind history';                wait_count "$L1" 'history: [0-9]+ value|usage: mind' 1 30
sleep 2
if grep -aqE '\[r3-fq\] EVICT fact seq=1 ' "$L1"; then res h0-evict PASS
else res h0-evict FAIL "VOID: life 1 did not evict sea (seq 1): $(grep -a 'EVICT' "$L1" | head -1)"; fi
O1="$(in_order "$L1")"
if [ "$O1" = ok ]; then res h1-life1 PASS
else res h1-life1 FAIL "life 1: $O1 ($(grep -a '\[mind\] history\|usage: mind' "$L1" | head -1 | cut -c1-80))"; fi
stop_kernel

L2="$LOGDIR/life2.log"
{ sleep 2; printf '%s\n' 'mind history' 'mind history' 'exit'; } \
    | timeout 300 env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$D" "$KERNEL" >"$L2" 2>&1
O2="$(in_order "$L2")"
if [ "$O2" = ok ]; then res h2-life2 PASS
else res h2-life2 FAIL "life 2: $O2"; fi
# the two blocks: from each header to its "history: N value(s)" footer
rm -f "$LOGDIR"/h2-*.txt
awk -v dir="$LOGDIR" '/\[mind\] history of/ { k++; inb = 1 }
    inb { sub(/.*\[mind\]/, "[mind]"); print > (dir "/h2-" k ".txt") }
    /\[mind\]   history: [0-9]+ value/ { inb = 0 }' "$L2"
if [ -s "$LOGDIR/h2-1.txt" ] && [ -s "$LOGDIR/h2-2.txt" ] && \
   grep -aq 'history: [0-9]* value' "$LOGDIR/h2-1.txt" && \
   cmp -s "$LOGDIR/h2-1.txt" "$LOGDIR/h2-2.txt"
then res h3-readonly PASS
else res h3-readonly FAIL "the two histories of life 2 differ (or are missing)"; fi

echo "[mhist] logs: $LOGDIR"
if [ -z "$REDS" ]; then echo "[mhist] ALL PASS"; exit 0; fi
echo "[mhist] RED:$REDS"; exit 1
