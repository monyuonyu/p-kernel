#!/bin/bash
# tests/host/run_mw_fold.sh — MSANE-FOLD-TEST (audit-314): the REAL Path W
# fold (mw_fold_region) leaves broken weights out, live. [mw-sane] drives a
# copy of the fold's steps (fs_run); breaking the fold itself (the divisor
# 1 + folded, or counting a refused peer) left every test green.
#
# Test build -DMW_TEST_FOLD (hosted only; bare metal and the default build do
# not see it): a node with PKERNEL_TEST_PUB_NAN=1 publishes a NaN in what it
# sends, `mind poison` puts a NaN in a node's own rw[], and the fold prints
# "[mw-fold] begin self|took row R|mean sane=S hash=H" for what it counted.
#
# Expectations fixed before the code ran (3 hosted nodes over one relay):
#   node 1 teaches sky green and consolidates alone, then `mind poison`;
#   node 2 joins (plain), node 3 joins with PKERNEL_TEST_PUB_NAN=1; both
#   consolidate (epoch >= 1); node 1 pulses `mind merge`.
#   F0 node 1 folded at least once with its own rw[] broken (begin self
#      sane=0 and >= 1 "took") — else the situation did not arise -> FAIL
#   F1 node 1 met node 3's broken rw[] in a fold (a "refused" line or a
#      "took ... sane=0") — else nothing was tested -> FAIL
#   F2 no fold counted a broken source: no "took ... sane=0", and in every
#      fold the "U k peer(s)" of the FOLD line = its "took" lines
#   F3 every fold with a broken self and one source taken set exactly that
#      source (mean hash = took hash, bit for bit), and every mean is sane
#   F4 (MWF-APPLY-TEST, audit-323 Z2: a fold that never writes its mean into
#      rw[] left F0..F3 green) the next fold after a fold starts from that
#      fold's mean: "begin self hash" = the last "mean hash", at least once
# Falsifiers: "nc-count" (-DMW_NC_FOLD_COUNT_REFUSED, audit-314 X2) must turn
# F2 red; "nc-self" (-DMW_NC_FOLD_SELF_COUNTED, X1) must turn F3 red with F2
# green. Both with F0 F1 green (the situation arose). "nc-apply"
# (-DMW_NC_FOLD_NO_APPLY, audit-323 Z2) must turn F4 red with F2 F3 green.
# Output: "[mw-fold] <F> PASS|FAIL ...", then ALL PASS (exit 0) or RED (1);
# with nc-*: "[mw-fold] NC RED as expected" (exit 0).
# Rebuilds boot/linux* with EXTRA_CFLAGS and cleans it afterwards.
# Env: MWF_PORT (default 7637), MWF_KEEP (copy the logs there).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
MODE="${1:-plain}"
CF="-DMW_TEST_FOLD"
case "$MODE" in
    plain) ;;
    nc-count) CF="$CF -DMW_NC_FOLD_COUNT_REFUSED" ;;
    nc-self)  CF="$CF -DMW_NC_FOLD_SELF_COUNTED" ;;
    nc-apply) CF="$CF -DMW_NC_FOLD_NO_APPLY" ;;
    *) echo "usage: $0 [plain|nc-count|nc-self|nc-apply]"; exit 2 ;;
esac
WORK="$(mktemp -d /tmp/mwf.XXXXXX)"
make -C "$BOOT" clean >/dev/null 2>&1
make -C "$BOOT" EXTRA_CFLAGS="$CF" > "$WORK/build.log" 2>&1 \
    || { echo "[mw-fold] build FAIL"; tail -20 "$WORK/build.log"; exit 1; }
[ -x "$ROOT/relay/relay" ] || make -C "$ROOT/relay" >/dev/null || exit 1
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
PORT="${MWF_PORT:-7637}"
LOG="$WORK/logs"; mkdir -p "$LOG"
declare -A PID
RELAY=0; REDS=""
res() { echo "[mw-fold] $1 $2${3:+ $3}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
cleanup() {
    for i in 1 2 3; do
        [ "${PID[$i]:-0}" != 0 ] && kill -9 "${PID[$i]}" 2>/dev/null
        eval "exec $((i + 2))>&-" 2>/dev/null
    done
    [ "$RELAY" != 0 ] && kill -9 "$RELAY" 2>/dev/null
    wait 2>/dev/null
    make -C "$BOOT" clean >/dev/null 2>&1
    [ -n "${MWF_KEEP:-}" ] && cp -r "$LOG" "$MWF_KEEP"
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
start_node() {  # <i> [env...]
    local i="$1" fifo="$WORK/f$1"; shift
    mkfifo "$fifo"; mkdir -p "$WORK/d$i"
    env "$@" PKERNEL_NODE_ID="$i" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$WORK/d$i" PKERNEL_RELAY="127.0.0.1:$PORT" \
        "$BOOT/p-kernel" < "$fifo" > "$LOG/node$i.log" 2>&1 &
    PID[$i]=$!
    eval "exec $((i + 2))<>\"$fifo\""
}
send() { local i="$1"; shift; printf '%s\n' "$*" >&$((i + 2)); }
# scan: read node 1's folds into blocks (begin self .. FOLD / no-op line) and
# print "f0 f1 f2bad f3bad meanbad folds f4bad f4checked" (counts)
scan() {
    tr -d '\r' < "$LOG/node1.log" | awk '
        function close_block(kpeers) {
            if (!open) return
            if (selfbad && took >= 1) f0++
            if (kpeers >= 0 && kpeers != took) f2bad++
            if (selfbad && took == 1 && kpeers >= 0) { if (meanh != tookh) f3bad++ }
            if (kpeers >= 1 && meanh != "") pending = meanh
            open = 0
        }
        /\[mw-fold\] begin self/ { close_block(-1); open = 1; took = 0; meanh = ""; tookh = "";
                                   selfbad = ($0 ~ /sane=0/)
                                   if (pending != "") { match($0, /hash=[0-9]+/); f4chk++
                                       if (substr($0, RSTART + 5, RLENGTH - 5) != pending) f4bad++ }
                                   pending = "" }
        /\[mw-fold\] took row/   { if (!open) next; took++; match($0, /hash=[0-9]+/); tookh = substr($0, RSTART + 5, RLENGTH - 5)
                                   if ($0 ~ /sane=0/) { f2bad++; f1++ } }
        /refused a peer.s rw/    { if (open) f1++ }
        /\[mw-fold\] mean /      { match($0, /hash=[0-9]+/); meanh = substr($0, RSTART + 5, RLENGTH - 5)
                                   if ($0 ~ /sane=0/) meanbad++ }
        /\[onemind\] FOLD: merged/ { if (!open) next; match($0, /U [0-9]+ peer/); k = substr($0, RSTART + 2, RLENGTH - 7) + 0
                                   if (meanh == "") next; folds++; close_block(k) }
        /fold: no region peer with a newer epoch/ { close_block(0) }
        END { printf "%d %d %d %d %d %d %d %d\n", f0, f1, f2bad, f3bad, meanbad, folds, f4bad, f4chk }'
}
# (one fold prints: begin self, refused/took lines, mean, then the FOLD line;
# a fold that takes nobody ends on the "no region peer" line instead)

"$ROOT/relay/relay" -p "$PORT" > "$LOG/relay.log" 2>&1 & RELAY=$!
sleep 1
start_node 1
wait_for "$LOG/node1.log" 'mind_net_task up' 90
send 1 "mind teach sky green"
wait_for "$LOG/node1.log" 'teacher_agree' 60
send 1 "mind wait 90"
wait_for "$LOG/node1.log" 'wait: drained' 120
send 1 "mind poison"
wait_for "$LOG/node1.log" 'poisoned my rw' 30 || res F0 FAIL "mind poison did not answer"

start_node 2
start_node 3 PKERNEL_TEST_PUB_NAN=1
wait_for "$LOG/node2.log" 'mind_net_task up' 90
wait_for "$LOG/node3.log" 'mind_net_task up' 90
send 2 "mind wait 90"
send 3 "mind wait 90"
n=0; s="0 0 0 0 0 0 0 0"
while [ "$n" -lt 75 ]; do
    send 1 "mind merge"; sleep 4; n=$((n + 1))
    s=$(scan)
    set -- $s
    [ "$1" -ge 1 ] && [ "$2" -ge 1 ] && { send 1 "mind merge"; sleep 5; s=$(scan); break; }
done
# F4 needs a fold after a fold that took a source: a few more pulses
n=0
while [ "$n" -lt 6 ]; do
    set -- $s
    [ "$8" -ge 1 ] && break
    send 1 "mind merge"; sleep 4; s=$(scan); n=$((n + 1))
done
set -- $s
F0=$1; F1=$2; F2B=$3; F3B=$4; MB=$5; FOLDS=$6; F4B=$7; F4N=$8
[ "$F0" -ge 1 ] && res F0 PASS "$F0 fold(s) with my own rw[] broken" || res F0 FAIL "no fold with a broken self took a source"
[ "$F1" -ge 1 ] && res F1 PASS "node 3's broken rw[] met $F1 time(s)" || res F1 FAIL "node 3's broken rw[] never reached a fold"
[ "$F2B" = 0 ] && res F2 PASS "no broken source counted ($FOLDS folds)" || res F2 FAIL "$F2B count(s) of a broken source or FOLD k != took"
[ "$F3B" = 0 ] && [ "$MB" = 0 ] && res F3 PASS "a broken self is replaced by the one sane source, bit for bit" \
    || res F3 FAIL "$F3B fold(s) with a broken self set another mean, $MB mean(s) not sane"
[ "$F4N" -ge 1 ] && [ "$F4B" = 0 ] && res F4 PASS "the next fold began from the mean ($F4N time(s))" \
    || res F4 FAIL "$F4B of $F4N next fold(s) began from something else than the mean"
tr -d '\r' < "$LOG/node1.log" | grep -aE '\[mw-fold\]|refused a peer|FOLD: merged|my own rw' | tail -14 | sed 's/^/[mw-fold]   node1 /'

if [ "$MODE" != plain ]; then
    case " $REDS " in *" F0 "*|*" F1 "*) echo "[mw-fold] NC precondition red:$REDS"; exit 1 ;; esac
    want=F2; [ "$MODE" = nc-self ] && want=F3; [ "$MODE" = nc-apply ] && want=F4
    case " $REDS " in *" $want "*)
        if [ "$MODE" = nc-self ] || [ "$MODE" = nc-apply ]; then
            case " $REDS " in *" F2 "*) echo "[mw-fold] NC red beyond its target:$REDS"; exit 1 ;; esac
        fi
        if [ "$MODE" = nc-apply ]; then
            case " $REDS " in *" F3 "*) echo "[mw-fold] NC red beyond its target:$REDS"; exit 1 ;; esac
        fi
        echo "[mw-fold] NC RED as expected:$REDS"; exit 0 ;; esac
    echo "[mw-fold] NC did not go red as expected:$REDS"; exit 1
fi
[ -z "$REDS" ] && { echo "[mw-fold] ALL PASS"; exit 0; }
echo "[mw-fold] RED:$REDS"; exit 1
