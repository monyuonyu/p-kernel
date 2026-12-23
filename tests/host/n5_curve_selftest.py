#!/usr/bin/env python3
"""tests/host/n5_curve_selftest.py - fixtures for n5_curve_check.py.

Made-up records (flat / growing / missing / unmeasurable, n5-entry.md §3).
Every case names the lines it must see, so a judge that prints nothing and
exits 0 is red on every case (run with N5C_JUDGE=<stub> to show that).
Exit 0 = ALL PASS.
"""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
JUDGE = os.environ.get('N5C_JUDGE', os.path.join(HERE, 'n5_curve_check.py'))
NARROW_MAX = 64

BASE = {'txb': 1000.0, 'rxb': 2000.0, 'pss': 83000.0, 'cpu': 0.5}


def write_run(d, n, scen, rep, mod=None, runmod=None):
    """mod(id, cls, vals) may change one node's values in place;
    runmod(dict) may change the run line."""
    run = {'N': n, 'scen': scen, 'rep': rep, 'window': 60,
           'narrow_max': NARROW_MAX, 'drop_pct': '0.10', 'registered': n,
           'alive': n, 'relay_tcp': 0, 'stopped': n if scen == 'S1' else 0,
           'rows_full': 0, 'region_ok': n}
    if runmod:
        runmod(run)
    lines = ['[n5] run ' + ' '.join('%s=%s' % kv for kv in run.items())]
    for i in range(1, n + 1):
        cls = 'narrow' if i <= NARROW_MAX else 'wide'
        nid = i if cls == 'narrow' else 257 + (i - NARROW_MAX - 1)
        v = dict(BASE)
        # a little spread so median and p90 differ
        v['txb'] += (i % 7) * 10
        v['rxb'] += (i % 5) * 10
        if mod:
            mod(i, cls, scen, v)
        lines.append('[n5] node id=%d cls=%s txb=%.1f rxb=%.1f cpu=%.2f pss=%.0f' % (
            nid, cls, v['txb'], v['rxb'], v['cpu'], v['pss']))
    with open(os.path.join(d, 'run-N%d-%s-%d.txt' % (n, scen, rep)), 'w') as f:
        f.write('\n'.join(lines) + '\n')


def fleet(d, mod=None, runmod=None, skip=()):
    for n in (64, 128, 256):
        for s in ('S0', 'S1'):
            if (n, s) in skip:
                continue
            for rep in (1, 2):
                write_run(d, n, s, rep,
                          (lambda i, c, sc, v, n=n, rep=rep: mod(n, rep, i, c, sc, v)) if mod else None,
                          (lambda r, n=n, s=s, rep=rep: runmod(n, s, rep, r)) if runmod else None)


def scale(key, f, ns=(256,), scens=('S0', 'S1'), cls=None, reps=(1, 2)):
    def m(n, rep, i, c, sc, v):
        if n in ns and sc in scens and rep in reps and (cls is None or c == cls):
            v[key] *= f
    return m


def add(key, x, ns=(256,)):
    def m(n, rep, i, c, sc, v):
        if n in ns:
            v[key] += x
    return m


def setrun(field, val, n=256, scen='S1', rep=1):
    def m(rn, s, r, run):
        if rn == n and s == scen and r == rep:
            run[field] = val
    return m


def p90only(n, rep, i, c, sc, v):
    if n == 256 and i % 10 == 0:          # 10% of nodes much louder
        v['rxb'] *= 3


def drop_node_line(d, n, scen, rep):
    p = os.path.join(d, 'run-N%d-%s-%d.txt' % (n, scen, rep))
    with open(p) as f:
        ls = f.readlines()
    with open(p, 'w') as f:
        f.writelines(ls[:-1])


ALL_GATES = ['[n5c] V1 S1 N=128 narrow PASS', '[n5c] V2 S1 N=256 narrow PASS',
             '[n5c] V2 S1 N=256 wide PASS', '[n5c] V3 S0 N=256 wide PASS',
             '[n5c] V4 S1 N=256 rep 2 PASS', '[n5c] ALL PASS']

# name, builder(d), exit code, lines that must appear, lines that must not
CASES = [
    ('flat', lambda d: fleet(d), 0, ALL_GATES, ['FAIL']),
    ('grow-rx-S1', lambda d: fleet(d, scale('rxb', 1.3, scens=('S1',))), 1,
     ['[n5c] V2 S1 N=256 narrow FAIL', '[n5c] V2 S1 N=256 wide FAIL', '[n5c] RED:'],
     ['V1 S1 N=256 narrow FAIL', 'V2 S0 N=256 narrow FAIL', 'ALL PASS']),
    ('grow-tx-128', lambda d: fleet(d, scale('txb', 1.5, ns=(128,), cls='narrow')), 1,
     ['[n5c] V1 S0 N=128 narrow FAIL', '[n5c] V1 S1 N=128 narrow FAIL'],
     ['ALL PASS']),
    ('edge-1.19', lambda d: fleet(d, scale('rxb', 1.19)), 0,
     ['[n5c] V2 S0 N=256 narrow PASS', '[n5c] ALL PASS'], ['FAIL']),
    ('edge-1.21', lambda d: fleet(d, scale('rxb', 1.21)), 1,
     ['[n5c] V2 S0 N=256 narrow FAIL'], ['ALL PASS']),
    ('pss+3MB', lambda d: fleet(d, add('pss', 3072)), 1,
     ['[n5c] V3 S0 N=256 narrow FAIL', '[n5c] V3 S1 N=256 wide FAIL'],
     ['V1 S0 N=256 narrow FAIL', 'V2 S0 N=256 narrow FAIL', 'ALL PASS']),
    ('pss+1.9MB', lambda d: fleet(d, add('pss', 1946)), 0,
     ['[n5c] V3 S0 N=256 narrow PASS', '[n5c] ALL PASS'], ['FAIL']),
    ('wide-only', lambda d: fleet(d, scale('txb', 1.4, cls='wide')), 1,
     ['[n5c] V1 S0 N=256 wide FAIL', '[n5c] V1 S0 N=256 narrow PASS'], ['ALL PASS']),
    ('one-rep-grows', lambda d: fleet(d, scale('rxb', 1.5, reps=(2,))), 1,
     ['[n5c] V2 S0 N=256 narrow FAIL'], ['ALL PASS']),
    ('p90-only', lambda d: fleet(d, p90only), 0,
     ['[n5c] V2 S0 N=256 narrow PASS', '[n5c] ALL PASS'], ['FAIL']),
    ('missing-256-S0', lambda d: fleet(d, skip=((256, 'S0'),)), 3,
     ['[n5c] MISSING run N=256 S0', '[n5c] INCOMPLETE'], ['ALL PASS']),
    ('missing-base-wide', lambda d: fleet(d, skip=((128, 'S1'),)), 3,
     ['[n5c] MISSING run N=128 S1', '[n5c] INCOMPLETE'], ['ALL PASS']),
    ('drop-5pct', lambda d: fleet(d, runmod=setrun('drop_pct', '5.00')), 2,
     ['[n5c] UNMEASURABLE N=256 S1 rep 1: drop 5.00%', '[n5c] UNMEASURABLE:'], ['ALL PASS']),
    ('registered-short', lambda d: fleet(d, runmod=setrun('registered', 250)), 2,
     ['[n5c] UNMEASURABLE N=256 S1 rep 1: registered 250/256'], ['ALL PASS']),
    ('relay-tcp-64', lambda d: fleet(d, runmod=setrun('relay_tcp', 64, n=128, scen='S0')), 2,
     ['[n5c] UNMEASURABLE N=128 S0 rep 1: relay_tcp 64'], ['ALL PASS']),
    ('node-line-lost', lambda d: (fleet(d), drop_node_line(d, 256, 'S0', 2)), 2,
     ['[n5c] UNMEASURABLE N=256 S0 rep 2: 255 node lines'], ['ALL PASS']),
    ('v4-dead', lambda d: fleet(d, runmod=setrun('alive', 255)), 1,
     ['[n5c] V4 S1 N=256 rep 1 FAIL: alive 255/256'], ['ALL PASS']),
    ('v4-not-stopped', lambda d: fleet(d, runmod=setrun('stopped', 200, n=128)), 1,
     ['[n5c] V4 S1 N=128 rep 1 FAIL: stopped 200/128'], ['ALL PASS']),
    ('v4-S0-stop-ignored', lambda d: fleet(d, runmod=setrun('stopped', 0, scen='S0')), 0,
     ['[n5c] V4 S0 N=256 rep 1 PASS', '[n5c] ALL PASS'], ['FAIL']),
    ('v4-rows-full', lambda d: fleet(d, runmod=setrun('rows_full', 1, scen='S0', rep=2)), 1,
     ['[n5c] V4 S0 N=256 rep 2 FAIL: rows_full 1'], ['ALL PASS']),
    ('v4-region', lambda d: fleet(d, runmod=setrun('region_ok', 254, n=64)), 1,
     ['[n5c] V4 S1 N=64 rep 1 FAIL: region_ok 254/64'], ['ALL PASS']),
    # N5-CHECK-GLOB (audit-296): only run-*.txt are records. A runlog.txt with
    # run lines and no node lines (run_n5_curve.sh writes one beside them)
    # and a record under another name do not count.
    ('runlog-beside', lambda d: (fleet(d), runlog(d)), 0, ALL_GATES, ['UNMEASURABLE', 'FAIL']),
    # a base N outside --ns is judged by V4 as well
    ('v4-base-outside-ns', lambda d: fleet(d, runmod=setrun('alive', 1, n=64)), 1,
     ['[n5c] V4 S1 N=64 rep 1 FAIL: alive 1/64'], ['ALL PASS'], ['--ns', '256']),
    ('other-name-ignored', lambda d: (fleet(d), other_name(d)), 0, ALL_GATES, ['FAIL']),
]


def runlog(d):
    with open(os.path.join(d, 'runlog.txt'), 'w') as f:
        f.write('PRE avail_MB=10151\n[n5] run N=128 scen=S0 rep=1 window=60 narrow_max=64 '
                'drop_pct=3.74 registered=128 alive=128 relay_tcp=0 stopped=0 rows_full=0 region_ok=128\nrc=0\n')


def other_name(d):
    """a red record of N=256 S0 under a name that is not run-*.txt"""
    write_run(d, 256, 'S0', 9, None, lambda r: r.update(alive=1))
    os.rename(os.path.join(d, 'run-N256-S0-9.txt'), os.path.join(d, 'old-N256-S0-9.txt'))


FIXTURES = os.path.join(HERE, 'n5_fixtures')


def fixture_cases():
    """the real records: the dir as it is (runlog.txt, judge.txt, scripts
    beside) and a copy of its run-*.txt only must give the same lines and
    exit (audit-296 found the dir as it is UNMEASURABLE)."""
    import shutil
    fails = 0
    for name in ('base64', 'n96', 'n128-unmeasurable', 'curve1220'):
        src = os.path.join(FIXTURES, name)
        with tempfile.TemporaryDirectory() as d:
            for f in os.listdir(src):
                if f.startswith('run-') and f.endswith('.txt'):
                    shutil.copy(os.path.join(src, f), d)
            a = subprocess.run([sys.executable, JUDGE, src], capture_output=True, text=True)
            b = subprocess.run([sys.executable, JUDGE, d], capture_output=True, text=True)
        same = a.returncode == b.returncode and a.stdout == b.stdout and b.stdout
        fails += not same
        print('[n5c-self] fixture-%s %s (as is rc %d, run-*.txt only rc %d)' % (
            name, 'PASS' if same else 'FAIL', a.returncode, b.returncode))
    return fails


def main():
    fails = 0
    for name, build, code, must, mustnot, *args in CASES:
        with tempfile.TemporaryDirectory() as d:
            build(d)
            p = subprocess.run([sys.executable, JUDGE, d] + (args[0] if args else []),
                               capture_output=True, text=True)
        out = p.stdout
        why = []
        if p.returncode != code:
            why.append('exit %d, want %d' % (p.returncode, code))
        why += ['missing "%s"' % m for m in must if m not in out]
        why += ['unwanted "%s"' % m for m in mustnot if m in out]
        if why:
            fails += 1
            print('[n5c-self] %s FAIL: %s' % (name, '; '.join(why)))
        else:
            print('[n5c-self] %s PASS' % name)
    ff = fixture_cases()
    fails += ff
    print('[n5c-self] %d/%d' % (len(CASES) + 4 - fails, len(CASES) + 4))
    if fails:
        print('[n5c-self] RED')
        return 1
    print('[n5c-self] ALL PASS')
    return 0


if __name__ == '__main__':
    sys.exit(main())
