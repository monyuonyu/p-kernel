#!/bin/bash
# tests/x86/run_indirect_cut.sh — [bare-indirect]: the helper of an indirect probe
# passes the ACK on, on bare metal too (inbox #62-1). The hosted twin is
# tests/host/run_swim_indirect.sh; the checks C0-C3 are in indirect_cut.py.
#   plain                 C0-C3 PASS
#   SWIM_NC_NO_ACK_RELAY  the helper keeps the ACK to itself: C1 C2 FAIL, C0 PASS
#                         (C3 is not judged: node 1 is DEAD before it is killed)
# NOT claimed: that a peer reached only through helpers stays ALIVE all the time.
# drpc_task marks a node SUSPECT after 3 s without its heartbeat, whatever SWIM
# says, so the two take turns (DRPC-AGE-INDIRECT); the count is printed.
# BIC_MODES picks the builds, BIC_PORT the ports (PORT..PORT+3, PORT+20..PORT+23).
# Output: "[bare-indirect] <build> <check> PASS|FAIL", then ALL PASS or RED. ~3 min.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
PORT="${BIC_PORT:-24300}"
WORK="$(mktemp -d /tmp/bic.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
red=0
for m in ${BIC_MODES:-plain SWIM_NC_NO_ACK_RELAY}; do
    f=""; [ "$m" = plain ] || f="-D$m"
    make -C "$ROOT/boot/x86" clean >/dev/null 2>&1
    if ! make -C "$ROOT/boot/x86" bootloader.bin EXTRA_CFLAGS="$f" > "$WORK/$m.build" 2>&1; then
        tail -20 "$WORK/$m.build"; echo "[bare-indirect] $m build FAIL"; red=1; continue
    fi
    timeout 300 python3 "$HERE/indirect_cut.py" "$ROOT/boot/x86/bootloader.bin" "$WORK/$m" "$PORT" > "$WORK/$m.out" 2>&1
    sed "s/^/[bare-indirect] $m /" "$WORK/$m.out"
    if [ "$m" = plain ]; then want="C0:PASS C1:PASS C2:PASS C3:PASS"; else want="C0:PASS C1:FAIL C2:FAIL"; fi
    for w in $want; do
        grep -q "^${w%:*} ${w#*:}" "$WORK/$m.out" || { echo "[bare-indirect] $m: ${w%:*} is not ${w#*:}"; red=1; }
    done
done
make -C "$ROOT/boot/x86" clean >/dev/null 2>&1
if [ "$red" = 0 ]; then echo "[bare-indirect] ALL PASS"; exit 0; fi
echo "[bare-indirect] RED"; exit 1
