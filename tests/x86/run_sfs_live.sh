#!/bin/bash
# tests/x86/run_sfs_live.sh — [sfs-live]: which copy of a /shared file survives, between two
# bare x86 kernels in QEMU, through the real shell, net_task, SWIM, IDE and fat32 (inbox #64;
# the cases one by one are tests/host/run_sfs_ver.sh). L0-L6 are in sfs_live.py.
#   plain             L0-L6 PASS
#   SFS_NC_PEER_WINS  what arrives wins: L1 FAIL
#   FORGET            a version that is gone is taken again (SFS_NC_NO_GONE), and the peer's
#                     deletes are not taken over at the end of a sync (SFS_NC_NO_DROP): L4 FAIL
#   BIG               a big file is written in net_task, and the sender does not wait: L6 FAIL
# The four kernels are built one after the other, then run two at a time (L3 and L6 are about time; L5,
# three nodes, is alone), each on its own ports (SL_PORT, +100, ...). Output: "[sfs-live] <build>
# <case> PASS|FAIL", then ALL PASS or RED. ~18 min.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
PORT="${SL_PORT:-24700}"
WORK="$(mktemp -d /tmp/sfl.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
red=0
M="plain SFS_NC_PEER_WINS FORGET BIG"
for m in $M; do
    case "$m" in plain) f="" ;; FORGET) f="-DSFS_NC_NO_GONE -DSFS_NC_NO_DROP" ;;
        BIG) f="-DSFS_NC_BIG_IN_RX -DSFS_NC_NO_WINDOW" ;; *) f="-D$m" ;; esac
    make -C "$ROOT/boot/x86" clean >/dev/null 2>&1
    if ! make -C "$ROOT/boot/x86" bootloader.bin EXTRA_CFLAGS="$f" > "$WORK/$m.build" 2>&1; then
        tail -20 "$WORK/$m.build"; echo "[sfs-live] $m build FAIL"; red=1; continue
    fi
    cp "$ROOT/boot/x86/bootloader.bin" "$WORK/$m.bin"
done
make -C "$ROOT/boot/x86" clean >/dev/null 2>&1
one() {  # <build> <port> <cases>
    timeout 900 python3 "$HERE/sfs_live.py" "$WORK/$1.bin" "$WORK/$1-$2" "$2" "$3" >> "$WORK/$1-$2.out" 2>&1
}
one plain            $PORT         "L1 L2 L3" &
one SFS_NC_PEER_WINS $((PORT+100)) "L1" &
wait
one plain            $((PORT+200)) "L4" &
one FORGET           $((PORT+300)) "L4" &
wait
one plain            $((PORT+400)) "L5"
one plain            $((PORT+500)) "L6" &
one BIG              $((PORT+600)) "L6" &
wait
for m in $M; do
    cat "$WORK/$m"-*.out > "$WORK/$m.out" 2>/dev/null
    sed "s/^/[sfs-live] $m /" "$WORK/$m.out"
    case "$m" in
        plain)            want="L0:PASS L1:PASS L2:PASS L3:PASS L4:PASS L5:PASS L6:PASS" ;;
        SFS_NC_PEER_WINS) want="L0:PASS L1:FAIL" ;;
        BIG)              want="L0:PASS L6:FAIL" ;;
        *)                want="L0:PASS L4:FAIL" ;;
    esac
    for w in $want; do
        grep -q "^${w%:*} ${w#*:}" "$WORK/$m.out" || { echo "[sfs-live] $m: ${w%:*} is not ${w#*:}"; red=1; }
    done
done
if [ "$red" = 0 ]; then echo "[sfs-live] ALL PASS"; exit 0; fi
echo "[sfs-live] RED"; exit 1
