#!/bin/bash
# ---------------------------------------------------------------------------
# run_ring3_sys.sh — [ring3-sys] system calls of ring-3 programs (bare x86)
#
# Boots the default kernel under QEMU with ring3_probe.c and the shipped RTOS
# samples on a FAT32 disk (written by x86vm.py) and checks from ring 3 that
#   - tasks and cyclic/alarm handlers a program creates run in ring 3, can use
#     buffers on their stack, end (tk_ext_tsk, return, terminate) and leave
#     nothing behind; a fault in one ends the program, not the kernel
#   - kernel addresses are refused, and what ring 3 writes into its message
#     headers, message buffers and pools never becomes a kernel pointer
#   - pipes, lseek, dup, mmap2, AI jobs do not leak and return what they say
#   - DS/ES survive system calls and interrupts
#   - a program reaches only the tasks, semaphores, flags, mutexes, topics and
#     files it made itself, and those are deleted when it ends
#   - it can write to all of its memory without hitting the kernel's
#   - several programs at once (ring3_spaces.py): each has its own memory; the
#     others go on working while one runs, ends, faults or is killed; a program
#     too many is refused; -m 256, 128 and 64
#   - a UDP socket (second boot, port R3_PORT) queues what arrives unread
# exit 0 = all green, 1 = a check failed, 2 = no build / no boot
# ---------------------------------------------------------------------------
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
USER="$ROOT/userland/x86"
CC="${CROSS-i686-linux-gnu-}gcc"
WORK="$(mktemp -d)"
trap '[ -n "${R3_KEEP:-}" ] && cat "$WORK"/serial*.log > "$R3_KEEP" 2>/dev/null; rm -rf "$WORK"' EXIT

SAMPLES="02_rtos/01_rtos_task/rtos_task 02_rtos/02_rtos_sync/rtos_sync
 02_rtos/03_mutex/mutex 02_rtos/04_task_ext/task_ext 03_ipc/01_mailbox/mailbox
 03_ipc/02_msgbuf/msgbuf 03_ipc/03_rendezvous/rendezvous 04_memory/01_mempool/mempool
 05_time/02_cyc_alm/cyc_alm 06_system/01_ref/ref 06_system/02_misc/misc
 01_posix/01_hello/hello 01_posix/05_posix2/posix2 01_posix/06_kdds/kdds_demo
 11_ai/02_cluster_stat/cluster_stat 09_ai/01_infer_d/infer_d"

KERNEL="${KERNEL:-}"
if [ -z "$KERNEL" ]; then
    echo "[build] boot/x86 ..."
    make -C "$ROOT/boot/x86" -j2 bootloader.bin > "$WORK/build.log" 2>&1 ||
        { tail -20 "$WORK/build.log"; echo "[ring3-sys] kernel build FAILED"; exit 2; }
    KERNEL="$ROOT/boot/x86/bootloader.bin"
fi
UF="-m32 -ffreestanding -fno-stack-protector -fno-pic -fcf-protection=none -nostdlib -O1 -std=gnu11 -Wall"
elf() {   # <source> <output>
    ( cd "$USER" && $CC $UF -I. -static -Wl,--build-id=none,--no-warn-rwx-segments -T user.ld "$1" -o "$2" )
}
elf "$HERE/ring3_probe.c" "$WORK/probe.elf" || exit 2
LIST=""
for s in $SAMPLES; do
    elf "$ROOT/samples/$s.c" "$WORK/$(basename "$s").elf" || exit 2
    LIST="$LIST $WORK/$(basename "$s").elf"
done
# the probe once more as a Linux-style ELF (0x08048000)
sed 's/0x00400000;/0x08048000;/' "$USER/user.ld" > "$WORK/linux.ld"
( cd "$USER" && $CC $UF -I. -static -Wl,--build-id=none,--no-warn-rwx-segments \
    -T "$WORK/linux.ld" "$HERE/ring3_probe.c" -o "$WORK/linux.elf" ) || exit 2
rc=0
timeout -k 5 420 python3 "$HERE/ring3_sys.py" "$KERNEL" "$WORK" "${R3_PORT:-31400}" "$WORK/probe.elf" $LIST || rc=$?
timeout -k 5 420 python3 "$HERE/ring3_spaces.py" "$KERNEL" "$WORK" "$WORK/probe.elf" \
    "$WORK/linux.elf" "$WORK/infer_d.elf" || rc=$?
exit $rc
