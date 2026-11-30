#!/bin/bash
# tests/host/run_cradle_clrmid.sh — CLR-MID (found 2026-11-30 reading the
# st-replay callers): `ark rec learn <no> no` clears cradle's lesson ring
# (teach_withdraw -> cradle_lesson_clear) even while a sliced DMN batch has it
# frozen, so the rest of that batch reads the fixture at the lesson's offsets
# (the batch is no longer the bytes it froze). The batch must end at its next
# call boundary instead, through the same seam the fixture pre-empt uses,
# without being counted as a pre-empt (preempts= is a D5-j reading).
#
# One hosted node: `student clrtest` prints [clr-mid] PASS when, with the ring
# frozen for a batch, a clear asks the batch to end (cradle_lesson_preempt_take
# says 1) and the pre-empt count is unchanged; with nothing frozen a clear asks
# nothing. Written before the fix: on master `student clrtest` is not a command.
# Since 2026-12-01 (audit-253's limit): a clear in a batch that ends without
# taking the request (unfreeze, then a new batch) must not end the next batch.
# Negative controls: -DCLR_NC_KEEP_BATCH (the clear does not ask) -> red;
# -DCLR_NC_NOFREEZERESET (freeze keeps a stale mark) -> red.
# Output: "[clrmid] PASS|FAIL <why>"; exit 0 on PASS.
# Env: CLRMID_KERNEL (binary to test).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${CLRMID_KERNEL:-$BOOT/p-kernel}"
if [ -z "${CLRMID_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[clrmid] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[clrmid] FATAL: no kernel at $KERNEL"; exit 1; }
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET
WORK="$(mktemp -d /tmp/clrmid.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
{ sleep 2; printf '%s\n' 'student clrtest' 'exit'; } \
    | timeout 240 env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$WORK/d" "$KERNEL" > "$WORK/k.log" 2>&1
grep -a '^\[clr-mid\]' "$WORK/k.log" | head -8
if grep -aqF '[clr-mid] PASS' "$WORK/k.log" && ! grep -aqF '[clr-mid] FAIL' "$WORK/k.log"; then
    echo "[clrmid] PASS"; exit 0
fi
echo "[clrmid] FAIL $(grep -a '^\[clr-mid\]' "$WORK/k.log" | head -3 | tr '\n' ' ')"; exit 1
