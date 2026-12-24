#!/usr/bin/env python3
"""tests/host/n5_kdds_check.py - the judge of N5-KDDS-WIDE first slice
(docs/architecture/30-module/research/n5-entry.md §18, fixed before measuring
2026-12-20).

  n5_kdds_check.py <dir A> <dir B> <dir NC> [--wa 4 --wb 16 --scen S1]
  n5_kdds_check.py --self-test
Each dir holds the run-*.txt records (run_n5_curve.sh with N5_KDDS=1) of one
arm: A = 16 narrow + 4 wide, B = 16 narrow + 16 wide, NC = A built with
-DN2_NC_KDDS_NARROW_ONLY. Per arm the median over the narrow nodes of the
record of scenario --scen (ratios from the window counts kdtxn kdpubn
kdwiden, not the one-decimal rates: 2026-12-20, the first run read 4.2 per
publish from 0.5 and 2.1 where the counts were 32 and 128 = 4.0):
  PRE  the run is valid (drop_pct <= 1, registered == N), narrow
       kdpub median > 0, every narrow node has kd* fields >= 0; the
       publish line holds for NC too (an arm that sent nothing at all
       has kdwide 0 as well and would pass as "NC PASS")
  K1   kdwide/kdpub: A in wa*[0.85, 1], B in wb*[0.85, 1]
  K2   (kdtx - kdwide)/kdpub: |B - A| / A <= 0.15
  NC   the NC arm must fail K1's A range (its kdwide is 0)
Verdict "[n5k] VERDICT GREEN | RED (K1) | RED (K2) | RED (K1 K2) | RED (NC) ... |
UNMEASURABLE"; exit 0, 1, 2. Readings: kdtx B/A, the narrow kdtx at 64 wide."""
import os
import re
import statistics
import subprocess
import sys
import tempfile

LO = 0.85
K2_MAX = 0.15
RUN_RE = re.compile(r'^\[n5\] run (.*)$')
NODE_RE = re.compile(r'^\[n5\] node (.*)$')
REC_RE = re.compile(r'^run-.*\.txt$')


def kv(s):
    return dict(p.split('=', 1) for p in s.split() if '=' in p)


def load(d, scen):
    out = []
    for name in sorted(os.listdir(d)):
        if not REC_RE.match(name):
            continue
        run, nodes = None, []
        for ln in open(os.path.join(d, name), errors='replace'):
            ln = ln.strip()
            m = RUN_RE.match(ln)
            if m:
                run = kv(m.group(1))
            m = NODE_RE.match(ln)
            if m:
                nodes.append(kv(m.group(1)))
        if run and run.get('scen') == scen:
            out.append((run, nodes))
    return out


def arm(d, scen, pre, name):
    recs = load(d, scen)
    if len(recs) != 1:
        pre.append('%s: %d records of %s (want 1)' % (name, len(recs), scen))
        return None
    run, nodes = recs[0]
    n = int(run['N'])
    if float(run['drop_pct']) > 1.0:
        pre.append('%s: drop %s%% > 1%%' % (name, run['drop_pct']))
    if int(run['registered']) != n:
        pre.append('%s: registered %s/%d' % (name, run['registered'], n))
    nar = [x for x in nodes if x.get('cls') == 'narrow']
    if not nar:
        pre.append('%s: no narrow node line' % name)
        return None
    try:
        vals = [(float(x['kdtxn']), float(x['kdpubn']), float(x['kdwiden'])) for x in nar]
        rates = [float(x['kdpub']) for x in nar]
    except KeyError:
        pre.append('%s: a narrow node line without kd* fields' % name)
        return None
    if any(min(v) < 0 for v in vals):
        pre.append('%s: a narrow node with kd* -1 (not measured)' % name)
        return None
    pub = statistics.median(rates)
    if statistics.median(v[1] for v in vals) <= 0:
        pre.append('%s: narrow kdpub median %.2f' % (name, pub))
        return None
    per_wide = statistics.median((v[2] / v[1]) if v[1] > 0 else 0.0 for v in vals)
    per_nar = statistics.median(((v[0] - v[2]) / v[1]) if v[1] > 0 else 0.0 for v in vals)
    tx = statistics.median(float(x['kdtx']) for x in nar)
    print('[n5k] %s N=%d: narrow %d, kdtx %.1f/s kdpub %.2f/s, wide per publish %.2f, narrow per publish %.2f'
          % (name, n, len(nar), tx, pub, per_wide, per_nar))
    return {'tx': tx, 'pub': pub, 'w': per_wide, 'n': per_nar}


def judge(da, db, dn, wa, wb, scen):
    pre = []
    A = arm(da, scen, pre, 'A')
    B = arm(db, scen, pre, 'B')
    C = arm(dn, scen, pre, 'NC')
    if pre or not (A and B and C):
        for p in pre:
            print('[n5k] PRE FAIL %s' % p)
        print('[n5k] VERDICT UNMEASURABLE')
        return 2
    print('[n5k] PRE PASS')
    k1 = LO * wa <= A['w'] <= wa + 1e-9 and LO * wb <= B['w'] <= wb + 1e-9
    k2 = A['n'] > 0 and abs(B['n'] - A['n']) / A['n'] <= K2_MAX + 1e-9
    nc_bad = LO * wa <= C['w'] <= wa + 1e-9
    print('[n5k] K1 %s (wide per publish A %.2f in [%.2f, %d], B %.2f in [%.2f, %d])'
          % ('PASS' if k1 else 'FAIL', A['w'], LO * wa, wa, B['w'], LO * wb, wb))
    print('[n5k] K2 %s (narrow per publish A %.2f B %.2f, %.1f%%, line %.0f%%)'
          % ('PASS' if k2 else 'FAIL', A['n'], B['n'],
             100 * abs(B['n'] - A['n']) / A['n'] if A['n'] > 0 else float('inf'), 100 * K2_MAX))
    print('[n5k] NC %s (NC wide per publish %.2f)' % ('FAIL (inside K1 A)' if nc_bad else 'PASS', C['w']))
    print('[n5k] read kdtx B/A %.2f; narrow kdtx at 64 wide %.1f/s (A publish rate x (narrow part + 64))'
          % (B['tx'] / A['tx'] if A['tx'] > 0 else float('inf'), A['pub'] * (A['n'] + 64)))
    reds = ([] if k1 else ['K1']) + ([] if k2 else ['K2']) + (['NC'] if nc_bad else [])
    print('[n5k] VERDICT %s' % ('GREEN' if not reds else 'RED (%s)' % ' '.join(reds)))
    return 0 if not reds else 1


def self_test():
    """made-up records per case; each with the verdict §18 fixes"""
    def write(d, n, scen, rows, drop='0.10', reg=None):
        os.makedirs(d, exist_ok=True)
        lines = ['[n5] run N=%d scen=%s rep=1 window=60 narrow_max=16 drop_pct=%s registered=%d alive=%d '
                 'relay_tcp=0 stopped=0 rows_full=0 region_ok=%d' % (n, scen, drop, reg if reg is not None else n, n, n)]
        for i, row in enumerate(rows):
            tx, pub, wide = row[:3]
            cnt = row[3] if len(row) > 3 else tuple(int(round(x * 60)) if x >= 0 else -1 for x in (tx, pub, wide))
            lines.append('[n5] node id=%d cls=narrow txb=1 rxb=1 cpu=1 pss=1 kdtx=%.1f kdpub=%.1f kdwide=%.1f '
                         'kdtxn=%d kdpubn=%d kdwiden=%d' % ((i + 1, tx, pub, wide) + cnt))
        lines.append('[n5] node id=300 cls=wide txb=1 rxb=1 cpu=1 pss=1 kdtx=0.0 kdpub=0.0 kdwide=0.0 '
                     'kdtxn=0 kdpubn=0 kdwiden=0')
        open(os.path.join(d, 'run-N%d-%s-1.txt' % (n, scen)), 'w').write('\n'.join(lines) + '\n')

    def arm_rows(w, narrow=10.0, pub=1.0, k=16):
        return [(pub * (narrow + w), pub, pub * w)] * k

    def case(cid, a, b, c, want, extra=None):
        with tempfile.TemporaryDirectory() as t:
            for nm, (n, rows, kw) in (('A', a), ('B', b), ('NC', c)):
                write(os.path.join(t, nm), n, 'S1', rows, **kw)
            if extra:
                extra(t)
            p = subprocess.run([sys.executable, os.path.abspath(__file__), os.path.join(t, 'A'),
                                os.path.join(t, 'B'), os.path.join(t, 'NC')], capture_output=True, text=True)
        got = [l for l in p.stdout.splitlines() if l.startswith('[n5k] VERDICT ')]
        got = got[-1][len('[n5k] VERDICT '):] if got else 'NONE (rc %d) %s' % (p.returncode, p.stderr[-200:])
        ok = got == want
        print('  %s  %s want %s got %s' % ('PASS' if ok else 'FAIL', cid, want, got))
        return not ok

    A = (20, arm_rows(4), {})
    B = (32, arm_rows(16), {})
    NC = (20, arm_rows(0), {})
    bad = 0
    bad += case('Q1 proportional', A, B, NC, 'GREEN')
    bad += case('Q2 B sends to half the wide', A, (32, arm_rows(8), {}), NC, 'RED (K1)')
    bad += case('Q3 K1 edge 0.85 x 16 = 13.6', A, (32, [(23.6, 1.0, 13.6)] * 16, {}), NC, 'GREEN')
    bad += case('Q4 K1 13.5 < 13.6', A, (32, [(23.5, 1.0, 13.5)] * 16, {}), NC, 'RED (K1)')
    bad += case('Q5 narrow part grows 20%', A, (32, arm_rows(16, narrow=12.0), {}), NC, 'RED (K2)')
    bad += case('Q6 narrow part grows 15%', A, (32, arm_rows(16, narrow=11.5), {}), NC, 'GREEN')
    bad += case('Q7 NC sends to wide', A, B, (20, arm_rows(4), {}), 'RED (NC)')
    bad += case('Q8 no publish in A', (20, arm_rows(4, pub=0.0), {}), B, NC, 'UNMEASURABLE')
    bad += case('Q9 drops 2%', (20, arm_rows(4), {'drop': '2.00'}), B, NC, 'UNMEASURABLE')
    bad += case('Q10 registered short', A, (32, arm_rows(16), {'reg': 31}), NC, 'UNMEASURABLE')
    bad += case('Q11 a node not measured', A, (32, arm_rows(16) + [(-1.0, -1.0, -1.0)], {}), NC, 'UNMEASURABLE')
    bad += case('Q12 K1 and K2 red', A, (32, arm_rows(8, narrow=14.0), {}), NC, 'RED (K1 K2)')
    bad += case('Q13 more than every wide (5 of 4)', (20, arm_rows(5), {}), B, NC, 'RED (K1)')

    def s0_only(t):
        p = os.path.join(t, 'B', 'run-N32-S1-1.txt')
        txt = open(p).read().replace('scen=S1', 'scen=S0')
        open(p, 'w').write(txt)
    bad += case('Q14 B has S0 only', A, B, NC, 'UNMEASURABLE', s0_only)

    def runlog(t):
        open(os.path.join(t, 'A', 'runlog.txt'), 'w').write('[n5] run N=20 scen=S1 rep=1 drop_pct=9 registered=1\n')
    bad += case('Q15 runlog.txt beside is not a record', A, B, NC, 'GREEN', runlog)
    # the first run (2026-12-20): 32 publishes and 128 wide sends in 60 s, the rates
    # at one decimal 0.5 and 2.1 (= 4.2 > 4); the counts say 4.0
    r16 = [(7.5, 0.5, 2.1, (448, 32, 128))] * 16
    bad += case('Q16 counts, not the rounded rates', (20, r16, {}), B, NC, 'GREEN')
    r17 = [(7.0, 0.5, 2.1)] * 16       # counts from the rates: 30 and 126 = 4.2
    bad += case('Q17 counts 126 of 30 publishes = 4.2', (20, r17, {}), B, NC, 'RED (K1)')
    bad += case('Q18 no publish in NC', A, B, (20, arm_rows(0, pub=0.0), {}), 'UNMEASURABLE')
    print('[n5k-self] %s' % ('ALL PASS' if bad == 0 else 'RED (%d)' % bad))
    return 0 if bad == 0 else 1


def main(argv):
    if len(argv) >= 2 and argv[1] == '--self-test':
        return self_test()
    if len(argv) < 4:
        print(__doc__)
        return 2
    opt = {'--wa': '4', '--wb': '16', '--scen': 'S1'}
    a = argv[4:]
    while a:
        if a[0] not in opt or len(a) < 2:
            print('[n5k] bad argument %s' % a[0])
            return 2
        opt[a[0]] = a[1]
        a = a[2:]
    return judge(argv[1], argv[2], argv[3], int(opt['--wa']), int(opt['--wb']), opt['--scen'])


if __name__ == '__main__':
    sys.exit(main(sys.argv))
