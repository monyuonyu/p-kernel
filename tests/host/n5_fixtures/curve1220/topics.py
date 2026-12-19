#!/usr/bin/env python3
"""Per-topic medians (narrow and wide nodes) for every run record in a directory."""
import re, sys, glob, statistics, os
for f in sorted(glob.glob(os.path.join(sys.argv[1], "run-*.txt"))):
    rows = {}
    for line in open(f):
        m = re.match(r"\[n5\] topic id=(\d+) cls=(\w+) port=(\d+) rxb=([\d.]+) txb=([\d.]+)", line)
        if m:
            k = (m.group(2), int(m.group(3)))
            rows.setdefault(k, ([], []))
            rows[k][0].append(float(m.group(4))); rows[k][1].append(float(m.group(5)))
    out = []
    for (cls, port), (rx, tx) in sorted(rows.items()):
        out.append("%s/%d rx %.0f tx %.0f (n %d)" % (cls, port, statistics.median(rx), statistics.median(tx), len(rx)))
    print(os.path.basename(f), " | ".join(out))
