#!/usr/bin/env python3
"""tops.py <run-*.txt>...: per record, per class: median and top 4 of txb/rxb, per-port medians, kd* medians.
A reading, not a gate."""
import sys, statistics as st


def kv(s):
    return dict(p.split('=', 1) for p in s.split() if '=' in p)


for f in sys.argv[1:]:
    nodes, top = [], []
    for ln in open(f, errors='replace'):
        if ln.startswith('[n5] node '):
            nodes.append(kv(ln))
        elif ln.startswith('[n5] topic '):
            top.append(kv(ln))
    print('##', '/'.join(f.split('/')[-2:]))
    for c in ('narrow', 'wide'):
        n = [x for x in nodes if x['cls'] == c]
        if not n:
            continue
        for k in ('txb', 'rxb'):
            s = sorted(((float(x[k]), int(x['id'])) for x in n), reverse=True)
            print('  %s %s med %.0f sum %.0f top %s' % (c, k, st.median(v for v, _ in s), sum(v for v, _ in s),
                  ' '.join('%d:%.0f' % (i, v) for v, i in s[:4])))
        for p in sorted({x['port'] for x in top if x['cls'] == c}, key=int):
            q = [x for x in top if x['cls'] == c and x['port'] == p]
            print('  %s port %s med rxb %.0f txb %.0f rxf %.1f txf %.1f' % ((c, p) + tuple(
                st.median(float(x[k]) for x in q) for k in ('rxb', 'txb', 'rxf', 'txf'))))
        if 'kdtx' in n[0]:
            print('  %s kd med tx %.1f pub %.2f wide %.2f' % ((c,) + tuple(
                st.median(float(x[k]) for x in n) for k in ('kdtx', 'kdpub', 'kdwide'))))
