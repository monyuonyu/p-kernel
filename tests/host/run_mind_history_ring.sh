#!/bin/bash
# tests/host/run_mind_history_ring.sh — work queue MHS-RING (audit-266):
# `mind history` lists the superseded values from the conflict ring (MC_MAX
# 8 records shared by every key) and the forgotten ones from mind.mf (MF_MAX
# 8). A record pushed out of a ring was left out of the history SILENTLY: the
# footer counted only what it listed (`mind explain` says "N older dropped",
# history did not). Written before the change; on master g1 is red (g2 passes
# there too: the ring lists 8 either way; audit-268 measured it).
#
# One node, no network, a fresh dir. Teach sky with blue and green in turn,
# 10 times (9 revisions, each a new record: its lost value has its own seq),
# then `mind history`.
#   g0 setup    VOID guard: 9 "conflict recorded" lines
#   g1 says     the history prints "[mind]   history: 1 superseded and 0
#               forgotten record(s) dropped from the rings" (9 revisions,
#               ring of 8)
#   g2 listed   8 "superseded by" lines in that history (the ring is full:
#               what is listed and what is counted as dropped add up to 9)
# Negative control: -DMIND_HISTORY_NODROP (the footer line is not printed)
# -> g1 red.
# Output: "[mring] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
# Env: MHR_KERNEL (binary to test), MHR_LOGDIR (default mktemp).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${MHR_KERNEL:-$BOOT/p-kernel}"
if [ -z "${MHR_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[mring] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[mring] FATAL: no kernel at $KERNEL"; exit 1; }
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET
LOGDIR="${MHR_LOGDIR:-$(mktemp -d /tmp/mring.XXXXXX)}"
mkdir -p "$LOGDIR"
REDS=""
res() { echo "[mring] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
KPID=""
stop_kernel() {
    if [ -n "$KPID" ]; then kill -9 "$KPID" 2>/dev/null; wait "$KPID" 2>/dev/null; fi
    KPID=""; exec 7>&- 2>/dev/null
}
trap stop_kernel EXIT
cnt() { grep -acE "$2" "$1" 2>/dev/null; }
wait_count() {  # <file> <ERE> <count> <secs>
    local n=0
    while [ "$n" -lt "$(( $4 * 2 ))" ]; do
        [ "$(cnt "$1" "$2")" -ge "$3" ] && return 0
        sleep 0.5; n=$((n + 1))
    done
    return 1
}
echo "[mring] kernel=$KERNEL logs=$LOGDIR"
D="$LOGDIR/d"; rm -rf "$D"; mkdir -p "$D"
L="$LOGDIR/life.log"
fifo="$LOGDIR/in.$$"; rm -f "$fifo"; mkfifo "$fifo"
PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$D" "$KERNEL" <"$fifo" >"$L" 2>&1 &
KPID=$!; exec 7>"$fifo"; rm -f "$fifo"
sleep 2
printf 'mind teach sky blue\n' >&7
wait_count "$L" 'teach "sky"->"blue"' 1 120
for k in 1 2 3 4 5 6 7 8 9; do
    if [ $((k % 2)) = 1 ]; then v=green; else v=blue; fi
    printf 'mind teach sky %s\n' "$v" >&7
    wait_count "$L" 'conflict recorded' "$k" 120 || echo "[mring] note: revision $k not recorded in 120 s"
done
sleep 2
printf 'mind history\n' >&7
wait_count "$L" 'history: [0-9]+ value|usage: mind' 1 30
sleep 2
stop_kernel
nrec=$(cnt "$L" 'conflict recorded')
if [ "$nrec" = 9 ]; then res g0-setup PASS "9 revisions recorded"
else res g0-setup FAIL "VOID: $nrec revisions recorded, want 9"; fi
# the last history block (from its header to the end of the log)
awk '/\[mind\] history of/ { b = "" } { b = b $0 "\n" } END { printf "%s", b }' "$L" | tr -d '\r' > "$LOGDIR/hist.txt"
if grep -aqF '[mind]   history: 1 superseded and 0 forgotten record(s) dropped from the rings' "$LOGDIR/hist.txt"; then
    res g1-says PASS
else res g1-says FAIL "no dropped line: $(grep -a 'history: ' "$LOGDIR/hist.txt" | tr '\n' '|' | cut -c1-200)"; fi
ns=$(grep -ac 'superseded by' "$LOGDIR/hist.txt")
if [ "$ns" = 8 ]; then res g2-listed PASS "8 superseded lines"
else res g2-listed FAIL "$ns superseded lines, want 8"; fi
echo "[mring] logs: $LOGDIR"
if [ -z "$REDS" ]; then echo "[mring] ALL PASS"; exit 0; fi
echo "[mring] RED:$REDS"; exit 1
