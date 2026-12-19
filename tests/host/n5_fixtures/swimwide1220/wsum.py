#!/usr/bin/env python3
"""N5-SWIM-WIDE W1/W3 readings: SWIM 7375 receive frames/s medians (narrow, wide) per scenario record,
and '-> SUSPECT' lines per log file in a logs dir. Usage: wsum.py <rec dir> <logs dir>"""
import re, sys, glob, statistics, os
rec, logs = sys.argv[1], sys.argv[2]
for f in sorted(glob.glob(os.path.join(rec, "run-*.txt"))):
    v = {}
    for line in open(f):
        m = re.match(r"\[n5\] topic id=(\d+) cls=(\w+) port=7375 rxb=([\d.]+) txb=([\d.]+) rxf=([\d.]+)", line)
        if m:
            v.setdefault(m.group(2), []).append(float(m.group(5)))
        m = re.match(r"\[n5\] run .*region_ok=(\d+)", line)
        if m:
            reg = line.split("region_ok=")[1].split()[0]
    out = ["%s rxf med %.1f (n %d)" % (c, statistics.median(x), len(x)) for c, x in sorted(v.items())]
    print(os.path.basename(f), "SWIM7375", " | ".join(out), "region_ok", reg)
tot = 0
per = []
for f in sorted(glob.glob(os.path.join(logs, "*.log"))):
    n = sum(1 for line in open(f, errors="replace") if "-> SUSPECT" in line)
    if n:
        per.append("%s:%d" % (os.path.basename(f), n))
    tot += n
print("SUSPECT lines total", tot, "files", len(glob.glob(os.path.join(logs, "*.log"))), " ".join(per[:20]))
