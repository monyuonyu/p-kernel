#!/bin/bash
# N5-KDDS-WIDE first slice (n5-entry.md §18): arms A (16+4), B (16+16), NC (A
# with -DN2_NC_KDDS_NARROW_ONLY) at once, N5_KDDS=1, window 60 s.
# Children are direct (no $(...)) so wait sees them (PID 1 does not reap).
B=/build/n5k; T=$B/t; S=$B/sum.txt
: > "$S"
cd "$T" || exit 9
note() { echo "$(date -Is) $*" >> "$S"; }
note "start load $(cut -d' ' -f1-3 /proc/loadavg) avail_MB $(awk '/MemAvailable/ {print int($2/1024)}' /proc/meminfo)"
note "rerun with k-kd k-nc of the first run"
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
