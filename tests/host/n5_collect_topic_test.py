#!/usr/bin/env python3
"""tests/host/n5_collect_topic_test.py - the per-topic record of n5_collect.py
(N5-SWIM-WIDE groundwork, research/n5-entry.md §14: the 96-node V2 red has no
per-topic numbers). Written before the code (2026-12-13): on a tree without it
n5_collect.py writes no "[n5] topic" line, so T1 and T2 are red (T3, a guard
that the judge's input does not move, is green there too).

A made-up node log with two `rx` outputs 10 s apart (window=10):
  [net-io] totals, then [net-io-t] port=7375 / port=0 / (second only) port=7400
  T1 one "[n5] topic" line per port seen in the window, with the node's id/cls
  T2 rates = (second - first) / window; a port only in the second output counts
     from 0 (rxb, txb, rxf, txf)
  T3 the "[n5] node"/"[n5] run" lines are the same as without topic lines in
     the log (the judge's input does not move)
Output: "[n5t] T<k> PASS|FAIL ..." then "[n5t] ALL PASS" (exit 0) or RED (1).
"""
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
COL = os.path.join(HERE, 'n5_collect.py')

LOG_TOPICS = """p-kernel> [net-io] txf=10 txb=1000 rxf=20 rxb=2000
[net-io-t] port=7375 txf=4 txb=400 rxf=10 rxb=1000
[net-io-t] port=0 txf=6 txb=600 rxf=10 rxb=1000
[region] id=3 size=2
p-kernel> [net-io] txf=40 txb=4000 rxf=80 rxb=9000
[net-io-t] port=7375 txf=14 txb=1400 rxf=40 rxb=5000
[net-io-t] port=0 txf=16 txb=1600 rxf=20 rxb=2000
[net-io-t] port=7400 txf=10 txb=1000 rxf=20 rxb=2000
"""


def rec(log):
    d = tempfile.mkdtemp(prefix='n5t.')
    os.makedirs(os.path.join(d, 'logs'))
    with open(os.path.join(d, 'logs', 'l0.log'), 'w') as f:
        f.write(log)
    with open(os.path.join(d, 'snap'), 'w') as f:
        f.write('drops 0\npid 999999999 None\n')
    out = os.path.join(d, 'out.txt')
    subprocess.run([sys.executable, '-I', COL, 'rec', os.path.join(d, 'snap'), os.path.join(d, 'logs'), out,
                    'N=1', 'scen=S0', 'rep=1', 'window=10', 'narrow_max=64', 'zone=4', 'registered=1',
                    'relay_tcp=0', 'nodes=0:7:narrow:999999999'],
                   check=True, stdout=subprocess.DEVNULL)
    return open(out).read().splitlines()


def kv(s):
    return dict(p.split('=', 1) for p in s.split() if '=' in p)


def main():
    bad = 0

    def r(name, ok, why=''):
        nonlocal bad
        print('[n5t] %s %s %s' % (name, 'PASS' if ok else 'FAIL', why))
        bad += not ok

    out = rec(LOG_TOPICS)
    topics = {}
    for ln in out:
        m = re.match(r'^\[n5\] topic (.*)$', ln)
        if m:
            t = kv(m.group(1))
            topics[t.get('port')] = t
    r('T1', sorted(topics) == ['0', '7375', '7400'] and
      all(t.get('id') == '7' and t.get('cls') == 'narrow' for t in topics.values()),
      'ports %s' % sorted(topics))
    want = {'7375': (400.0, 100.0, 3.0, 1.0), '0': (100.0, 100.0, 1.0, 1.0), '7400': (200.0, 100.0, 2.0, 1.0)}
    ok2 = len(topics) == 3
    for p, (rxb, txb, rxf, txf) in want.items():
        t = topics.get(p, {})
        try:
            ok2 = ok2 and abs(float(t['rxb']) - rxb) < 1e-6 and abs(float(t['txb']) - txb) < 1e-6 \
                and abs(float(t['rxf']) - rxf) < 1e-6 and abs(float(t['txf']) - txf) < 1e-6
        except (KeyError, ValueError):
            ok2 = False
    r('T2', ok2, ' '.join('%s:%s/%s' % (p, t.get('rxb'), t.get('txb')) for p, t in sorted(topics.items())))
    plain = rec('\n'.join(ln for ln in LOG_TOPICS.splitlines() if '[net-io-t]' not in ln) + '\n')
    keep = [ln for ln in out if not ln.startswith('[n5] topic ')]
    r('T3', keep == plain and any(ln.startswith('[n5] run ') for ln in keep), '%d vs %d lines' % (len(keep), len(plain)))
    print('[n5t] ALL PASS' if not bad else '[n5t] RED')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
