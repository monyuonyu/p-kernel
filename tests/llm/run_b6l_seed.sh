#!/bin/bash
# ---------------------------------------------------------------------------
# run_b6l_seed.sh - the self-test of the B6S6-LIVE2 seed hook
# (research/b6s6-live2.md §2 and §6): in the -DB6L_TEST_HOOK build,
# PKERNEL_B6L_SEED replaces STUDENT_SEED for the resident baby's birth.
# Three fresh nodes at once (no relay), each scoring b1_held at its
# PKERNEL_B6L_PASSES-th DMN pass (S1 = 2 by default):
#   D   no PKERNEL_B6L_SEED          E   PKERNEL_B6L_SEED=0x0BABE (the default)
#   X   PKERNEL_B6L_SEED=0x0B6E1
#   S1  every node printed "[b6l-seed] seed=0x..." : D and E 0x0000babe, X 0x0000b6e1
#   S2  D and E: the same b1_held loss (all printed digits) = the same birth
#   S3  X differs from D = the hook reaches the init
# On a tree without the hook S1 and S3 are red (D = E = X).
# Output "[b6l-seed-test] ..." and "ALL PASS" / "RED"; exit 0 / 1 (2 = setup).
# Env: B6LS_PASSES (2), B6LS_TMO (900 s). Rebuilds boot/linux* and cleans it.
# ---------------------------------------------------------------------------
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
N="${B6LS_PASSES:-2}"; TMO="${B6LS_TMO:-900}"
WORK="$(mktemp -d /tmp/b6ls.XXXXXX)"
PIDS=""
cleanup() {
    for p in $PIDS; do kill -9 "$p" 2>/dev/null; done
    wait 2>/dev/null
    make -C "$BOOT" clean >/dev/null 2>&1
    rm -rf "$WORK"
}
trap cleanup EXIT
make -C "$BOOT" clean >/dev/null 2>&1
make -C "$BOOT" -j3 EXTRA_CFLAGS="-DB6L_TEST_HOOK -DST_DMN_INTERVAL=2" > "$WORK/build.log" 2>&1 \
    || { echo "[b6l-seed-test] build FAIL"; tail -20 "$WORK/build.log"; exit 2; }
cp "$BOOT/p-kernel" "$WORK/pk"
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_B6L_SEED

run() {  # <name> [seed]
    local d="$WORK/$1"
    mkdir -p "$d/pfs"; mkfifo "$d/in.fifo"
    local sd=""; [ -n "${2:-}" ] && sd="PKERNEL_B6L_SEED=$2"
    # shellcheck disable=SC2086
    env $sd PKERNEL_PFS_DIR="$d/pfs" PKERNEL_DEVICE_TIER=M PKERNEL_B6L_PASSES="$N" \
        PKERNEL_B6L_HELD="$HERE/b1_held.txt" "$WORK/pk" < "$d/in.fifo" > "$WORK/$1.log" 2>&1 &
    PIDS="$PIDS $!"
    exec {fd}<>"$d/in.fifo"
}
run D; run E 0x0BABE; run X 0x0B6E1
t0=$(date +%s)
while [ $(( $(date +%s) - t0 )) -lt "$TMO" ]; do
    got=$(grep -al 'b6l-held\] file=b1_held.txt' "$WORK"/D.log "$WORK"/E.log "$WORK"/X.log 2>/dev/null | wc -l)
    [ "$got" -ge 3 ] && break
    sleep 5
done
for p in $PIDS; do kill -9 "$p" 2>/dev/null; done
wait 2>/dev/null; PIDS=""
seed() { tr -d '\r' < "$WORK/$1.log" | sed -n 's/^\(p-kernel> \)*\[b6l-seed\] seed=\(0x[0-9a-f]*\).*/\2/p' | head -1; }
loss() { tr -d '\r' < "$WORK/$1.log" | sed -n 's/^\(p-kernel> \)*\[b6l-held\] file=b1_held.txt .*loss=\([0-9.]*\) .*/\2/p' | head -1; }
sD=$(seed D); sE=$(seed E); sX=$(seed X); lD=$(loss D); lE=$(loss E); lX=$(loss X)
echo "[b6l-seed-test] D seed=${sD:-none} loss=${lD:-none}  E seed=${sE:-none} loss=${lE:-none}  X seed=${sX:-none} loss=${lX:-none} ($(( $(date +%s) - t0 )) s, N $N)"
red=0
if [ -z "$lD" ] || [ -z "$lE" ] || [ -z "$lX" ]; then
    echo "[b6l-seed-test] a node did not score b1_held (setup)"; tail -5 "$WORK"/*.log; exit 2
fi
if [ "$sD" = 0x0000babe ] && [ "$sE" = 0x0000babe ] && [ "$sX" = 0x0000b6e1 ]; then echo "[b6l-seed-test] S1 PASS"; else echo "[b6l-seed-test] S1 FAIL (seed lines)"; red=1; fi
if [ "$lD" = "$lE" ]; then echo "[b6l-seed-test] S2 PASS"; else echo "[b6l-seed-test] S2 FAIL (the default seed gives another birth)"; red=1; fi
if [ "$lX" != "$lD" ]; then echo "[b6l-seed-test] S3 PASS"; else echo "[b6l-seed-test] S3 FAIL (seed 1 = the default: the hook does not reach the init)"; red=1; fi
[ "$red" = 0 ] && { echo "[b6l-seed-test] ALL PASS"; exit 0; }
echo "[b6l-seed-test] RED"; exit 1
