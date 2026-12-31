#!/bin/bash
# run_rtl8139_rx.sh [x86|aarch64] — the RTL8139 driver of the bare-metal kernels
# (arch/x86/rtl8139.c, arch/aarch64/rtl8139.c) against raw Ethernet frames from
# a UDP socket (rtl8139_rx.py): zero padding, wrap at the ring end, oversized
# frames. Before 2026-12-23 one frame above 1514 bytes stopped all reception
# for good, and the chip wrote long frames over the variables behind rx_buf.
# Seconds after the build. Exit 0 = all PASS and the falsifier (nowait) red.
set -u
ARCH="${1:-x86}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
B="$ROOT/boot/$ARCH"
IMG="$B/kernel.elf"; T=
[ "$ARCH" = x86 ] && { IMG="$B/bootloader.bin"; T=all; }
LOG="$(mktemp)"; trap 'rm -f "$LOG"' EXIT
make -C "$B" clean >/dev/null 2>&1
# shellcheck disable=SC2086
make -C "$B" $T > "$LOG" 2>&1 || { tail -20 "$LOG"; echo "[rtl-rx $ARCH] FAIL (build)"; exit 1; }
rx() { timeout 150 python3 "$ROOT/tests/x86/rtl8139_rx.py" "$ARCH" "$IMG" "$B/kernel.elf" "${PORT:-30500}"; }
rx || exit 1
# The falsifier: a frame sent right behind one longer than the ring is lost
# with it, so R6 without its wait must be the one red item.
RTL_RX_NC=nowait rx > "$LOG" 2>&1
if [ "$(grep -c FAIL "$LOG")" = 1 ] && grep -q 'FAIL R6' "$LOG"; then echo "[rtl-rx $ARCH] nowait: RED as expected"
else cat "$LOG"; echo "[rtl-rx $ARCH] FAIL nowait: not red at R6 alone"; exit 1; fi
