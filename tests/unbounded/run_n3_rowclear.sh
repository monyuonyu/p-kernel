#!/bin/bash
# tests/unbounded/run_n3_rowclear.sh — N3 4b, first slice
# (docs/architecture/30-module/research/n3-row-ring.md §2 and §7, the note of
# audit-239): an owner of a per-row table registers "clear row r"; before a row
# goes to another id every hook runs, so r3's three "printed once per sender"
# tables (mhi_bad, mq_ver_drop_seen, mt_ver_drop_seen) start from zero for the
# next owner. Nothing hands a row over yet; this fixes the hook first.
# One hosted node, no relay:
#   rows    `nodes rows` prints [node-row] PASS (the map's rules, and now the
#           hooks: one hook for the same function twice, the hook gets the
#           row, a row outside the rows calls nothing)
#   rowclr  `nodes rowclr` prints [row-clear] PASS (r3's hook is registered at
#           boot and clears the row in all three tables)
#   protect `nodes rowclr` also prints [row-clear-protect] PASS (second slice,
#           11-29: protect registers too; a unit whose holders had the row
#           loses that holder and one from its count, another row is kept)
#   pfs     `nodes rowclr` also prints [row-clear-pfs] PASS (third slice:
#           pfs_repl registers; its three dedup marks last_ann_seq /
#           last_want_seq / last_sync_seq of the row start from zero)
#   region  `nodes rowclr` also prints [row-clear-region] PASS (fourth slice:
#           region registers at boot; member / super_capable / teacher_capable
#           of the row start from zero, so the next owner does not inherit
#           "supernode-capable" or "teacher-capable" from the old id)
#   give    `nodes rowgive` prints [row-give] PASS (fifth slice, §3 of the
#           design: when the wide rows are full, a new id takes the OLDEST row
#           idle for PK_ROW_IDLE_MS (the test moves the rows' clock), every
#           hook runs on it first, and the old id loses it; all rows fresh =
#           refused and counted, no hook; a row whose id holds a SWIM slot is
#           never handed; a row touched after the clock moved is kept)
#           Red before the fifth slice (`nodes rowgive` is not a command).
#   -DN3R_NC_NO_IDLE   (a full table hands the oldest row however fresh)
#                      -> give red only
# On master `nodes rowclr` is not a command and `nodes rows` has no hook lines:
# rowclr is red there (rows is green: its old rules). protect is red on the
# first slice (no [row-clear-protect] line).
# Negative controls (make EXTRA_CFLAGS=...):
#   -DN3R_NC_NO_CLEAR  (drpc.c calls no hook) -> rows and rowclr red
#   -DN3R_NC_R3_KEEP   (r3 leaves mt_ver_drop_seen) -> rowclr red, rows green
#   -DN3R_NC_R3_KEEP2  (r3 leaves the seven tables audit-251 found: mq_ask_state,
#                      mt_last_seq, mw_ann_epoch/man/have, mw_peer_epoch/folded)
#                      -> rowclr red only
# The give check fills the rows at distinct times, the oldest free one (row 9)
# neither the first free (3) nor the newest (31): a pick of the first or the
# newest idle row is red (audit-251). Limit: swim_holds_slot itself is not
# driven (row_pin stands in), so dropping it from row_held stays green.
#   -DN3R_NC_PROTECT_KEEP (protect clears the holder but keeps the count)
#                      -> protect red, rows and rowclr green
#   -DN3R_NC_PFS_KEEP  (pfs_repl leaves last_sync_seq) -> pfs red only
#   -DN3R_NC_REGION_KEEP (region leaves teacher_capable) -> region red only
# Output: "[n3-rowclear] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
# Env: N3RC_KERNEL (binary; default the tree's hosted build).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${N3RC_KERNEL:-$BOOT/p-kernel}"
if [ -z "${N3RC_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[n3-rowclear] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[n3-rowclear] FATAL: no kernel at $KERNEL"; exit 1; }
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET
WORK="$(mktemp -d /tmp/n3rc.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
REDS=""
res() { echo "[n3-rowclear] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }

{ sleep 4; printf '%s\n' 'nodes rows' 'nodes rowclr' 'nodes rowgive' 'exit'; } \
    | timeout 90 env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$WORK/s" PKERNEL_GALAXY=0 "$KERNEL" > "$WORK/k.log" 2>&1
grep -aE '\[(node-row|row-clear|row-clear-protect|row-clear-pfs|row-clear-region)\]' "$WORK/k.log" | head -20

if grep -aqF '[node-row] PASS' "$WORK/k.log" && ! grep -aqF '[node-row] FAIL' "$WORK/k.log"; then res rows PASS
else res rows FAIL "$(grep -a '\[node-row\]' "$WORK/k.log" | tr '\r\n' '  ' | head -c 300)"; fi
if grep -aqF '[row-clear] PASS' "$WORK/k.log" && ! grep -aqF '[row-clear] FAIL' "$WORK/k.log"; then res rowclr PASS
else res rowclr FAIL "$(grep -a '\[row-clear\]' "$WORK/k.log" | tr '\r\n' '  ' | head -c 300)"; fi
if grep -aqF '[row-clear-protect] PASS' "$WORK/k.log" && ! grep -aqF '[row-clear-protect] FAIL' "$WORK/k.log"; then res protect PASS
else res protect FAIL "$(grep -a '\[row-clear-protect\]' "$WORK/k.log" | tr '\r\n' '  ' | head -c 300)"; fi
if grep -aqF '[row-clear-pfs] PASS' "$WORK/k.log" && ! grep -aqF '[row-clear-pfs] FAIL' "$WORK/k.log"; then res pfs PASS
else res pfs FAIL "$(grep -a '\[row-clear-pfs\]' "$WORK/k.log" | tr '\r\n' '  ' | head -c 300)"; fi
if grep -aqF '[row-clear-region] PASS' "$WORK/k.log" && ! grep -aqF '[row-clear-region] FAIL' "$WORK/k.log"; then res region PASS
else res region FAIL "$(grep -a '\[row-clear-region\]' "$WORK/k.log" | tr '\r\n' '  ' | head -c 300)"; fi
if grep -aqF '[row-give] PASS' "$WORK/k.log" && ! grep -aqF '[row-give] FAIL' "$WORK/k.log"; then res give PASS
else res give FAIL "$(grep -a '\[row-give\]' "$WORK/k.log" | tr '\r\n' '  ' | head -c 300)"; fi

if [ -z "$REDS" ]; then echo "[n3-rowclear] ALL PASS"; exit 0; fi
echo "[n3-rowclear] RED:$REDS"; exit 1
