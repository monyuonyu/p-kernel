#!/bin/bash
# tests/unbounded/run_n3_rowfull.sh — N3 4b, limit ① of audit-259
# (docs/architecture/30-module/research/n3-row-ring.md §17, §18): since §16
# step 2 every id, narrow ones too, takes a row from one ring of PK_NODE_ROWS
# rows. When the ring is full (and no row is idle PK_ROW_IDLE_MS) a new id is
# refused and counted (drpc.c row_refused) — but nothing showed the count, and
# the live tests (rowshift, swim cap) stayed green on a ring of 6 rows with 12
# nodes: no test saw a refusal. This one does.
#   relay + N (6) narrow nodes PKERNEL_NODE_ID 1..N on one build with
#   -DPK_NODE_ROWS=C (N3RF_ROWS, default 96 = the shipped ring). After the
#   wait, `nodes` and `region` on every node:
#   F1  every node prints "[rows] used U/C refused F given G" with C == N3RF_ROWS
#   F2  C >= N: U == N and F == 0 (every id has its row, none refused)
#       C <  N: U == C and F > 0  (the ring is full and the refusals counted)
#   F3  the region lists only ids with a row: members <= U, size == members;
#       C >= N: size == N (every live node is a member)
#   F4  every node is alive and answered (printed the [rows] line)
#   F5  one coordinator: every node's last "[region] id=" is the same
#       (fix/region-rowless: a live peer without a row still counts for the
#       coordinator, the lowest id; -DN3R_NC_REGION_ROWLESS => F5 RED)
#   F6  (only N3RF_SUPER=1, every node PKERNEL_SUPERNODE=1) one supernode on every node
#   F7  (only N3RF_SUPER=1) that supernode is the coordinator (the lowest live id) on all N
#   F8  (only N3RF_WIDE=1) no v1 probe of a nobody: [swim] probes direct_tmo 0 on all N
# Measured on a full ring (C < N): a live peer without a row is not a member
# of the region (region.c: `if (r < 0) continue`) — the limit, by number,
# printed as "[n3-rowfull] note"; not a check (the design of §3: refuse and
# count). Negative control: -DN3R_NC_NO_REFUSE_COUNT (a refusal not counted)
# on a ring C < N => F2 RED only.
# Env: N3RF_KERNEL (binary; default the tree's hosted build), N3RF_ROWS (96), N3RF_LATE (20 s), N3RF_SUPER (0),
#      N3RF_N (6), N3RF_PORT (7771), N3RF_WAIT (90 s), N3RF_LOGDIR (keep logs),
#      N3RF_WIDE (0; 1 = every node a wide id 300+i), N3RF_TAU (250 ms, 1000 when wide).
# Output: "[n3-rowfull] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
KERNEL="${N3RF_KERNEL:-$ROOT/boot/linux_x86_64/p-kernel}"
[ -x "$KERNEL" ] || { echo "[n3-rowfull] FATAL: no kernel at $KERNEL"; exit 1; }
RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
[ -x "$RELAY" ] || { echo "[n3-rowfull] FATAL: no relay"; exit 1; }
C="${N3RF_ROWS:-96}"; N="${N3RF_N:-6}"
PORT="${N3RF_PORT:-7771}"
WAIT="${N3RF_WAIT:-90}"
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
# tau: 250 ms; N3RF_WIDE=1 uses 1000 ms (N3RF_TAU): a wide peer's RTT (v2 PING)
# ran 25-267 ms on one loaded host, and over 250 ms one node dropped id 300 from
# its region and split the coordinator for that reason, not for rows (12-07)
if [ "${N3RF_WIDE:-0}" = 1 ]; then export PKERNEL_REGION_TAU_MS="${N3RF_TAU:-1000}"
else export PKERNEL_REGION_TAU_MS="${N3RF_TAU:-250}"; fi
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_PFS_DIR PKERNEL_PFS_BACKEND PKERNEL_SUPERNODE \
      PKERNEL_NODE_SEED PKERNEL_NODE_WIDE PKERNEL_N2C_TEST_WIDE0
d=$(mktemp -d); PIDS=""
trap 'kill $PIDS 2>/dev/null; rm -rf "$d"' EXIT
REDS=""
res() { echo "[n3-rowfull] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }

"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & PIDS="$!"
sleep 1
NPID=()
start() {
    i=$1
    mkfifo "$d/f$i"
    # N3RF_WIDE=1: every node a wide id 300+i (the test hook of run_n2c_wide.sh),
    # its own PKERNEL_PFS_DIR for its key; the region's wide loop then holds the
    # coordinator (audit-261 limit: that loop's rowless line had no test)
    if [ "${N3RF_WIDE:-0}" = 1 ]; then
        mkdir -p "$d/p$i"
        set -- PKERNEL_NODE_WIDE=1 PKERNEL_N2C_TEST_WIDE0=$((300 + i)) PKERNEL_PFS_DIR="$d/p$i"
    elif [ "${N3RF_PFS:-0}" = 1 ]; then
        # WIDE-RTT diag: narrow ids on persistent nodes (a resident baby is born)
        mkdir -p "$d/p$i"
        set -- PKERNEL_NODE_ID="$i" PKERNEL_PFS_DIR="$d/p$i"
    else
        set -- PKERNEL_NODE_ID="$i"
    fi
    env "$@" PKERNEL_SUPERNODE="${N3RF_SUPER:-0}" PKERNEL_AUTONET=1 PKERNEL_RELAY="127.0.0.1:$PORT" \
        timeout $((WAIT + 120)) "$KERNEL" < "$d/f$i" > "$d/l$i.log" 2>&1 &
    NPID[$i]=$!; PIDS="$PIDS $!"
    eval "exec $((i + 10))<>\"\$d/f\$i\""
}
# NODE_ID 1 (id 0, the lowest) starts last, N3RF_LATE (20) s after the others
# are ready: on a ring C < N the others' rings are full by then, so id 0 finds
# no row there (F5 was red 2 of 4 runs when all started together, 12-07)
for i in $(seq 2 "$N"); do start "$i"; done
for i in $(seq 2 "$N"); do wait_for "$d/l$i.log" 'P1 replication ready' 60 || echo "[n3-rowfull] node $i: no 'P1 replication ready'"; done
sleep "${N3RF_LATE:-20}"
start 1
wait_for "$d/l1.log" 'P1 replication ready' 60 || echo "[n3-rowfull] node 1: no 'P1 replication ready'"

clean() { tr -d '\r' < "$d/l$1.log" | sed 's/^\(p-kernel> \)*//'; }
rowsline() { clean "$1" | grep -a '^\[rows\] used ' | tail -1; }
members() { clean "$1" | grep -a '^\[region\] members:' | tail -1 | grep -oE 'node[0-9]+' | sort -u | wc -l; }
rsize() { clean "$1" | grep -a '^\[region\] id=' | tail -1 | grep -oE 'size=[0-9]+' | head -1 | cut -d= -f2; }
ask() { for i in $(seq 1 "$N"); do printf 'nodes\nregion\n' >&$((i + 10)); done; }
# ask until every node lists all N in its region (C >= N), or WAIT runs out
t=0
while [ "$t" -lt "$WAIT" ]; do
    ask; sleep 3; t=$((t + 3))
    ok=1
    for i in $(seq 1 "$N"); do [ "$(members "$i")" = "$N" ] || ok=0; done
    [ "$ok" = 1 ] && break
done
ask; sleep 3
echo "[n3-rowfull] asked for ${t}s, ring C=$C, N=$N"
for i in $(seq 1 "$N"); do
    L="$(rowsline "$i")"
    U=$(echo "$L" | sed -n 's/^\[rows\] used \([0-9]*\)\/\([0-9]*\) refused \([0-9]*\) given \([0-9]*\).*/\1/p')
    CC=$(echo "$L" | sed -n 's/^\[rows\] used \([0-9]*\)\/\([0-9]*\) refused \([0-9]*\) given \([0-9]*\).*/\2/p')
    F=$(echo "$L" | sed -n 's/^\[rows\] used \([0-9]*\)\/\([0-9]*\) refused \([0-9]*\) given \([0-9]*\).*/\3/p')
    if [ -n "$U" ] && [ "$CC" = "$C" ]; then res "F1.$i" PASS "$L"
    else res "F1.$i" FAIL "${L:-no [rows] line}, want used U/$C"; fi
    if [ -z "$U" ]; then res "F2.$i" FAIL "no counts"
    elif [ "$C" -ge "$N" ]; then
        [ "$U" = "$N" ] && [ "$F" = 0 ] && res "F2.$i" PASS "used $U refused $F" \
            || res "F2.$i" FAIL "used $U refused $F, want used $N refused 0"
    else
        [ "$U" = "$C" ] && [ "$F" -gt 0 ] && res "F2.$i" PASS "used $U refused $F" \
            || res "F2.$i" FAIL "used $U refused $F, want used $C refused > 0"
    fi
    m="$(members "$i")"; s="$(rsize "$i")"
    if [ -z "$U" ] || [ -z "$s" ]; then res "F3.$i" FAIL "members $m size ${s:-none} used ${U:-none}"
    elif [ "$m" -le "$U" ] && [ "$s" = "$m" ] && { [ "$C" -lt "$N" ] || [ "$m" = "$N" ]; }; then
        res "F3.$i" PASS "members $m size $s"
    else res "F3.$i" FAIL "members $m size $s used $U (C=$C N=$N)"; fi
    [ "$C" -lt "$N" ] && echo "[n3-rowfull] note node $i: region members $m of $N live (ring $C full, refused ${F:-?})"
    if kill -0 "${NPID[$i]}" 2>/dev/null && [ -n "$L" ]; then res "F4.$i" PASS "alive"
    else res "F4.$i" FAIL "dead or silent"; fi
done
# F5 (added 12-07 ~04:35, before fix/region-rowless): one coordinator. Every
# node's last "[region] id=" is the same. On a full ring master d5d19d10 splits
# (the node whose own row others lack calls itself coordinator, the rest pick
# the lowest id they have a row for).
coords="$(for i in $(seq 1 "$N"); do clean "$i" | grep -a '^\[region\] id=' | tail -1 | grep -oE 'id=[0-9]+'; done | sort | uniq -c | tr '\n' ' ')"
if [ "$(for i in $(seq 1 "$N"); do clean "$i" | grep -a '^\[region\] id=' | tail -1 | grep -oE 'id=[0-9]+'; done | sort -u | wc -l)" = 1 ]; then
    res F5 PASS "one coordinator: $coords"
else res F5 FAIL "coordinators: $coords"; fi
# F6 (12-07 05:05, test first, only with N3RF_SUPER=1: every node
# PKERNEL_SUPERNODE=1): one supernode. Every node's last "[region] supernode="
# is the same. region.c rows_select reads super_capable by row, so on a full
# ring a node picks the lowest capable id it has a row for: on fix/region-
# rowless 9b3e346c (ring 4) node0 / node1 / node2 (a probe, 2 of 2); ring 96: node0.
if [ "${N3RF_SUPER:-0}" = 1 ]; then
    sns="$(for i in $(seq 1 "$N"); do clean "$i" | grep -a '^\[region\] supernode=' | tail -1; done | sort | uniq -c | tr '\n' ' ')"
    if [ "$(for i in $(seq 1 "$N"); do clean "$i" | grep -a '^\[region\] supernode=' | tail -1; done | sort -u | wc -l)" = 1 ]; then
        res F6 PASS "one supernode: $sns"
    else res F6 FAIL "supernodes: $sns"; fi
    # F7 (audit-263): every node is a volunteer, so the supernode is the lowest
    # live id = the coordinator, on all N nodes. F6 alone stayed green when
    # rl_pick's compare was reversed and all six agreed on node1 (1 run of 2).
    c0="$(clean 1 | grep -a '^\[region\] id=' | tail -1 | grep -oE 'id=[0-9]+' | cut -d= -f2)"
    ok=0
    for i in $(seq 1 "$N"); do
        [ "$(clean "$i" | grep -a '^\[region\] supernode=' | tail -1)" = "[region] supernode=node${c0:-none}" ] && ok=$((ok + 1))
    done
    if [ -n "$c0" ] && [ "$ok" = "$N" ]; then res F7 PASS "supernode = coordinator node$c0 on $ok of $N"
    else res F7 FAIL "supernode node${c0:-?} on $ok of $N, want $N ($sns)"; fi
fi
# F8 (12-10, WIDE-RTT, test first, only N3RF_WIDE=1): no v1 probe into the void.
# Every node is wide, so SWIM's slots (narrow peers) stay empty and the "any
# non-self node" fallback of pick_probe_target PINGed id 0, which is nobody,
# every round: 400 ms direct + the indirect wait for nothing (b8edb19d: 7..17
# direct_tmo per node in 90 s). Every node's last "[swim] probes direct_tmo"
# must be 0. -DWRR_NC_PHANTOM_PROBE (the old fallback) => F8 RED.
if [ "${N3RF_WIDE:-0}" = 1 ]; then
    tmo="$(for i in $(seq 1 "$N"); do clean "$i" | grep -a '^\[swim\] probes direct_tmo ' | tail -1 | awk '{print $4}'; done | tr '\n' ' ')"
    if [ "$(echo $tmo | wc -w)" = "$N" ] && [ -z "$(echo $tmo | tr ' ' '\n' | grep -v '^0$')" ]; then
        res F8 PASS "direct_tmo 0 on all $N: $tmo"
    else res F8 FAIL "direct_tmo per node: ${tmo:-none}, want 0 on all $N"; fi
fi
for i in $(seq 1 "$N"); do eval "exec $((i + 10))>&-"; done
if [ -n "${N3RF_LOGDIR:-}" ]; then mkdir -p "$N3RF_LOGDIR"; cp "$d"/*.log "$N3RF_LOGDIR"/; fi
if [ -z "$REDS" ]; then echo "[n3-rowfull] ALL PASS"; exit 0; fi
echo "[n3-rowfull] RED:$REDS"; exit 1
