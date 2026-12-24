#!/bin/bash
# ---------------------------------------------------------------------------
# run_kloader_boot.sh — [kloader-boot] stage-1 loader -> kernel (bare x86)
#
#   1. kloader.bin boots PKNL.BIN (objcopy of the kernel, no .bss) from a FAT32
#      disk; after a warm reset nothing of the last run is left in .bss
#   2. kloader.bin without a disk is given the kernel by a running node
#      (`kload autopush on`) over the network and boots it
# exit 0 = all green, 1 = a check failed, 2 = no build
# ---------------------------------------------------------------------------
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
BOOT="$(cd "$HERE/../../boot/x86" && pwd)"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
make -C "$BOOT" -j2 all > "$WORK/build.log" 2>&1 ||
    { tail -20 "$WORK/build.log"; echo "[kloader-boot] build FAILED"; exit 2; }
"${CROSS-i686-linux-gnu-}objcopy" -O binary "$BOOT/bootloader.bin" "$WORK/pknl.raw" || exit 2
timeout -k 5 420 python3 "$HERE/kloader_boot.py" "$BOOT" "$WORK/pknl.raw" "$WORK" "${KLB_PORT:-30701}"
