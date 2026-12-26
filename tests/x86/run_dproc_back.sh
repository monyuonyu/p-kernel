#!/bin/bash
# tests/x86/run_dproc_back.sh — [dproc-back]: a node called DEAD by mistake takes its process
# back, so the same program does not go on running on two nodes (SWIM-CUT-SIDE). The checks
# B0-B2 are in dproc_back.py; the rules item by item are in [store-unit] DPROC.
#   plain             B0-B2 PASS
#   DPROC_NC_NO_BACK  as before 2026-12-27: B1 FAIL, B0 PASS (both copies stay)
# Needs mkdosfs and mcopy. The disk has no /etc/init.rc: it would start the daemon on every node.
# DPB_MODES picks the builds, DPB_PORT the ports (PORT..PORT+2, PORT+20..PORT+22).
# Output: "[dproc-back] <build> <check> PASS|FAIL", then ALL PASS or RED. ~4 min.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
PORT="${DPB_PORT:-24400}"
WORK="$(mktemp -d /tmp/dpb.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
B="$ROOT/boot/x86"
red=0
for m in ${DPB_MODES:-plain DPROC_NC_NO_BACK}; do
    f=""; [ "$m" = plain ] || f="-D$m"
    make -C "$B" clean >/dev/null 2>&1; rm -f "$B/disk.img"
    if ! make -C "$B" bootloader.bin disk EXTRA_CFLAGS="$f" > "$WORK/$m.build" 2>&1 \
       || ! mdel -i "$B/disk.img" ::etc/init.rc; then
        tail -20 "$WORK/$m.build"; echo "[dproc-back] $m build FAIL"; red=1; continue
    fi
    timeout 420 python3 "$HERE/dproc_back.py" "$B/bootloader.bin" "$B/disk.img" "$WORK/$m" "$PORT" > "$WORK/$m.out" 2>&1
    sed "s/^/[dproc-back] $m /" "$WORK/$m.out"
    case "$m" in plain) want="B0:PASS B1:PASS B2:PASS" ;; *) want="B0:PASS B1:FAIL" ;; esac
    for w in $want; do
        grep -q "^${w%:*} ${w#*:}" "$WORK/$m.out" || { echo "[dproc-back] $m: ${w%:*} is not ${w#*:}"; red=1; }
    done
done
make -C "$B" clean >/dev/null 2>&1; rm -f "$B/disk.img"
if [ "$red" = 0 ]; then echo "[dproc-back] ALL PASS"; exit 0; fi
echo "[dproc-back] RED"; exit 1
