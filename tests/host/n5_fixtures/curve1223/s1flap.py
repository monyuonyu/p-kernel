#!/usr/bin/env python3
"""s1flap.py <logs dir>: '-> SUSPECT' lines split at '[stop] network command accepted' (S0 and before / S1).
Per target counts, observers, and how many are followed by 'recovered'. A reading, not a gate."""
import sys, re, glob, collections as C

pre, post, rec, dead = C.Counter(), C.Counter(), C.Counter(), C.Counter()
obs = C.defaultdict(set)
tx = {}
for f in glob.glob(sys.argv[1] + '/l*.log'):
    who = int(re.search(r'l(\d+)\.log', f).group(1))
    s = False
    for ln in open(f, errors='replace'):
        if '[stop] network command accepted' in ln:
            s = True
        m = re.search(r'\[swim\] (wide )?node (\d+) (-> SUSPECT|-> DEAD|recovered)', ln)
        if not m:
            continue
        t = int(m.group(2))
        if m.group(3) == '-> SUSPECT':
            (post if s else pre)[t] += 1
            if s:
                obs[t].add(who)
        elif s:
            (rec if m.group(3) == 'recovered' else dead)[t] += 1
print('before the stop: lines', sum(pre.values()), 'targets', len(pre), 'narrow targets', sum(1 for t in pre if t < 64))
print('after the stop : lines', sum(post.values()), 'targets', len(post), 'recovered', sum(rec.values()), 'dead', sum(dead.values()))
for t, n in post.most_common(12):
    print('  target %d lines %d observers %d' % (t, n, len(obs[t])))
