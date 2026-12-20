#!/bin/bash
# audit-296 run: pilot only (not a verdict). Does a 900 s round get its merges
# adopted on the product path? A1 + A4 on shelf a, N 6000, round 900, cap 3000 s.
# Decided before running: if adopted >= half of the A4 merges, the next B6S6-LIVE
# real run is designed with a 900 s round; otherwise 1800 s.
set -u
W=/build/a296
cd "$W" || exit 2
rm -rf src && mkdir src && tar -xf src.tar -C src || exit 2
echo "start $(date -Is) load $(cut -d' ' -f1-3 /proc/loadavg)" > "$W/r.txt"
cd src
B6L_SMOKE=1 B6L_ARMS="A1 A4" B6L_SHELVES=a B6L_PASSES=6000 B6L_ROUND=900 B6L_TMO=3000 \
  B6L_OUT="$W/out" B6L_PORT=7731 nice -n 10 bash tests/llm/run_b6s6_live.sh > "$W/res.txt" 2>&1
echo "rc=$? end $(date -Is) load $(cut -d' ' -f1-3 /proc/loadavg)" >> "$W/r.txt"
grep -h 'adopted' "$W"/out/A4-a-n*.log | sed 's/^.*auto:/auto:/' | sort | uniq -c > "$W/adopt.txt"
echo DONE >> "$W/r.txt"
