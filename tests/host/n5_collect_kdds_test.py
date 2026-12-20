#!/usr/bin/env python3
"""tests/host/n5_collect_kdds_test.py - the kdds counts of n5_collect.py
(N5-KDDS-WIDE first slice, research/n5-entry.md §18). Written before the code
(2026-12-20): on a tree without it the node line has no kd* field, so K1 and
K3 are red (K2, the guard that a record without kdds=1 does not move, is
green there too).

A made-up node log with two `rx` + `kdds` outputs 10 s apart (window=10):
  [locality] tx_msgs (the kdds deliveries) and, in a -DN5_KDDS_TEST build,
  [n5-kdds] pubs (GLOBAL publishes to every node) wide (their sends to wide ids)
  K1 kdds=1: the node line ends with kdtx kdpub kdwide = (second - first) / window
  K2 no kdds key: the node line is the same as from the log without the
     [locality] / [n5-kdds] lines (the default record does not move)
  K3 kdds=1 and one [n5-kdds] line only: kdpub=-1.0 kdwide=-1.0 (not
     measured), kdtx still from [locality]
  K4 the window counts as integers kdtxn kdpubn kdwiden (2026-12-20: the
     first run's rates at one decimal made 32 publishes and 128 wide sends in
     60 s read 0.5 and 2.1 = 4.2 per publish, past the K1 line 4; the counts
     give 4.0); one [n5-kdds] line only: kdpubn=-1 kdwiden=-1
Output: "[n5k] K<k> PASS|FAIL ..." then "[n5k] ALL PASS" (exit 0) or RED (1).
"""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
COL = os.path.join(HERE, 'n5_collect.py')

IO1 = "p-kernel> [net-io] txf=10 txb=1000 rxf=20 rxb=2000\n"
IO2 = "p-kernel> [net-io] txf=40 txb=4000 rxf=80 rxb=9000\n"
LOC1 = "[locality] tx_msgs=100 far_msgs=10 near_msgs=90 tx_bytes=1 far_bytes=1 near_bytes=0\n"
LOC2 = "[locality] tx_msgs=400 far_msgs=40 near_msgs=360 tx_bytes=1 far_bytes=1 near_bytes=0\n"
K1L = "[n5-kdds] pubs=20 wide=80\n"
K2L = "[n5-kdds] pubs=40 wide=160\n"


def rec(log, kdds):
    d = tempfile.mkdtemp(prefix='n5k.')
    os.makedirs(os.path.join(d, 'logs'))
    with open(os.path.join(d, 'logs', 'l0.log'), 'w') as f:
        f.write(log)
    me = str(os.getpid())      # alive: the node line needs a Pss
    with open(os.path.join(d, 'snap'), 'w') as f:
        f.write('drops 0\npid %s None\n' % me)
    out = os.path.join(d, 'out.txt')
    args = [sys.executable, '-I', COL, 'rec', os.path.join(d, 'snap'), os.path.join(d, 'logs'), out,
            'N=1', 'scen=S0', 'rep=1', 'window=10', 'narrow_max=64', 'zone=4', 'registered=1',
            'relay_tcp=0', 'nodes=0:7:narrow:%s' % me]
    if kdds:
        args.append('kdds=1')
    subprocess.run(args, check=True, stdout=subprocess.DEVNULL)
    return [l for l in open(out).read().splitlines() if l.startswith('[n5] node ')]


def kv(s):
    return dict(p.split('=', 1) for p in s.split() if '=' in p)


def strip_pss(lines):
    return [' '.join(p for p in l.split() if not p.startswith('pss=')) for l in lines]


def main():
    bad = 0

    def r(name, ok, why=''):
        nonlocal bad
        bad += not ok
        print('[n5k] %s %s %s' % (name, 'PASS' if ok else 'FAIL', why))

    full = IO1 + LOC1 + K1L + IO2 + LOC2 + K2L
    n = rec(full, True)
    v = kv(n[0]) if n else {}
    r('K1', v.get('kdtx') == '30.0' and v.get('kdpub') == '2.0' and v.get('kdwide') == '8.0',
      repr(n))
    a = rec(full, False)
    b = rec(IO1 + IO2, False)
    r('K2', bool(a) and strip_pss(a) == strip_pss(b) and 'kdtx' not in a[0], '%r vs %r' % (a, b))
    n = rec(IO1 + LOC1 + IO2 + LOC2 + K2L, True)
    v = kv(n[0]) if n else {}
    r('K3', v.get('kdtx') == '30.0' and v.get('kdpub') == '-1.0' and v.get('kdwide') == '-1.0', repr(n))
    n = rec(IO1 + LOC1 + "[n5-kdds] pubs=32 wide=27\n" + IO2 + LOC2 + "[n5-kdds] pubs=64 wide=155\n", True)
    v = kv(n[0]) if n else {}
    r('K4a', v.get('kdtxn') == '300' and v.get('kdpubn') == '32' and v.get('kdwiden') == '128', repr(n))
    n = rec(IO1 + LOC1 + IO2 + LOC2 + K2L, True)
    v = kv(n[0]) if n else {}
    r('K4b', v.get('kdtxn') == '300' and v.get('kdpubn') == '-1' and v.get('kdwiden') == '-1', repr(n))
    print('[n5k] %s' % ('ALL PASS' if bad == 0 else 'RED'))
    return 0 if bad == 0 else 1


if __name__ == '__main__':
    sys.exit(main())
