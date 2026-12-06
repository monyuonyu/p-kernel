#!/bin/bash
# tests/unbounded/run_n3_rowpush.sh — N3 4b, seventh slice
# (docs/architecture/30-module/research/n3-row-ring.md §14): protect's narrow
# push loop must ask "is this peer a holder?" by the peer's row, not by its id.
# One hosted node, `nodes rowpush` (protect_row_push_self_test):
#   a test unit held by narrow id Y; the loop must skip Y, must not skip Z
#   (holds nothing), and must not skip Z when another id's row is numbered Z.
#   Then the loop itself (protect_push_narrow, every peer ok, pushes counted
#   per id): none to the holder or me, one to Z and to each other peer.
# Shipped build: row == id, green before and after the slice. With
# -DN3R_ROW_SHIFT=5 the id-indexed form (master) is red; the slice is green.
# Negative: -DN3R_ROW_SHIFT=5 -DN3R_NC_PROTECT_PUSHIDX (the id form again) red.
# Env: N3RP_KERNEL (binary; default the tree's hosted build).
# Output: "[n3-rowpush] protect PASS|FAIL", then ALL PASS (exit 0) or RED (exit 1).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
KERNEL="${N3RP_KERNEL:-$ROOT/boot/linux_x86_64/p-kernel}"
[ -x "$KERNEL" ] || { echo "[n3-rowpush] FATAL: no kernel at $KERNEL"; exit 1; }
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_PFS_BACKEND PKERNEL_SUPERNODE
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT
{ sleep 4; printf 'nodes rowpush\n'; sleep 2; printf 'exit\n'; } \
    | timeout 40 env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$d/pfs" PKERNEL_GALAXY=0 "$KERNEL" > "$d/log" 2>&1
out="$(tr -d '\r' < "$d/log" | grep -a '\[row-push-protect\]')"
echo "$out" | sed 's/^\(p-kernel> \)*/  /'
if echo "$out" | grep -q '\[row-push-protect\] PASS'; then
    echo "[n3-rowpush] protect PASS"; echo "[n3-rowpush] ALL PASS"; exit 0
fi
echo "[n3-rowpush] protect FAIL"; echo "[n3-rowpush] RED: protect"; exit 1
