#!/bin/bash
# 12-20 04:30 run: N5 curve main measurement (n5-entry.md section 4): N=64 and N=128, 2 reps each,
# alternating 64,128,64,128, on master df652788 (ARP fix c, SWIM-WIDE cut 1, STT included).
# Memory guard: if MemAvailable < 1200 MB twice in a row (5 s apart), kill the run's process group
# and write MEM GUARD. Judge with n5_curve_check.py afterwards.
set -u
B=/build/n5c1220
S="$B/n5.txt"; rm -rf "$B"; mkdir -p "$B/t"; : > "$S"
cd "$B" || exit 1
tar -xf /build/n5c1220.tar -C t
make -C t/boot/linux_x86_64 clean > /dev/null
make -C t/boot/linux_x86_64 -j4 EXTRA_CFLAGS=-DSWARM_STOP_TEST_SIGN > "$B/build.log" 2>&1 || { echo BUILD-FAIL >> "$S"; exit 1; }
make -s -C t/relay > /dev/null 2>&1
cp t/boot/linux_x86_64/p-kernel "$B/k"
make -C t/boot/linux_x86_64 clean > /dev/null
echo "BUILT $(date -Is) sha256 $(sha256sum "$B/k" | cut -c1-16)" >> "$S"
i=0
for spec in 64:1 128:1 64:2 128:2; do
  n=${spec%%:*}; rep=${spec##*:}; i=$((i+1))
  echo "START n $n rep $rep $(date -Is) load $(cat /proc/loadavg) avail_MB=$(awk '/MemAvailable/{print int($2/1024)}' /proc/meminfo)" >> "$S"
  ( cd t && exec setsid env N5_N=$n N5_REP=$rep N5_ZONE=32 N5_WINDOW=60 N5_PORT=$((7820+i)) N5_OUT="$B/rec" \
      N5_LOGDIR="$B/logs-$n-$rep" N5_KERNEL="$B/k" bash tests/host/run_n5_curve.sh > "$B/run-$n-$rep.txt" 2>&1 ) &
  rp=$!
  low=0; minav=999999
  while kill -0 $rp 2>/dev/null; do
    av=$(awk '/MemAvailable/{print int($2/1024)}' /proc/meminfo)
    [ "$av" -lt "$minav" ] && minav=$av
    if [ "$av" -lt 1200 ]; then low=$((low+1)); else low=0; fi
    if [ "$low" -ge 2 ]; then
      echo "MEM GUARD n $n rep $rep avail_MB=$av $(date -Is)" >> "$S"
      kill -TERM -- -$rp 2>/dev/null; sleep 5; kill -KILL -- -$rp 2>/dev/null
      break
    fi
    sleep 5
  done
  wait $rp; rc=$?
  echo "rc=$rc n $n rep $rep $(date -Is) min_avail_MB=$minav load $(cat /proc/loadavg)" >> "$S"
  grep -a '^\[n5\] run' "$B/run-$n-$rep.txt" >> "$S"
  grep -q "MEM GUARD n $n rep $rep" "$S" && { echo "STOPPED after mem guard" >> "$S"; break; }
done
echo "DONE $(date -Is) load $(cat /proc/loadavg)" >> "$S"
