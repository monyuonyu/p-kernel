#!/bin/bash
# tests/host/run_perm_stage.sh — ROADMAP 2-1 (the first cut, [perm-stage]):
# one command, `perm`, reads what this node is allowed to do now on the eight
# levels (L0 observe .. L7 modify the OS), each from the gate the code really
# obeys; a change of the allowed set is appended to the self lineage
# ("self/lin", kind LM_SELF_EV_PERM) and `perm history` reads it back.
# Written before the code: on master `perm` does not exist, so p1 is red.
#
# One node, no network, a fresh PKERNEL_PFS_DIR.
#   p1 list      8 level lines "[perm] L<n> <name> allow|deny ..." in order
#                observe remember learn publish model code deploy os
#   p2 stage     the "[perm] stage L<k>" line is the highest k with L0..Lk
#                all allowed (computed here from the level lines)
#   p3 agrees    the table follows the gate the shell obeys: before `stop now`
#                L1 is allow and `mind teach` is taken; after it L1 is deny
#                and `mind teach` is refused; after `stop resume` allow again
#   p4 history   `perm history` lists the boot record and one record per
#                change (stop, resume): 3 records, the stop one without L1
#   p5 survives  after a restart on the same dir the history is the same 3
#                records (the boot state equals the last record: no new one)
#   PERM-ARK-TEST (PERM-MEMONLY keeps history only where it outlives the process):
#   p6 ark       an ARK image alone (PKERNEL_PFS_BACKEND=ark, no PKERNEL_PFS_DIR):
#                boot, `stop now`, `perm history` lists 2 records, boot and stop,
#                without the memory-only note, and the image file is there;
#                p6 restart: a second life on that image lists those 2 first,
#                then its own (the stop itself is kept in PKERNEL_PFS_DIR only)
#   p7 memory    no PKERNEL_PFS_DIR, no ARK: the same steps list 0 records and say
#                "memory-only p-fs: no history is kept"
# Negative controls: -DPERM_NC_NO_HIST (nothing appended) -> p4, p5 red;
# -DPERM_NC_LIE (L1 always reads allow) -> p3 red (and p4, p5: no change recorded);
# -DPERM_NC_ARKLESS (the ARK image left out of the judgement) -> p6 red;
# -DPERM_NC_MEMWRITE (history written to a memory-only p-fs) -> p7 red.
# Output: "[permt] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
# Env: PERMT_KERNEL (binary to test), PERMT_LOGDIR (default mktemp).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${PERMT_KERNEL:-$BOOT/p-kernel}"
if [ -z "${PERMT_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[permt] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[permt] FATAL: no kernel at $KERNEL"; exit 1; }
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET
LOGDIR="${PERMT_LOGDIR:-$(mktemp -d /tmp/permt.XXXXXX)}"
mkdir -p "$LOGDIR"
REDS=""
res() { echo "[permt] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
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
start_kernel() {  # <log>
    local fifo="$LOGDIR/in.$$"
    rm -f "$fifo"; mkfifo "$fifo"
    PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$D" "$KERNEL" <"$fifo" >"$1" 2>&1 &
    KPID=$!; exec 7>"$fifo"; rm -f "$fifo"
    sleep 2
}
# the last block of `perm` output (from the first level line to the stage line)
# printed after the n-th "perm" marker
perm_block() {  # <log> <n>  -> level and stage lines of the n-th table
    awk -v want="$2" '/^\[perm\] L0 / { k++ } k == want && /^\[perm\] (L[0-7] |stage )/ { print }' "$1" | tr -d '\r'
}
level_state() {  # <block file> <level digit> -> allow|deny|none
    local s
    s=$(grep -aE "^\[perm\] L$2 " "$1" | head -1 | awk '{ print $4 }')
    echo "${s:-none}"
}
echo "[permt] kernel=$KERNEL logs=$LOGDIR"
D="$LOGDIR/d"; rm -rf "$D"; mkdir -p "$D"

# ---- life 1 -------------------------------------------------------------
L="$LOGDIR/life1.log"
start_kernel "$L"
printf 'perm\n' >&7
wait_count "$L" '^\[perm\] stage |usage: |Unknown|unknown' 1 30
printf 'mind teach sky blue\n' >&7
wait_count "$L" 'teach "sky"->"blue"|refused' 1 60
printf 'stop now\n' >&7
wait_count "$L" '\[stop\] stopped 1' 1 30
printf 'perm\n' >&7
wait_count "$L" '^\[perm\] stage ' 2 30
printf 'mind teach sky green\n' >&7
wait_count "$L" 'teach "sky"->"green"|\[stop\] refused' 1 60
printf 'stop resume\n' >&7
wait_count "$L" '\[stop\] stopped 0' 1 30
printf 'perm\n' >&7
wait_count "$L" '^\[perm\] stage ' 3 30
printf 'perm history\n' >&7
wait_count "$L" '^\[perm\] history: ' 1 30
sleep 1
stop_kernel

perm_block "$L" 1 > "$LOGDIR/t1.txt"
perm_block "$L" 2 > "$LOGDIR/t2.txt"
perm_block "$L" 3 > "$LOGDIR/t3.txt"

# p1: the eight level lines, in order, each allow or deny
want="L0:observe L1:remember L2:learn L3:publish L4:model L5:code L6:deploy L7:os"
got=$(grep -aE '^\[perm\] L[0-7] ' "$LOGDIR/t1.txt" | awk '{ printf "%s:%s ", $2, $3 }' | sed 's/ $//')
bad=$(grep -aE '^\[perm\] L[0-7] ' "$LOGDIR/t1.txt" | awk '$4 != "allow" && $4 != "deny"' | wc -l)
if [ "$got" = "$want" ] && [ "$bad" = 0 ]; then res p1-list PASS "8 levels"
else res p1-list FAIL "got [$got] (want [$want]), $bad line(s) neither allow nor deny"; fi

# p2: the stage is the highest k with L0..Lk allowed (-1 when L0 is denied)
k=-1
for i in 0 1 2 3 4 5 6 7; do
    [ "$(level_state "$LOGDIR/t1.txt" "$i")" = allow ] || break
    k=$i
done
st=$(grep -aE '^\[perm\] stage ' "$LOGDIR/t1.txt" | head -1 | awk '{ print $3 }')
if [ -n "$st" ] && [ "$st" = "L$k" ] || { [ "$k" = -1 ] && [ "$st" = none ]; }; then
    res p2-stage PASS "stage $st"
else res p2-stage FAIL "stage line [$st], the level lines give L$k"; fi

# p3: L1 follows the stop gate, and the shell obeys the same gate
a1=$(level_state "$LOGDIR/t1.txt" 1); a2=$(level_state "$LOGDIR/t2.txt" 1); a3=$(level_state "$LOGDIR/t3.txt" 1)
taken=$(cnt "$L" 'teach "sky"->"blue"')
refused=$(cnt "$L" '\[stop\] refused: mind teach')
leaked=$(cnt "$L" 'teach "sky"->"green"')
if [ "$a1" = allow ] && [ "$a2" = deny ] && [ "$a3" = allow ] \
   && [ "$taken" -ge 1 ] && [ "$refused" -ge 1 ] && [ "$leaked" = 0 ]; then
    res p3-agrees PASS "L1 allow/deny/allow, teach taken then refused"
else
    res p3-agrees FAIL "L1 $a1/$a2/$a3 (want allow/deny/allow), taken $taken refused $refused leaked $leaked"
fi

# p4: the history in the lineage: boot, stop, resume
awk '/^\[perm\] history of/ { b = "" } { b = b $0 "\n" } END { printf "%s", b }' "$L" | tr -d '\r' > "$LOGDIR/h1.txt"
nrec=$(grep -ac '^\[perm\]   rec ' "$LOGDIR/h1.txt")
causes=$(grep -a '^\[perm\]   rec ' "$LOGDIR/h1.txt" | sed -n 's/.* cause \([a-z]*\).*/\1/p' | tr '\n' ' ' | sed 's/ $//')
l1s=$(grep -a '^\[perm\]   rec ' "$LOGDIR/h1.txt" | sed -n 's/.* L1 \([a-z]*\).*/\1/p' | tr '\n' ' ' | sed 's/ $//')
if [ "$nrec" = 3 ] && [ "$causes" = "boot stop stop" ] && [ "$l1s" = "allow deny allow" ]; then
    res p4-history PASS "3 records: $causes / L1 $l1s"
else res p4-history FAIL "$nrec record(s), causes [$causes] (want [boot stop stop]), L1 [$l1s] (want [allow deny allow])"; fi

# ---- life 2: the same dir --------------------------------------------------
L2="$LOGDIR/life2.log"
start_kernel "$L2"
printf 'perm history\n' >&7
wait_count "$L2" '^\[perm\] history: ' 1 30
sleep 1
stop_kernel
awk '/^\[perm\] history of/ { b = "" } { b = b $0 "\n" } END { printf "%s", b }' "$L2" | tr -d '\r' > "$LOGDIR/h2.txt"
n2=$(grep -ac '^\[perm\]   rec ' "$LOGDIR/h2.txt")
if [ "$nrec" = 3 ] && [ "$n2" = 3 ] && cmp -s <(grep -a '^\[perm\]   rec ' "$LOGDIR/h1.txt" | sed 's/ at [0-9]* ms//') \
                                           <(grep -a '^\[perm\]   rec ' "$LOGDIR/h2.txt" | sed 's/ at [0-9]* ms//'); then
    res p5-survives PASS "the same 3 records after a restart"
else res p5-survives FAIL "life 1 $nrec record(s), life 2 $n2 (want 3 and the same)"; fi

# ---- p6, p7: the kind of p-fs (PERM-ARK-TEST) --------------------------------
kind_life() {  # <log> <env...>: boot, stop now, perm history, on a p-fs given only by <env...>
    local log=$1; shift
    local fifo="$LOGDIR/in6.$$"
    rm -f "$fifo"; mkfifo "$fifo"
    env -u PKERNEL_PFS_DIR -u PKERNEL_PFS_BACKEND -u PKERNEL_ARK_IMG "$@" PKERNEL_NODE_ID=1 \
        "$KERNEL" <"$fifo" >"$log" 2>&1 &
    KPID=$!; exec 7>"$fifo"; rm -f "$fifo"
    sleep 2
    printf 'stop now\n' >&7
    wait_count "$log" '\[stop\] stopped 1' 1 30
    printf 'perm history\n' >&7
    wait_count "$log" '^\[perm\] history: ' 1 30
    sleep 1
    stop_kernel
}
hist_of() {  # <log> -> "<n records>|<causes>|<memory-only note 0/1>"
    local h n c m
    h=$(awk '/^\[perm\] history of/ { b = "" } { b = b $0 "\n" } END { printf "%s", b }' "$1" | tr -d '\r')
    n=$(printf '%s\n' "$h" | grep -ac '^\[perm\]   rec ')
    c=$(printf '%s\n' "$h" | grep -a '^\[perm\]   rec ' | sed -n 's/.* cause \([a-z]*\).*/\1/p' | tr '\n' ' ' | sed 's/ $//')
    m=$(printf '%s\n' "$h" | grep -ac '^\[perm\] history: .*memory-only p-fs: no history is kept')
    echo "$n|$c|$m"
}
L6="$LOGDIR/ark.log"; IMG="$LOGDIR/ark.img"; rm -f "$IMG"
kind_life "$L6" PKERNEL_PFS_BACKEND=ark PKERNEL_ARK_IMG="$IMG"
h6=$(hist_of "$L6")
if [ "$h6" = "2|boot stop|0" ] && [ -s "$IMG" ]; then
    res p6-ark PASS "ARK image only: 2 records (boot stop)"
else res p6-ark FAIL "ARK image only: [$h6] (want [2|boot stop|0] = records|causes|memory-only note), image $( [ -s "$IMG" ] && echo there || echo missing)"; fi

L6B="$LOGDIR/ark2.log"
kind_life "$L6B" PKERNEL_PFS_BACKEND=ark PKERNEL_ARK_IMG="$IMG"
h6b=$(hist_of "$L6B")
if [ "$h6b" = "4|boot stop boot stop|0" ]; then
    res p6-ark-restart PASS "a restart on the same image: the 2 records are there, 2 more follow"
else res p6-ark-restart FAIL "after a restart: [$h6b] (want [4|boot stop boot stop|0])"; fi

L7="$LOGDIR/mem.log"
kind_life "$L7"
h7=$(hist_of "$L7")
if [ "$h7" = "0||1" ]; then
    res p7-memory PASS "memory-only: 0 records and the note"
else res p7-memory FAIL "memory-only: [$h7] (want [0||1] = records|causes|memory-only note)"; fi

echo "[permt] logs: $LOGDIR"
if [ -z "$REDS" ]; then echo "[permt] ALL PASS"; exit 0; fi
echo "[permt] RED:$REDS"; exit 1
