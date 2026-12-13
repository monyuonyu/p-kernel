#!/usr/bin/env python3
"""R2 の S だけの統計（判定ではない）: 腕ごと・点ごとに d = 他 − 出荷(off) の種の平均・標準誤差・max|d|、
出荷の種の幅、R2c（off-0-1 と off2-0-1 の bpb 行が同じか）。使い方: r2s_stats.py <out dir>"""
import os, re, statistics, sys

d = sys.argv[1]
pat = re.compile(r'^\[r2\] point U=(\d+) k=\d+ bpb=([0-9.]+)')


def read(path):
    pts = {}
    with open(path, errors='replace') as f:
        for ln in f:
            m = pat.match(ln)
            if m:
                pts[int(m.group(1))] = float(m.group(2))
    return pts


runs = {}
for name in sorted(os.listdir(d)):
    m = re.match(r'^(off2|off|fma|fm|nc)-0-(\d+)\.log$', name)
    if m:
        runs[(m.group(1), int(m.group(2)))] = read(os.path.join(d, name))

off = {s: p for (a, s), p in runs.items() if a == 'off'}
U = sorted({u for p in off.values() for u in p})
print('seeds off:', sorted(off))
for u in U:
    v = [off[s][u] for s in off if u in off[s]]
    print('U=%d off mean %.6f spread %.6f (n=%d)' % (u, statistics.mean(v), max(v) - min(v), len(v)))
for arm in ('fma', 'fm', 'nc'):
    for u in U:
        ds = [runs[(arm, s)][u] - off[s][u] for s in off
              if (arm, s) in runs and u in runs[(arm, s)] and u in off[s]]
        if not ds:
            print(arm, 'U=%d no pairs' % u)
            continue
        mu = statistics.mean(ds)
        se = statistics.stdev(ds) / len(ds) ** 0.5 if len(ds) > 1 else float('nan')
        print('%-3s U=%-6d n=%d mean d %+.6f se %.6f max|d| %.6f' % (arm, u, len(ds), mu, se, max(abs(x) for x in ds)))
a, b = runs.get(('off', 1)), runs.get(('off2', 1))
print('R2c off-0-1 vs off2-0-1:', 'same' if a and a == b else 'DIFFERENT or missing', a, b)
