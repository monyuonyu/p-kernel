#!/bin/bash
# tests/x86/run_replica_live.sh — [replica-live]: a deleted topic stays deleted, between three bare x86
# kernels in QEMU, through the real shell, net_task, SWIM and persist.c (inbox #64; the cases one by one are
# tests/host/run_replica_marks.sh). R1-R4 are in replica_live.py.
#   plain   R1-R4 PASS
#   FORGET  a number seen before and gone is taken again (RP_NC_NO_SEEN), and the disk does not keep the
#           numbers (RP_NC_DISK_NO_NUM): R3 FAIL. A short program's topic gets no number (RP_NC_BRIEF_LOST): R2
#           FAIL. The disk remembers eight deletes between two saves (RP_NC_FORGET8): R4 FAIL
# Both kernels are built, then run side by side. Output: "[replica-live] <build> <case> PASS|FAIL", then
# ALL PASS or RED. ~7 min.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
PORT="${RL_PORT:-26300}"
W="$(mktemp -d /tmp/rpl.XXXXXX)"; trap 'rm -rf "$W"' EXIT
rc=0
for m in plain FORGET; do
    f=""; [ "$m" = FORGET ] && f="-DRP_NC_NO_SEEN -DRP_NC_DISK_NO_NUM -DRP_NC_BRIEF_LOST -DRP_NC_FORGET8"
    make -C "$ROOT/boot/x86" clean >/dev/null 2>&1
    make -C "$ROOT/boot/x86" bootloader.bin EXTRA_CFLAGS="$f" > "$W/$m.build" 2>&1 ||
        { tail -20 "$W/$m.build"; echo "[replica-live] $m build FAIL"; exit 1; }
    cp "$ROOT/boot/x86/bootloader.bin" "$W/$m.bin"
done
make -C "$ROOT/boot/x86" clean >/dev/null 2>&1
timeout 600 python3 "$HERE/replica_live.py" "$W/plain.bin" "$W/p" "$PORT" > "$W/plain.out" 2>&1 &
timeout 600 python3 "$HERE/replica_live.py" "$W/FORGET.bin" "$W/f" $((PORT + 100)) > "$W/FORGET.out" 2>&1 &
wait
for m in plain FORGET; do sed "s/^/[replica-live] $m /" "$W/$m.out"; done
for w in "plain R1 PASS" "plain R2 PASS" "plain R3 PASS" "plain R4 PASS" "FORGET R2 FAIL" "FORGET R3 FAIL" "FORGET R4 FAIL"; do
    # shellcheck disable=SC2086
    set -- $w; grep -q "^$2 $3" "$W/$1.out" || { echo "[replica-live] $1: $2 is not $3"; rc=1; }
done
[ $rc = 0 ] && echo "[replica-live] ALL PASS" || echo "[replica-live] RED"
exit $rc
