#!/bin/bash
# run_rpi3_boot.sh — the Raspberry Pi 3 image (`make -C boot/aarch64 rpi3`) on
# QEMU's raspi3b machine: it must reach the shell and echo a typed line. The
# shell waits for input with tk_dly_tsk, so the echo also needs the timer tick.
# From the μT-Kernel 3.0 swap to 2026-12-23 the image only linked: the port had
# the RAM end and the GIC of QEMU virt, and it stopped with a data abort before
# usermain. QEMU is not the board: clocks, GPIO and firmware are not covered.
set -u
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
B="$ROOT/boot/aarch64"
W="$(mktemp -d)"
trap 'rm -rf "$W"; make -C "$B" clean >/dev/null 2>&1; rm -f "$B/kernel.rpi3.elf" "$B/kernel8.img"' EXIT
make -C "$B" rpi3 > "$W/build.log" 2>&1 || { tail -20 "$W/build.log"; echo "[rpi3-boot] FAIL (build)"; exit 1; }
( sleep "${RPI3_WAIT:-8}"; printf 'tick-ok\r'; sleep 2; printf 'net\r'; sleep 2; printf 'after-net\r'; sleep 2 ) |
    timeout -k 3 "$(( ${RPI3_WAIT:-8} + 8 ))" qemu-system-aarch64 -M raspi3b -kernel "$B/kernel8.img" \
        -serial stdio -display none -no-reboot > "$W/uart.log" 2>&1
tr -d '\r' < "$W/uart.log" | grep -a 'RPi 3\|^\[echo\]\|SYNC\|\[net\]'
rc=0
for want in 'aarch64 / RPi 3 BCM2837' '[echo] tick-ok' '[echo] after-net'; do
    if tr -d '\r' < "$W/uart.log" | grep -aqF "$want"; then echo "[rpi3-boot] PASS $want"
    else echo "[rpi3-boot] FAIL no '$want'"; rc=1; fi
done
exit $rc
