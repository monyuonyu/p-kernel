#!/bin/bash
# tests/host/run_mind_snapshot.sh — ROADMAP 1-5, the mind snapshot (PR-1).
# Design and pass lines: docs/architecture/30-module/research/mind-snapshot.md
# (fixed 2026-11-27 BEFORE any implementation; on master every check is red
# because `mind snapshot` does not exist yet).
#
# One hosted node on a durable dir, fed through a FIFO (the run_mind_gen0_a.sh
# shape). Takes T1..T7 in life 1, kills it with SIGKILL, then:
#   life 2 (same dir): show (S4a) and take T8 (S4b)
#   life 3 (a copy of the dir with the head record's block file corrupted): S6
#
#   S1  idem      T2 right after T1 is "unchanged" with T1's id
#   S5  readonly  three `show`, then T3 is "unchanged" with T1's id
#   S2  teach     T3->T4 (mind teach sky blue): facts differs; code floor stop human same
#   S2  stop      T4->T5 (stop key <hex>):     stop differs;  code floor facts human same
#   S2  code      T5->T6 (selfc save snapt.c): code differs;  facts floor stop human same
#   S2  sleep     after "[dmn] sleep: persisted rw[]", T7: r3 differs from T3
#   S3  lineage   the last "linked self/lin seq=n" equals the head seq of
#                 `pfs log self/lin`, and `show` prints "link ok"
#   S4a survive   life 2 `show` prints T7's id
#   S4b retake    life 2 T8: code dtr engrams floor stop human facts = T7's;
#                 r3 = T7's when life 2 printed the weights-restored line.
#                 facts joined the check when mind.fq made the record survive
#                 kill -9 (research/mind-fq-persist.md; before it, RAM only)
#   S6  tamper    life 3 `show` prints "show: unreadable" and not T7's id
#
# Negative controls (memo §3; build with the flag, run this script, the named
# check must go red): MSNAP_NC_BYNAME -> s2-code, MSNAP_NC_NOFACTS -> s2-teach,
# MSNAP_NC_NOLINK -> s3-lineage, MSNAP_NC_SELFLIN -> s1-idem.
#
# Output: "[mind-snap] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
# Env: MSNAP_KERNEL (binary to test), MSNAP_WAIT (s to wait for the sleep
# persist, default 180), MSNAP_LOGDIR (default mktemp).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${MSNAP_KERNEL:-$BOOT/p-kernel}"
if [ -z "${MSNAP_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[mind-snap] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[mind-snap] FATAL: no kernel at $KERNEL"; exit 1; }
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET
WAIT="${MSNAP_WAIT:-180}"
LOGDIR="${MSNAP_LOGDIR:-$(mktemp -d /tmp/msnap.XXXXXX)}"
mkdir -p "$LOGDIR"
REDS=""
res() { echo "[mind-snap] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }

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
# wait_count <log> <ERE> <n> <secs>: until the log has >= n matching lines
wait_count() {
    local t=0
    while [ "$(grep -acE "$2" "$1")" -lt "$3" ] && [ "$t" -lt "$4" ]; do sleep 1; t=$((t + 1)); done
    [ "$(grep -acE "$2" "$1")" -ge "$3" ]
}
HEAD_RE='^\[snap\] (took|unchanged) seq=[0-9]+ id=[0-9a-f]{64}'
take() { send 'mind snapshot'; wait_count "$L1" "$HEAD_RE" "$1" 60; }
# head <log> <n>: "took|unchanged <id>" of the n-th take in the log
head_of() { grep -aE "$HEAD_RE" "$1" | sed -n "${2}p" | sed -E 's/^\[snap\] ([a-z]+) seq=[0-9]+ id=([0-9a-f]{64}).*/\1 \2/'; }
# slot <log> <n> <name>: "<state> <id>" of slot <name> in the n-th take's block
# (slot lines follow their head line, up to the next head line)
slot() {
    awk -v n="$2" -v nm="$3" '
        /^\[snap\] (took|unchanged) seq=/ { k++ ; next }
        k == n && $1 == "[snap]" && $2 == nm { print $3, $5; exit }' "$1" | sed 's/id=//'
}
same() { [ -n "$(slot "$1" "$2" "$4")" ] && [ "$(slot "$1" "$2" "$4")" = "$(slot "$1" "$3" "$4")" ]; }
# arm <check> <n_before> <n_after> <target> <must-same...>
arm() {
    local c="$1" a="$2" b="$3" tg="$4"; shift 4
    local why=""
    if [ -z "$(slot "$L1" "$a" "$tg")" ] || same "$L1" "$a" "$b" "$tg"; then why="$why $tg-not-changed"; fi
    for s in "$@"; do same "$L1" "$a" "$b" "$s" || why="$why $s-changed"; done
    if [ -z "$why" ]; then res "$c" PASS; else res "$c" FAIL "$why"; fi
}

echo "[mind-snap] kernel=$KERNEL logs=$LOGDIR"
D="$LOGDIR/d"; rm -rf "$D"; mkdir -p "$D"
L1="$LOGDIR/life1.log"
start_kernel "$D" "$L1"
sleep 2
# the unit exists before T1, so T5->T6 is a NEW VERSION of the same name (a
# name-only summary, MSNAP_NC_BYNAME, cannot see it; the first save would add a
# name and change even that summary). Added 2026-11-29 with the implementation.
send 'selfc save snapt.c'; sleep 1
take 1; take 2
send 'mind snapshot show'; send 'mind snapshot show'; send 'mind snapshot show'
take 3
send 'mind teach sky blue'; take 4
send 'stop key 1111111111111111111111111111111111111111111111111111111111111111'; take 5
send 'selfc save snapt.c'; sleep 1; take 6
wait_count "$L1" '\[dmn\] sleep: persisted rw\[\]' 1 "$WAIT" || echo "[mind-snap] note: no sleep persist in ${WAIT}s"
take 7
send 'pfs log self/lin'; send 'mind snapshot show'; sleep 3
stop_kernel

H1="$(head_of "$L1" 1)"; H2="$(head_of "$L1" 2)"; H3="$(head_of "$L1" 3)"; H7="$(head_of "$L1" 7)"
ID1="${H1#* }"; ID7="${H7#* }"
if [ -n "$H1" ] && [ "$H2" = "unchanged $ID1" ]; then res s1-idem PASS; else res s1-idem FAIL "T1=[$H1] T2=[$H2]"; fi
if [ -n "$H1" ] && [ "$H3" = "unchanged $ID1" ]; then res s5-readonly PASS; else res s5-readonly FAIL "T3=[$H3]"; fi
arm s2-teach 3 4 facts code floor stop human
arm s2-stop  4 5 stop  code floor facts human
arm s2-code  5 6 code  facts floor stop human
if [ -n "$(slot "$L1" 3 r3)" ] && ! same "$L1" 3 7 r3; then res s2-sleep PASS; else res s2-sleep FAIL "r3 T3=[$(slot "$L1" 3 r3)] T7=[$(slot "$L1" 7 r3)]"; fi
LN="$(grep -aoE '^\[snap\] linked self/lin seq=[0-9]+' "$L1" | tail -1 | grep -oE '[0-9]+$')"
LH="$(grep -aA1 "^\[pfs\] log 'self/lin'" "$L1" | grep -aoE 'seq=[0-9]+' | tail -1 | grep -oE '[0-9]+$')"
if [ -n "$LN" ] && [ "$LN" = "$LH" ] && grep -aqF '[snap] link ok' "$L1"; then res s3-lineage PASS
else res s3-lineage FAIL "linked=[$LN] pfs-head=[$LH]"; fi

# life 3 needs the untouched dir of life 1, so copy before life 2 writes to it
cp -a "$D" "$LOGDIR/d3"
L2="$LOGDIR/life2.log"
printf 'mind snapshot show\nmind snapshot\nexit\n' \
    | timeout 220 env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$D" "$KERNEL" >"$L2" 2>&1
if [ -n "$ID7" ] && grep -aqE "^\[snap\] show seq=[0-9]+ id=$ID7" "$L2"; then res s4-survive PASS; else res s4-survive FAIL "T7=[$ID7]"; fi
# T8 is the first take block in life 2; compare with T7 of life 1 across logs
why=""
for s in code dtr engrams floor stop human facts; do
    a="$(slot "$L1" 7 "$s")"; b="$(slot "$L2" 1 "$s")"
    { [ -n "$a" ] && [ "$a" = "$b" ]; } || why="$why $s"
done
if grep -aqF '[mind] restored learned weights from durable store' "$L2"; then
    a="$(slot "$L1" 7 r3)"; b="$(slot "$L2" 1 r3)"
    { [ -n "$a" ] && [ "$a" = "$b" ]; } || why="$why r3"
fi
if [ -z "$why" ]; then res s4-retake PASS; else res s4-retake FAIL "changed:$why"; fi
echo "[mind-snap] s4-facts T7=[$(slot "$L1" 7 facts)] T8=[$(slot "$L2" 1 facts)]"

L3="$LOGDIR/life3.log"
if [ -n "$ID7" ] && [ -f "$LOGDIR/d3/$ID7" ]; then
    python3 -c 'import sys; n=len(open(sys.argv[1],"rb").read()); open(sys.argv[1],"wb").write(b"\xa5"*n)' "$LOGDIR/d3/$ID7"
    printf 'mind snapshot show\nexit\n' \
        | timeout 220 env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$LOGDIR/d3" "$KERNEL" >"$L3" 2>&1
    if grep -aqF '[snap] show: unreadable' "$L3" && ! grep -aqE "^\[snap\] show seq=[0-9]+ id=$ID7" "$L3"; then
        res s6-tamper PASS; else res s6-tamper FAIL "show did not refuse the corrupted record"; fi
else
    res s6-tamper FAIL "no block file for T7's id [$ID7]"
fi

echo "[mind-snap] logs: $LOGDIR"
if [ -z "$REDS" ]; then echo "[mind-snap] ALL PASS"; exit 0; fi
echo "[mind-snap] RED:$REDS"; exit 1
