#!/bin/bash
# 12-20 04:30 run: N5-SWIM-WIDE W1-W3 (n5-swim-wide.md section 3, gates fixed before cut 1).
#  96 nodes (narrow 64 + wide 32), zone 32, window 60: master df652788 (cut 1), then the two negatives
#  -DN5SW_NC_BCAST_PING and -DN5SW_NC_NARROW_EVERY (each: W1 red expected), one rep each, in turn.
#  W2: 64 nodes (all narrow), master and the test-first tree d1d03dd0 at the same time.
# Memory guard as in n5c.sh (1200 MB twice -> kill the process groups).
set -u
B=/build/n5w1220
S="$B/w.txt"; rm -rf "$B"; mkdir -p "$B"; : > "$S"
T=/build/n5c1220/t
cd "$B" || exit 1
mk() { # name extra-cflags
  make -C "$T/boot/linux_x86_64" clean > /dev/null
  make -C "$T/boot/linux_x86_64" -j4 EXTRA_CFLAGS="-DSWARM_STOP_TEST_SIGN $2" > "$B/build-$1.log" 2>&1 || { echo "BUILD-FAIL $1" >> "$S"; exit 1; }
  cp "$T/boot/linux_x86_64/p-kernel" "$B/k-$1"
  echo "BUILT $1 $(sha256sum "$B/k-$1" | cut -c1-16)" >> "$S"
}
cp /build/n5c1220/k "$B/k-master"
mk bcast "-DN5SW_NC_BCAST_PING"
mk every "-DN5SW_NC_NARROW_EVERY"
make -C "$T/boot/linux_x86_64" clean > /dev/null
mkdir -p "$B/t0" && tar -xf /build/n5w-d1d0.tar -C "$B/t0"
make -C "$B/t0/boot/linux_x86_64" -j4 EXTRA_CFLAGS=-DSWARM_STOP_TEST_SIGN > "$B/build-d1d0.log" 2>&1 || { echo "BUILD-FAIL d1d0" >> "$S"; exit 1; }
cp "$B/t0/boot/linux_x86_64/p-kernel" "$B/k-d1d0"; rm -rf "$B/t0"
echo "BUILT d1d0 $(sha256sum "$B/k-d1d0" | cut -c1-16)" >> "$S"

launch() { # tag n port kernel  -> prints pid
  ( cd "$T" && exec setsid env N5_N=$2 N5_REP=1 N5_ZONE=32 N5_WINDOW=60 N5_PORT=$3 N5_OUT="$B/rec-$1" \
      N5_LOGDIR="$B/logs-$1" N5_KERNEL="$B/k-$4" bash tests/host/run_n5_curve.sh > "$B/run-$1.txt" 2>&1 ) &
  echo $!
}
guard() { # pids...
  low=0; minav=999999
  while :; do
    alive=0; for p in "$@"; do kill -0 $p 2>/dev/null && alive=1; done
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
  for p in "$@"; do wait $p; done
  echo "min_avail_MB=$minav load $(cat /proc/loadavg)" >> "$S"
}
i=0
for arm in master bcast every; do
  i=$((i+1))
  echo "START w96-$arm $(date -Is) load $(cat /proc/loadavg)" >> "$S"
  p=$(launch w96-$arm 96 $((7840+i)) $arm)
  guard $p
  grep -a '^\[n5\] run' "$B/run-w96-$arm.txt" >> "$S"
  grep -q "MEM GUARD" "$S" && { echo STOPPED >> "$S"; exit 1; }
done
echo "START w2 pair $(date -Is) load $(cat /proc/loadavg)" >> "$S"
p1=$(launch w64-master 64 7851 master)
p2=$(launch w64-d1d0 64 7852 d1d0)
guard $p1 $p2
grep -a '^\[n5\] run' "$B/run-w64-master.txt" "$B/run-w64-d1d0.txt" >> "$S"
echo "DONE $(date -Is) load $(cat /proc/loadavg)" >> "$S"
