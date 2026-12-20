#!/bin/bash
# N5-KDDS-WIDE first slice (n5-entry.md §18): arms A (16+4), B (16+16), NC (A
# with -DN2_NC_KDDS_NARROW_ONLY) at once, N5_KDDS=1, window 60 s.
# Children are direct (no $(...)) so wait sees them (PID 1 does not reap).
B=/build/n5k; T=$B/t; S=$B/sum.txt
: > "$S"
cd "$T" || exit 9
note() { echo "$(date -Is) $*" >> "$S"; }
note "start load $(cut -d' ' -f1-3 /proc/loadavg) avail_MB $(awk '/MemAvailable/ {print int($2/1024)}' /proc/meminfo)"
make -C boot/linux_x86_64 clean > /dev/null 2>&1
make -C boot/linux_x86_64 -j3 EXTRA_CFLAGS="-DSWARM_STOP_TEST_SIGN -DN5_KDDS_TEST" > "$B/build-kd.log" 2>&1 || { note "build kd FAIL"; exit 1; }
cp boot/linux_x86_64/p-kernel "$B/k-kd"
make -C boot/linux_x86_64 clean > /dev/null 2>&1
make -C boot/linux_x86_64 -j3 EXTRA_CFLAGS="-DSWARM_STOP_TEST_SIGN -DN5_KDDS_TEST -DN2_NC_KDDS_NARROW_ONLY" > "$B/build-nc.log" 2>&1 || { note "build nc FAIL"; exit 1; }
cp boot/linux_x86_64/p-kernel "$B/k-nc"
make -C boot/linux_x86_64 clean > /dev/null 2>&1
note "built"
run() {  # <arm> <N> <port> <kernel>
  ( cd "$T" && exec setsid env N5_N=$2 N5_NARROW_MAX=16 N5_REP=1 N5_ZONE=32 N5_WINDOW=60 N5_PORT=$3 N5_KDDS=1 \
      N5_OUT="$B/rec-$1" N5_LOGDIR="$B/logs-$1" N5_KERNEL="$B/k-$4" bash tests/host/run_n5_curve.sh > "$B/run-$1.txt" 2>&1 ) &
}
run A 20 7861 kd; PA=$!
run B 32 7862 kd; PB=$!
run NC 20 7863 nc; PN=$!
wait $PA; wait $PB; wait $PN
note "done load $(cut -d' ' -f1-3 /proc/loadavg)"
python3 tests/host/n5_kdds_check.py "$B/rec-A" "$B/rec-B" "$B/rec-NC" > "$B/judge.txt" 2>&1
echo "rc=$?" >> "$B/judge.txt"
python3 tests/host/n5_kdds_check.py "$B/rec-A" "$B/rec-B" "$B/rec-NC" --scen S0 > "$B/judge-s0.txt" 2>&1
echo "rc=$?" >> "$B/judge-s0.txt"
note "judged"
echo DONE >> "$S"
