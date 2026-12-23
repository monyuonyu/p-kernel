#!/bin/bash
# N5-SWIM-WIDE (c) live gates C1..C4 (research/n5-swim-c.md §3), for the round AFTER the audit PASS.
# NOT RUN YET (written 12-20 12:55 run). Usage inside pkernel_audit_ss:
#   measure.sh <tar of the merged master tree> <tar of the base tree de7d433c> <out dir>
# Arms (one 128-node run at a time: the box holds 128, n5-entry.md §17):
#   C2  : 64 (c) and 64 base at the same time (2 x 64 = 128 processes), 1 rep
#   main: 128 (c) x 2 with N5_KDDS=1  -> C1 (wsum.py narrow SWIM rxf median <= 120), C3
#   nc  : 128 x 1 each: V1_EVERY, WIDE_EVERY, NARROW_K (C1 red expected; NARROW_K green -> grave)
# 12-20 16:55 run: C4 went to the grave before measuring (n5-swim-c.md §4, docs/n5-c4-grave):
# N5_LATE=1 and the WIDE_RARE arm are taken out.
# Memory guard as pk-scratch/n5c1220/n5c.sh (MemAvailable < 1200 MB twice -> kill the arm, MEM GUARD).
# Judge afterwards: python3 pk-scratch/n5c1220/wsum.py <rec> <logs> for C1/C3,
# n5_curve_check.py for V1..V4 (V1/V2 wait for the KDDS fix as well, #52 の 2).
set -u
IMPL_TAR="$1"; BASE_TAR="$2"; B="$3"
S="$B/m.txt"
mk() {  # <tree> <name> <extra cflags>
    make -C "$1/boot/linux_x86_64" clean > /dev/null 2>&1
    make -C "$1/boot/linux_x86_64" -j2 EXTRA_CFLAGS="-DSWARM_STOP_TEST_SIGN -DN5_KDDS_TEST $3" > "$B/build-$2.log" 2>&1 \
        || { echo "BUILD-FAIL $2" >> "$S"; return 1; }
    cp "$1/boot/linux_x86_64/p-kernel" "$B/k-$2"; echo "BUILT $2 [$3] $(sha256sum "$B/k-$2" | cut -c1-16)" >> "$S"
}
P=7970
arm() {  # <name> <kernel> <N> <rep> <extra env...>: one run in the background, its pid in APID (never in $(...): the 12-20 04:30 trap)
    local name="$1" k="$2" n="$3" rep="$4"; shift 4
    P=$((P + 3))
    ( cd "$B/t" && exec setsid env N5_N=$n N5_REP=$rep N5_ZONE=32 N5_WINDOW=60 N5_PORT=$P N5_OUT="$B/rec-$name" \
        N5_LOGDIR="$B/logs-$name-$n-$rep" N5_KERNEL="$B/k-$k" N5_KDDS=1 "$@" bash tests/host/run_n5_curve.sh \
        > "$B/run-$name-$n-$rep.txt" 2>&1 ) < /dev/null > /dev/null 2>&1 &
    APID=$!
}
guard() {  # <label> <pid...>: wait with the memory guard
    local label="$1"; shift; local low=0 minav=999999 av
    while :; do
        local alive=0; for p in "$@"; do kill -0 "$p" 2>/dev/null && [ "$(awk '{print $3}' /proc/$p/stat 2>/dev/null)" != Z ] && alive=1; done
        [ "$alive" = 0 ] && break
        av=$(awk '/MemAvailable/{print int($2/1024)}' /proc/meminfo); [ "$av" -lt "$minav" ] && minav=$av
        if [ "$av" -lt 1200 ]; then low=$((low+1)); else low=0; fi
        if [ "$low" -ge 2 ]; then echo "MEM GUARD $label avail_MB=$av $(date -Is)" >> "$S"
            for p in "$@"; do kill -TERM -- -"$p" 2>/dev/null; done; sleep 5
            for p in "$@"; do kill -KILL -- -"$p" 2>/dev/null; done; break; fi
        sleep 5
    done
    wait "$@"; echo "END $label $(date -Is) min_avail_MB=$minav load $(cat /proc/loadavg)" >> "$S"
}
# DIAG2 (fixed 12-23 21:37: DIAG on 2 CPUs read 0 against 0, not crowded enough; the same on 1 CPU, once. A reading, not a gate): two arms at the same time, 32 narrow + 32 wide each,
#   c (a wide self beacons every 2nd round) against nc-WIDE_EVERY (every round).
# Once both arms' regions agree, all 128 kernels are held on the same CPU (the relays are not), so the
# overload is ours only and equal for both. Count '-> SUSPECT' after that moment, per arm.
# Expected before running: c has at least 5 times the lines of WIDE_EVERY; narrow targets 0 in both.
late() { [ "$(TZ=JST-9 date +%H%M)" -ge 2146 ]; }
until grep -q '^DDONE' "$S"; do sleep 5; done
late && { echo "DIAG skipped (late) $(date -Is)" >> "$S"; exit 0; }
echo "START DIAG2 $(date -Is)" >> "$S"
arm dhc c 64 1 N5_NARROW_MAX=32; p1=$APID; arm dhw nc-WIDE_EVERY 64 1 N5_NARROW_MAX=32; p2=$APID
(
    n=0
    until [ "$(cat "$B"/run-dhc-64-1.txt "$B"/run-dhw-64-1.txt 2>/dev/null | grep -c 'regions:')" = 2 ] || [ $n -ge 900 ]; do sleep 1; n=$((n + 1)); done
    for d in /tmp/n5c.*; do echo "$d $(grep -aohm1 '127.0.0.1:79[0-9][0-9]' $d/l1.log) before pin: $(cat $d/l*.log | grep -ac -- '-> SUSPECT')"; done > "$B/diag2-pin.txt"
    for q in $(pgrep -f "^$B/k-"); do taskset -a -p -c 0 "$q" > /dev/null 2>&1; done
    echo "PINNED $(date -Is) $(pgrep -fc "^$B/k-") kernels on cpu 0" >> "$S"
) &
guard DIAG2 $p1 $p2
echo "D2DONE $(date -Is)" >> "$S"
