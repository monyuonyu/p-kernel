#!/bin/bash
# tests/unbounded/run_n3_rowshift.sh — N3 4b, sixth slice
# (docs/architecture/30-module/research/n3-row-ring.md §13): §2 makes narrow
# ids take rows too, so no table owner may index a row table by the id. A test
# build -DN3R_ROW_SHIFT=k puts narrow id n in row (n+k) % DNODE_MAX (drpc.c);
# an owner that still writes table[id] then reads another id's row.
# This test judges the first owner, region.c, live:
#   relay + narrow nodes PKERNEL_NODE_ID 1, 2, 3 (ids 0, 1, 2); 2 and 3 set
#   PKERNEL_SUPERNODE=1 (capability travels by SWIM gossip). On every node:
#   M  the last `[region] members:` line lists exactly node0 node1 node2
#   S  the last `[region] id=` line has size=3
#   P  the last `[region] supernode=` line: on NODE_ID 2 (id 1, capable itself,
#      so it does not wait for gossip) exactly node1 (the lowest CAPABLE member,
#      not the lowest member 0); on NODE_ID 1 and 3 a capable member, node1 or
#      node2. Why not node1 everywhere: on master too (12-06, 2 of 4 runs) node 0
#      can keep supernode=node2 for the whole 90 s - it never takes node 1's
#      capability bit (a gossip race, swim.c, work-queue SUPER-CAP-RACE), so a
#      strict P on every node would be red for a reason that is not the rows.
# On the plain build (no shift) master and the branch are both green.
# With -DN3R_ROW_SHIFT=5, master's region.c (narrow members written as
# member[id], supernode_select scanning by id) is red; the sixth slice is green.
# Negative control: -DN3R_ROW_SHIFT=5 -DN3R_NC_REGION_IDX (the narrow loop of
# region_recompute writes member[id] again) -> red (M); -DN3R_ROW_SHIFT=5
# -DN3R_NC_REGION_SELIDX (supernode_select scans by id again) -> red (P2).
# Env: N3RS_KERNEL (binary; default the tree's hosted build), N3RS_PORT,
#      N3RS_WAIT (seconds for the region to fill, default 90).
# Output: "[n3-rowshift] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
KERNEL="${N3RS_KERNEL:-$ROOT/boot/linux_x86_64/p-kernel}"
[ -x "$KERNEL" ] || { echo "[n3-rowshift] FATAL: no kernel at $KERNEL"; exit 1; }
RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
[ -x "$RELAY" ] || { echo "[n3-rowshift] FATAL: no relay"; exit 1; }
PORT="${N3RS_PORT:-7761}"
WAIT="${N3RS_WAIT:-90}"
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
# a loaded box times localhost at 10..50 ms, around the 50 ms default tau (CI-F)
export PKERNEL_REGION_TAU_MS=250
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_PFS_DIR PKERNEL_PFS_BACKEND PKERNEL_SUPERNODE
d=$(mktemp -d); trap 'kill $PIDS 2>/dev/null; rm -rf "$d"' EXIT
REDS=""
res() { echo "[n3-rowshift] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }

"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & PIDS="$!"
sleep 1
node() {  # <NODE_ID> <supernode 0|1>
    mkfifo "$d/f$1"
    if [ "$2" = 1 ]; then
        env PKERNEL_NODE_ID="$1" PKERNEL_SUPERNODE=1 PKERNEL_AUTONET=1 PKERNEL_RELAY="127.0.0.1:$PORT" \
            timeout $((WAIT + 90)) "$KERNEL" < "$d/f$1" > "$d/l$1.log" 2>&1 &
    else
        env PKERNEL_NODE_ID="$1" PKERNEL_AUTONET=1 PKERNEL_RELAY="127.0.0.1:$PORT" \
            timeout $((WAIT + 90)) "$KERNEL" < "$d/f$1" > "$d/l$1.log" 2>&1 &
    fi
    PIDS="$PIDS $!"
}
node 1 0; exec 7<>"$d/f1"
node 2 1; exec 8<>"$d/f2"
node 3 1; exec 9<>"$d/f3"
for i in 1 2 3; do wait_for "$d/l$i.log" 'P1 replication ready' 60 || echo "[n3-rowshift] node $i: no 'P1 replication ready'"; done

members() {  # the ids in node $1's last members line, sorted, one line
    tr -d '\r' < "$d/l$1.log" | sed 's/^\(p-kernel> \)*//' | grep -a '^\[region\] members:' | tail -1 \
        | grep -oE 'node[0-9]+' | sort | tr '\n' ' ' | sed 's/ $//'
}
field() {  # <NODE_ID> <line head> <regex of the value>
    tr -d '\r' < "$d/l$1.log" | sed 's/^\(p-kernel> \)*//' | grep -a "^\[region\] $2" | tail -1 | grep -oE "$3" | head -1
}
pok() {  # <NODE_ID> <supernode=...>: node 2 exactly node1, the others a capable member
    if [ "$1" = 2 ]; then [ "$2" = "supernode=node1" ]; else [ "$2" = "supernode=node1" ] || [ "$2" = "supernode=node2" ]; fi
}
# ask until every node sees all three and the supernode, or WAIT runs out
t=0
while [ "$t" -lt "$WAIT" ]; do
    printf 'region\n' >&7; printf 'region\n' >&8; printf 'region\n' >&9
    sleep 3; t=$((t + 3))
    ok=1
    for i in 1 2 3; do
        [ "$(members $i)" = "node0 node1 node2" ] || ok=0
        pok "$i" "$(field $i supernode= 'supernode=[a-z0-9]+')" || ok=0
    done
    [ "$ok" = 1 ] && break
done
sleep 1
for i in 1 2 3; do
    m="$(members $i)"
    [ "$m" = "node0 node1 node2" ] && res "M$i" PASS "{$m}" || res "M$i" FAIL "members {$m}, want {node0 node1 node2}"
    s="$(field $i id= 'size=[0-9]+')"
    [ "$s" = "size=3" ] && res "S$i" PASS "$s" || res "S$i" FAIL "${s:-no size}, want size=3"
    p="$(field $i supernode= 'supernode=[a-z0-9]+')"
    pok "$i" "$p" && res "P$i" PASS "$p" || res "P$i" FAIL "${p:-no supernode line}, want supernode=node1$([ "$i" = 2 ] || echo ' or node2')"
done
echo "[n3-rowshift] asked for ${t}s"
exec 7>&- 8>&- 9>&-
if [ -n "${N3RS_LOGDIR:-}" ]; then mkdir -p "$N3RS_LOGDIR"; cp "$d"/*.log "$N3RS_LOGDIR"/; fi
if [ -z "$REDS" ]; then echo "[n3-rowshift] ALL PASS"; exit 0; fi
echo "[n3-rowshift] RED:$REDS"; exit 1
