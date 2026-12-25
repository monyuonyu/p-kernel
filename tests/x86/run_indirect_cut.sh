#!/bin/bash
# tests/x86/run_indirect_cut.sh — [bare-indirect]: the helper of an indirect probe
# passes the ACK on, on bare metal too (inbox #62-1). The hosted twin is
# tests/host/run_swim_indirect.sh; the checks C0-C3 are in indirect_cut.py.
#   plain                 C0-C3 PASS
#   SWIM_NC_NO_ACK_RELAY  the helper keeps the ACK to itself: C1 C2 FAIL, C0 PASS
#                         (C3 is not judged: node 1 is DEAD before it is killed)
#   SWIM_NC_DRPC_AGE      drpc_task ages every node, as before: C2 FAIL, C0 C3 PASS
#                         (C1 may go either way: DEAD needs 6 s without a probe)
# and with five kernels, node 0 reached by node 4 alone (D0-D2, indirect_cut.py far):
#   far                       D0-D2 PASS
#   far:SWIM_NC_SAME_HELPERS  the same two helpers are asked every time: D1 FAIL, D0 PASS
# BIC_MODES picks the builds, BIC_PORT the ports (PORT..PORT+4, PORT+20..PORT+24).
# Output: "[bare-indirect] <build> <check> PASS|FAIL", then ALL PASS or RED. ~8 min.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
PORT="${BIC_PORT:-24300}"
WORK="$(mktemp -d /tmp/bic.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
red=0
for m in ${BIC_MODES:-plain far SWIM_NC_NO_ACK_RELAY SWIM_NC_DRPC_AGE far:SWIM_NC_SAME_HELPERS}; do
    f=""; arm=""
    case "$m" in plain) ;; far) arm=far ;; far:*) arm=far; f="-D${m#far:}" ;; *) f="-D$m" ;; esac
    make -C "$ROOT/boot/x86" clean >/dev/null 2>&1
    if ! make -C "$ROOT/boot/x86" bootloader.bin EXTRA_CFLAGS="$f" > "$WORK/$m.build" 2>&1; then
        tail -20 "$WORK/$m.build"; echo "[bare-indirect] $m build FAIL"; red=1; continue
    fi
    timeout 300 python3 "$HERE/indirect_cut.py" "$ROOT/boot/x86/bootloader.bin" "$WORK/$m" "$PORT" $arm > "$WORK/$m.out" 2>&1
    sed "s/^/[bare-indirect] $m /" "$WORK/$m.out"
    case "$m" in
        plain)            want="C0:PASS C1:PASS C2:PASS C3:PASS" ;;
        SWIM_NC_DRPC_AGE) want="C0:PASS C2:FAIL C3:PASS" ;;
        far)              want="D0:PASS D1:PASS D2:PASS" ;;
        far:*)            want="D0:PASS D1:FAIL" ;;
        *)                want="C0:PASS C1:FAIL C2:FAIL" ;;
    esac
    for w in $want; do
        grep -q "^${w%:*} ${w#*:}" "$WORK/$m.out" || { echo "[bare-indirect] $m: ${w%:*} is not ${w#*:}"; red=1; }
    done
done
make -C "$ROOT/boot/x86" clean >/dev/null 2>&1
if [ "$red" = 0 ]; then echo "[bare-indirect] ALL PASS"; exit 0; fi
echo "[bare-indirect] RED"; exit 1
