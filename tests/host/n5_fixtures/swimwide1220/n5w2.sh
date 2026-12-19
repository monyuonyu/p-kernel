#!/bin/bash
# continuation of n5w.sh (its master arm finished; the script itself vanished in the guard loop):
# the negatives bcast and every at 96 nodes in turn, then W2 (64 nodes, master and d1d03dd0 at once).
# Children are direct (no $(...)), so wait and kill -0 see them; PID 1 here does not reap.
set -u
B=/build/n5w1220
S="$B/w.txt"
T=/build/n5c1220/t
echo "RESUME $(date -Is) (n5w2.sh)" >> "$S"
guard() {
  low=0; minav=999999
  while :; do
    alive=0
    for p in "$@"; do
      st=$(awk '{print $3}' /proc/$p/stat 2>/dev/null)
      [ -n "$st" ] && [ "$st" != Z ] && alive=1
    done
    [ $alive = 0 ] && break
    av=$(awk '/MemAvailable/{print int($2/1024)}' /proc/meminfo)
    [ "$av" -lt "$minav" ] && minav=$av
    if [ "$av" -lt 1200 ]; then low=$((low+1)); else low=0; fi
    if [ "$low" -ge 2 ]; then
      echo "MEM GUARD avail_MB=$av $(date -Is)" >> "$S"
      for p in "$@"; do kill -TERM -- -$p 2>/dev/null; done; sleep 5
      for p in "$@"; do kill -KILL -- -$p 2>/dev/null; done
      break
    fi
    sleep 5
  done
  for p in "$@"; do wait $p 2>/dev/null; done
  echo "min_avail_MB=$minav load $(cat /proc/loadavg)" >> "$S"
}
i=1
for arm in bcast every; do
  i=$((i+1))
  echo "START w96-$arm $(date -Is) load $(cat /proc/loadavg)" >> "$S"
  ( cd "$T" && exec setsid env N5_N=96 N5_REP=1 N5_ZONE=32 N5_WINDOW=60 N5_PORT=$((7840+i)) N5_OUT="$B/rec-w96-$arm" \
      N5_LOGDIR="$B/logs-w96-$arm" N5_KERNEL="$B/k-$arm" bash tests/host/run_n5_curve.sh > "$B/run-w96-$arm.txt" 2>&1 ) &
  p=$!
  guard $p
  grep -a '^\[n5\] run' "$B/run-w96-$arm.txt" >> "$S"
  grep -q "MEM GUARD" "$S" && { echo STOPPED >> "$S"; exit 1; }
done
echo "START w2 pair $(date -Is) load $(cat /proc/loadavg)" >> "$S"
( cd "$T" && exec setsid env N5_N=64 N5_REP=1 N5_ZONE=32 N5_WINDOW=60 N5_PORT=7851 N5_OUT="$B/rec-w64-master" \
    N5_LOGDIR="$B/logs-w64-master" N5_KERNEL="$B/k-master" bash tests/host/run_n5_curve.sh > "$B/run-w64-master.txt" 2>&1 ) &
p1=$!
( cd "$T" && exec setsid env N5_N=64 N5_REP=1 N5_ZONE=32 N5_WINDOW=60 N5_PORT=7852 N5_OUT="$B/rec-w64-d1d0" \
    N5_LOGDIR="$B/logs-w64-d1d0" N5_KERNEL="$B/k-d1d0" bash tests/host/run_n5_curve.sh > "$B/run-w64-d1d0.txt" 2>&1 ) &
p2=$!
guard $p1 $p2
grep -a '^\[n5\] run' "$B/run-w64-master.txt" "$B/run-w64-d1d0.txt" >> "$S"
echo "DONE $(date -Is) load $(cat /proc/loadavg)" >> "$S"
