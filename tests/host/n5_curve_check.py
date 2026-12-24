#!/usr/bin/env python3
"""tests/host/n5_curve_check.py - ROADMAP N5: is one node's cost flat in N?

Gates fixed before the first measurement in
docs/architecture/30-module/research/n5-entry.md §4 (do not move them after
seeing numbers):
  V1 send, V2 receive: per class, the median node at N is within 1.2x of the
      base (narrow ids: N=64; wide ids: N=128)
  V3 Pss: the median node at N is within base + 2 MB
  V4 correct: every node alive, every node in its own region, S1 stopped on
      every node within the window, zero table-full lines
  CPU is recorded only (throttling laptop).

Input: a directory of record files written by run_n5_curve.sh, one per run
(N, scenario, rep), named run-*.txt (any other file there, e.g. runlog.txt,
is not read). Each file has one run line and one line per node:
  [n5] run N=<n> scen=<S0|S1> rep=<r> window=<s> narrow_max=<m> drop_pct=<f>
       registered=<k> alive=<k> relay_tcp=<k> stopped=<k> rows_full=<k>
       region_ok=<k>
  [n5] node id=<id> cls=<narrow|wide> txb=<B/s> rxb=<B/s> cpu=<pct> pss=<kB>
A run is valid only if drop_pct <= 1, registered == N and relay_tcp < 64
(n5-entry.md §3); an invalid run makes its N "unmeasurable", never PASS.

Reps of one (N, scenario, class): the value is the mean of the reps' medians
(the same on the base side). Every rep must pass V4.

Exit: 0 ALL PASS, 1 RED (a gate failed), 2 UNMEASURABLE (a run broke the
validity rule), 3 INCOMPLETE (a needed run or class is missing).
Usage: n5_curve_check.py <dir> [--ns 64,128,256] [--scen S0,S1]
       [--base-narrow 64] [--base-wide 128]
"""
import os
import re
import statistics
import sys

RATIO = 1.2          # V1, V2 (n5-entry.md §4)
PSS_SLACK_KB = 2048  # V3
DROP_MAX = 1.0       # validity
TCP_MAX = 64

RUN_RE = re.compile(r'^\[n5\] run (.*)$')
NODE_RE = re.compile(r'^\[n5\] node (.*)$')
RECORD_RE = re.compile(r'^run-.*\.txt$')


def kv(s):
    return dict(p.split('=', 1) for p in s.split() if '=' in p)


def load(d):
    runs = []
    for name in sorted(os.listdir(d)):
        path = os.path.join(d, name)
        # N5-CHECK-GLOB (audit-296): only run-*.txt are records. run_n5_curve.sh
        # also leaves runlog.txt (run lines, no node lines) beside them.
        if not os.path.isfile(path) or not RECORD_RE.match(name):
            continue
        run, nodes = None, []
        with open(path, encoding='utf-8', errors='replace') as f:
            for ln in f:
                ln = ln.strip()
                m = RUN_RE.match(ln)
                if m:
                    run = kv(m.group(1))
                    continue
                m = NODE_RE.match(ln)
                if m:
                    nodes.append(kv(m.group(1)))
        if run is not None:
            run['_nodes'] = nodes
            run['_file'] = name
            runs.append(run)
    return runs


def q90(v):
    v = sorted(v)
    return v[min(len(v) - 1, int(0.9 * len(v)))]


def valid(r):
    n = int(r['N'])
    why = []
    if float(r['drop_pct']) > DROP_MAX:
        why.append('drop %s%% > %g%%' % (r['drop_pct'], DROP_MAX))
    if int(r['registered']) != n:
        why.append('registered %s/%d' % (r['registered'], n))
    if int(r['relay_tcp']) >= TCP_MAX:
        why.append('relay_tcp %s >= %d' % (r['relay_tcp'], TCP_MAX))
    if len(r['_nodes']) != n:
        why.append('%d node lines for N=%d' % (len(r['_nodes']), n))
    return why


def v4(r):
    n = int(r['N'])
    why = []
    if int(r['alive']) != n:
        why.append('alive %s/%d' % (r['alive'], n))
    if int(r['region_ok']) != n:
        why.append('region_ok %s/%d' % (r['region_ok'], n))
    if r['scen'] == 'S1' and int(r['stopped']) != n:
        why.append('stopped %s/%d' % (r['stopped'], n))
    if int(r['rows_full']) != 0:
        why.append('rows_full %s' % r['rows_full'])
    return why


def stat(runs, cls, key):
    """mean over reps of the median node; also the mean p90. None if a rep
    has no node of this class."""
    meds, p90s = [], []
    for r in runs:
        v = [float(x[key]) for x in r['_nodes'] if x.get('cls') == cls]
        if not v:
            return None
        meds.append(statistics.median(v))
        p90s.append(q90(v))
    return sum(meds) / len(meds), sum(p90s) / len(p90s)


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 3
    d = argv[1]
    opt = {'--ns': '64,128,256', '--scen': 'S0,S1',
           '--base-narrow': '64', '--base-wide': '128'}
    a = argv[2:]
    while a:
        if a[0] not in opt or len(a) < 2:
            print('[n5c] bad argument %s' % a[0])
            return 3
        opt[a[0]] = a[1]
        a = a[2:]
    ns = [int(x) for x in opt['--ns'].split(',')]
    scens = opt['--scen'].split(',')
    base = {'narrow': int(opt['--base-narrow']), 'wide': int(opt['--base-wide'])}

    runs = load(d)
    by = {}
    for r in runs:
        by.setdefault((int(r['N']), r['scen']), []).append(r)

    reds, unmeas, missing = [], [], []
    for (n, s), rs in sorted(by.items()):
        for r in rs:
            w = valid(r)
            if w:
                unmeas.append('N=%d %s rep %s: %s' % (n, s, r.get('rep'), ', '.join(w)))
                print('[n5c] UNMEASURABLE N=%d %s rep %s: %s' % (n, s, r.get('rep'), ', '.join(w)))
    for n in sorted(set(ns) | set(base.values())):
        for s in scens:
            if (n, s) not in by:
                missing.append('N=%d %s' % (n, s))
    if missing:
        for m in missing:
            print('[n5c] MISSING run %s' % m)

    # a base outside --ns is judged by V4 too: a ratio against a broken run says nothing
    used = {bn for bn in base.values() if any(n > bn for n in ns)}
    for n in sorted(set(ns) | used):
        for s in scens:
            rs = by.get((n, s))
            if not rs:
                continue
            for r in rs:
                w = v4(r)
                tag = 'V4 %s N=%d rep %s' % (s, n, r.get('rep'))
                if w:
                    reds.append(tag)
                    print('[n5c] %s FAIL: %s' % (tag, ', '.join(w)))
                else:
                    print('[n5c] %s PASS' % tag)
            if n not in ns:
                continue
            for cls in ('narrow', 'wide'):
                bn = base[cls]
                if n <= bn:
                    continue          # the base itself (or below it for this class)
                brs = by.get((bn, s))
                if not brs:
                    continue          # already reported as missing
                for key, gate in (('txb', 'V1'), ('rxb', 'V2'), ('pss', 'V3')):
                    cur = stat(rs, cls, key)
                    ref = stat(brs, cls, key)
                    tag = '%s %s N=%d %s' % (gate, s, n, cls)
                    if cur is None or ref is None:
                        missing.append('%s (no %s nodes)' % (tag, cls))
                        print('[n5c] MISSING %s: no %s nodes at N=%d or base %d' % (tag, cls, n, bn))
                        continue
                    if gate == 'V3':
                        line = ref[0] + PSS_SLACK_KB
                        ok = cur[0] <= line
                        txt = 'med %.0f kB base %.0f line %.0f (p90 %.0f / %.0f)' % (
                            cur[0], ref[0], line, cur[1], ref[1])
                    else:
                        line = ref[0] * RATIO
                        ok = cur[0] <= line
                        ratio = cur[0] / ref[0] if ref[0] > 0 else float('inf')
                        txt = 'med %.0f B/s base %.0f ratio %.2f line %.2f (p90 %.0f / %.0f)' % (
                            cur[0], ref[0], ratio, RATIO, cur[1], ref[1])
                    print('[n5c] %s %s: %s' % (tag, 'PASS' if ok else 'FAIL', txt))
                    if not ok:
                        reds.append(tag)
                cpu = stat(rs, cls, 'cpu')
                if cpu is not None:
                    print('[n5c] rec CPU %s N=%d %s med %.2f%% p90 %.2f%% (not a gate)' % (
                        s, n, cls, cpu[0], cpu[1]))

    if unmeas:
        print('[n5c] UNMEASURABLE: %d run(s) broke the validity rule' % len(unmeas))
        return 2
    if missing:
        print('[n5c] INCOMPLETE: %s' % '; '.join(missing))
        return 3
    if reds:
        print('[n5c] RED: %s' % '; '.join(reds))
        return 1
    print('[n5c] ALL PASS')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
