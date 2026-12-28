#!/bin/bash
# tests/x86/run_dproc_back.sh — [dproc-back]: a node called DEAD by mistake takes its process
# back, so the same program does not go on running on two nodes (SWIM-CUT-SIDE). The checks
# B0-B5 are in dproc_back.py; the rules item by item are in [store-unit] DPROC.
#   plain             B0-B5 PASS
#   DPROC_NC_NO_BACK  as before 2026-12-27: B1 FAIL, B0 PASS (both copies stay)
#   DPROC_NC_NO_STEP  the row's number does not step ahead: B5 FAIL in one of 3 tries (two rows of one number never join)
# Needs mkdosfs and mcopy. The disk has no /etc/init.rc: it would start the daemon on every node.
# DPB_MODES picks the builds, DPB_PORT the ports (PORT..PORT+3, PORT+20..PORT+23).
# Output: "[dproc-back] <build> <check> PASS|FAIL", then ALL PASS or RED. ~7 min.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
PORT="${DPB_PORT:-24400}"
WORK="$(mktemp -d /tmp/dpb.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
B="$ROOT/boot/x86"
red=0
for m in ${DPB_MODES:-plain DPROC_NC_NO_BACK DPROC_NC_NO_STEP}; do
    f=""; [ "$m" = plain ] || f="-D$m"
    make -C "$B" clean >/dev/null 2>&1; rm -f "$B/disk.img"
    if ! make -C "$B" bootloader.bin disk EXTRA_CFLAGS="$f" > "$WORK/$m.build" 2>&1 \
       || ! mdel -i "$B/disk.img" ::etc/init.rc; then
        tail -20 "$WORK/$m.build"; echo "[dproc-back] $m build FAIL"; red=1; continue
    fi
    case "$m" in
        plain)            want="B0:PASS B1:PASS B2:PASS B3:PASS B4:PASS B5:PASS"; part="" ;;
        DPROC_NC_NO_STEP) want="B5:FAIL"; part="early early early" ;;   # a round in the last moment before the cut hides it
        *)                want="B0:PASS B1:FAIL"; part="back" ;;
    esac
    # shellcheck disable=SC2086
    timeout 600 python3 "$HERE/dproc_back.py" "$B/bootloader.bin" "$B/disk.img" "$WORK/$m" "$PORT" $part > "$WORK/$m.out" 2>&1
    sed "s/^/[dproc-back] $m /" "$WORK/$m.out"
    for w in $want; do
        grep -q "^${w%:*} ${w#*:}" "$WORK/$m.out" || { echo "[dproc-back] $m: ${w%:*} is not ${w#*:}"; red=1; }
    done
done
make -C "$B" clean >/dev/null 2>&1; rm -f "$B/disk.img"
if [ "$red" = 0 ]; then echo "[dproc-back] ALL PASS"; exit 0; fi
echo "[dproc-back] RED"; exit 1
