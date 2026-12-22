#!/usr/bin/env python3
"""tests/host/n5kf_check.py - N5-KDDS-WIDE fix (research/n5-kdds-fix.md §3,
n5-entry.md §19; gates fixed before the first run 2026-12-20).

  n5kf_check.py --settled <logdir> <N> <zone>     (run_n5kf.sh: nodes whose
      last region agrees with the others naming it, size 2..zone)
  n5kf_check.py --collect <logdir> <out> k=v...   (run_n5kf.sh: the record)
  n5kf_check.py <rec A> <rec B>                   (judge two arms)
  n5kf_check.py --self-test
The record has one "node" line per node: i id cls coord pubs wide (window
deltas of `[n5-kdds] pubs= wide=`, the first and the last such line of the
log) and kf_lo kf_hi kf_dup (the last line). Gates:
  PRE  both arms: settled == N, registered == N, the median narrow pubs > 0
  K5   per arm the median over narrow nodes that are not their region's
       coordinator of wide/pubs; B <= 1.25 x A
  K6   per arm every node but the narrow publisher (node 3): kf_lo == 20
  K6w  per arm every node but the wide publisher (id 260): kf_hi == 20
With gw=1 on the run line (n5-entry.md §20, N5-KDDS-GW-WIDE; the [n4] line of
the same two `kdds`: gwb gwa = its gw= list before / after, "?" = stale, and
rrx dup cfar = deltas of relay_rx dup carry_far; far = delta of [locality]
far_msgs), R = regions in the record:
  PRE  the wide publisher's coordinator has rrx - dup >= 20
  K8   per arm, over all nodes: far / pubs <= 1.25 x (R - 1), the far sends
       one GLOBAL publish costs the swarm (redrawn before any run of a fix:
       cfar / (rrx - dup) of the wide coordinators, now a reading, stayed
       green on the test-first kernel)
  K9   every wide coordinator: a fresh row in gwb and in gwa
Readings: kf_dup (copies a node got twice), the coordinators' wide/pubs.
Verdict "[n5kf] VERDICT GREEN | RED (K5 K6 ...) | UNMEASURABLE (...)"; exit
0, 1, 2."""
import os
import re
import statistics
import sys
import tempfile

K5_MAX = 1.25
KD_RE = re.compile(r'\[n5-kdds\] pubs=(\d+) wide=(\d+) kf_lo=(\d+) kf_hi=(\d+) kf_dup=(\d+)')
N4_RE = re.compile(r'\[n4\] gateway=\w+ gw=(\S+) .*?relay_rx=(\d+) dup=(\d+) .*?carry_far=(\d+)')
FAR_RE = re.compile(r'\[locality\].*? far_msgs=(\d+)')
K8_MAX = 1.25
REG_RE = re.compile(r'\[region\] id=(\d+).*?size=(\d+)')


def log(d, i):
    with open(os.path.join(d, 'l%d.log' % i), 'rb') as f:
        return f.read().decode('latin-1').replace('\r', '')


def settled(d, n, zs):
    reg = {}
    for i in range(1, n + 1):
        try:
            m = REG_RE.findall(log(d, i))
        except OSError:
            continue
        if m:
            reg[i] = (m[-1][0], int(m[-1][1]))
    cnt = {}
    for c, s in reg.values():
        cnt[c] = cnt.get(c, 0) + 1
    return sum(1 for c, s in reg.values() if cnt[c] == s and 2 <= s <= zs)


def collect(d, out, kvs):
    kv = dict(p.split('=', 1) for p in kvs)
    lines = ['run ' + ' '.join('%s=%s' % (k, v) for k, v in kv.items() if k != 'nodes')]
    for spec in kv.get('nodes', '').split():
        i, nid, cls = spec.split(':')
        t = log(d, int(i))
        kd = KD_RE.findall(t)
        rg = REG_RE.findall(t)
        coord = rg[-1][0] if rg else '-'
        if len(kd) < 2:
            lines.append('node i=%s id=%s cls=%s coord=%s pubs=- wide=- kf_lo=- kf_hi=- kf_dup=-' % (i, nid, cls, coord))
            continue
        b, a = [tuple(int(x) for x in m) for m in (kd[0], kd[-1])]
        g = N4_RE.findall(t)
        fa = FAR_RE.findall(t)
        gw = ' gwb=- gwa=- rrx=- dup=- cfar=- far=-'
        if len(g) >= 2 and len(fa) >= 2:
            gw = ' gwb=%s gwa=%s rrx=%d dup=%d cfar=%d far=%d' % (
                (g[0][0], g[-1][0]) + tuple(int(g[-1][k]) - int(g[0][k]) for k in (1, 2, 3))
                + (int(fa[-1]) - int(fa[0]),))
        lines.append('node i=%s id=%s cls=%s coord=%s pubs=%d wide=%d kf_lo=%d kf_hi=%d kf_dup=%d'
                     % (i, nid, cls, coord, a[0] - b[0], a[1] - b[1], a[2], a[3], a[4]) + gw)
    with open(out, 'w') as f:
        f.write('\n'.join(lines) + '\n')
    return 0


def load(p):
    run, nodes = {}, []
    with open(p) as f:
        for ln in f:
            w = ln.split()
            if not w:
                continue
            kv = dict(x.split('=', 1) for x in w[1:] if '=' in x)
            if w[0] == 'run':
                run = kv
            elif w[0] == 'node':
                nodes.append(kv)
    return run, nodes


def num(v):
    try:
        return int(v)
    except (TypeError, ValueError):
        return None


def arm(p):
    """-> (pre problems, k5 median or None, k6 bad, k6w bad, readings)"""
    run, nodes = load(p)
    pre = []
    n = num(run.get('N'))
    if n is None or len(nodes) != n:
        pre.append('%s: %s node lines for N=%s' % (p, len(nodes), run.get('N')))
    if num(run.get('settled')) != n:
        pre.append('%s: settled %s of %s' % (p, run.get('settled'), n))
    if num(run.get('registered')) != n:
        pre.append('%s: registered %s of %s' % (p, run.get('registered'), n))
    narrow = [x for x in nodes if x.get('cls') == 'narrow']
    pubs = [num(x.get('pubs')) for x in narrow]
    if any(v is None for v in pubs) or not pubs or statistics.median(pubs) <= 0:
        pre.append('%s: narrow pubs %s' % (p, pubs))
    ratios, coord_r = [], []
    for x in narrow:
        pv, wv = num(x.get('pubs')), num(x.get('wide'))
        if pv is None or wv is None or pv <= 0:
            continue
        (coord_r if x.get('coord') == x.get('id') else ratios).append(wv / pv)
    k5 = statistics.median(ratios) if ratios else None
    if k5 is None:
        pre.append('%s: no narrow non-coordinator ratio' % p)
    pubn, pubw = run.get('pubn'), run.get('pubw')
    k6 = [x.get('i') for x in nodes if x.get('i') != pubn and num(x.get('kf_lo')) != 20]
    k6w = [x.get('i') for x in nodes if x.get('i') != pubw and num(x.get('kf_hi')) != 20]
    dup = sum(num(x.get('kf_dup')) or 0 for x in nodes)
    rd = 'dup=%d coord_wide_per_pub=%s' % (dup, ','.join('%.2f' % r for r in coord_r) or '-')
    return pre, k5, k6, k6w, rd


def fresh(gws):
    return [g for g in (gws or '-').split(',') if g != '-' and not g.endswith('?')]


def arm_gw(p):
    """§20 -> (judged?, pre problems, k8 bad, k9 bad, readings)"""
    run, nodes = load(p)
    if run.get('gw') != '1':
        return False, [], [], [], ''
    far = len({x.get('coord') for x in nodes}) - 1
    pubc = [x.get('coord') for x in nodes if x.get('i') == run.get('pubw')]
    pre, k8, k9, rd = [], [], [], []
    wc = [x for x in nodes if x.get('cls') == 'wide' and x.get('coord') == x.get('id')]
    if not pubc or pubc[0] not in [x.get('id') for x in wc]:
        pre.append('%s: no wide gateway of the wide publisher' % p)
    for x in wc:
        rrx, dup, cfar = (num(x.get(k)) for k in ('rrx', 'dup', 'cfar'))
        if None in (rrx, dup, cfar):
            pre.append('%s: id %s has no two [n4] lines' % (p, x.get('id')))
            continue
        got = rrx - dup
        if x.get('id') == pubc[0] and got < 20:
            pre.append('%s: gateway %s took %d relays' % (p, x.get('id'), got))
        if not fresh(x.get('gwb')) or not fresh(x.get('gwa')):
            k9.append(x.get('id'))
        rd.append('%s:%d/%d gw=%s>%s' % (x.get('id'), cfar, got, x.get('gwb'), x.get('gwa')))
    fs, ps = [num(x.get('far')) for x in nodes], [num(x.get('pubs')) for x in nodes]
    if None in fs or None in ps or sum(ps) <= 0:
        pre.append('%s: far / pubs not in every node line' % p)
    else:
        v = sum(fs) / sum(ps)
        rd.append('far/pub=%.2f(<=%.2f)' % (v, K8_MAX * far))
        if v > K8_MAX * far + 1e-9:
            k8.append('%.2f' % v)
    return True, pre, k8, k9, ' '.join(rd)


def judge(pa, pb, say=print):
    preA, k5A, k6A, k6wA, rdA = arm(pa)
    preB, k5B, k6B, k6wB, rdB = arm(pb)
    gwA, gwB = arm_gw(pa), arm_gw(pb)
    pre = preA + preB + gwA[1] + gwB[1]
    if gwA[0] != gwB[0]:
        pre.append('only one arm has the [n4] fields')
    for s in pre:
        say('[n5kf] PRE FAIL ' + s)
    if pre:
        say('[n5kf] VERDICT UNMEASURABLE (PRE)')
        return 2
    red = []
    ok5 = k5B <= K5_MAX * k5A + 1e-9
    say('[n5kf] K5 %s A=%.3f B=%.3f (B <= %.2f x A)' % ('PASS' if ok5 else 'FAIL', k5A, k5B, K5_MAX))
    if not ok5:
        red.append('K5')
    for name, a, b in (('K6', k6A, k6B), ('K6w', k6wA, k6wB)):
        ok = not a and not b
        say('[n5kf] %s %s A-short=%s B-short=%s' % (name, 'PASS' if ok else 'FAIL', a or '-', b or '-'))
        if not ok:
            red.append(name)
    if gwA[0]:
        for name, k in (('K8', 2), ('K9', 3)):
            ok = not gwA[k] and not gwB[k]
            say('[n5kf] %s %s A-bad=%s B-bad=%s' % (name, 'PASS' if ok else 'FAIL', gwA[k] or '-', gwB[k] or '-'))
            if not ok:
                red.append(name)
        say('[n5kf] gateways A %s | B %s' % (gwA[4], gwB[4]))
    else:
        say('[n5kf] K8 K9 not judged (a record from before n5-entry.md §20)')
    say('[n5kf] read A %s | B %s' % (rdA, rdB))
    if red:
        say('[n5kf] VERDICT RED (%s)' % ' '.join(red))
        return 1
    say('[n5kf] VERDICT GREEN')
    return 0


def self_test():
    """[n5kf-self] the judge on made-up records"""
    fails = []

    def rec(dd, name, n_w, wide_ratio, lo=20, hi=20, settled=None, pubs=10, gw=None):
        nm = 4
        n = nm + n_w
        p = os.path.join(dd, name)
        rows = ['run N=%d settled=%d registered=%d pubn=3 pubw=%d%s'
                % (n, n if settled is None else settled, n, nm + 5, ' gw=1' if gw else '')]
        for i in range(1, n + 1):
            if i <= nm:
                nid, cls, coord = i - 1, 'narrow', 0
                w = 99 if i == 1 else int(round(wide_ratio * pubs))
            else:
                nid, cls, coord = 256 + i - nm - 1, 'wide', 256 + (i - nm - 1) // 16 * 16
                w = 0
            rl = lo if i != 3 else 0
            rh = hi if i != nm + 5 else 0
            rows.append('node i=%d id=%d cls=%s coord=%d pubs=%d wide=%d kf_lo=%d kf_hi=%d kf_dup=0'
                        % (i, nid, cls, coord, pubs, w, rl, rh)
                        + (' gwb=%s gwa=%s rrx=%d dup=%d cfar=%d far=%d' % gw if gw else ''))
        with open(p, 'w') as f:
            f.write('\n'.join(rows) + '\n')
        return p

    quiet = lambda s: None
    with tempfile.TemporaryDirectory() as dd:
        cases = [
            ('green', rec(dd, 'a1', 16, 0.0), rec(dd, 'b1', 48, 0.0), 0),
            ('flat-red', rec(dd, 'a2', 16, 16.0), rec(dd, 'b2', 48, 48.0), 1),
            ('k6-red', rec(dd, 'a3', 16, 0.0, lo=19), rec(dd, 'b3', 48, 0.0), 1),
            ('k6w-red', rec(dd, 'a4', 16, 0.0), rec(dd, 'b4', 48, 0.0, hi=0), 1),
            ('pre', rec(dd, 'a5', 16, 0.0, settled=10), rec(dd, 'b5', 48, 0.0), 2),
            ('edge', rec(dd, 'a6', 16, 2.0), rec(dd, 'b6', 48, 2.5), 0),
            ('over', rec(dd, 'a7', 16, 2.0), rec(dd, 'b7', 48, 2.6), 1),
        ]
        for name, a, b, want in cases:
            got = judge(a, b, quiet)
            if got != want:
                fails.append('%s: exit %d, want %d' % (name, got, want))
        # §20: (gwb, gwa, rrx, dup, cfar, far) on every node, pubs=10; R = 2 in A, 4 in B
        ok = ('0', '0,272?', 40, 10, 30, 12)
        gws = [
            ('gw-green', ok, ('0,272', '272', 40, 10, 90, 37), 0, ''),
            ('gw-over-a', ('0', '0', 40, 10, 480, 13), ok, 1, 'K8'),
            ('gw-over-b', ok, ('0', '0', 40, 10, 91, 38), 1, 'K8'),
            ('gw-stale', ok, ('0', '0?,272?', 40, 10, 30, 12), 1, 'K9'),
            ('gw-empty', ('-', '0', 40, 10, 30, 12), ok, 1, 'K9'),
            ('gw-quiet', ('0', '0', 20, 10, 5, 12), ok, 2, 'PRE'),
        ]
        for name, a, b, want, why in gws:
            out = []
            got = judge(rec(dd, 'ga', 16, 0.0, gw=a), rec(dd, 'gb', 48, 0.0, gw=b), out.append)
            if got != want or (want and not (out[-1].endswith('(%s)' % why))):
                fails.append('%s: exit %d %s, want %d (%s)' % (name, got, out[-1], want, why))
        if judge(rec(dd, 'ga', 16, 0.0, gw=ok), rec(dd, 'gb', 48, 0.0), quiet) != 2:
            fails.append('gw-one-arm: judged with the [n4] fields in one arm only')
        with open(os.path.join(dd, 'l1.log'), 'w') as f:
            for gl, rx, du, cf in (('-', 5, 1, 7), ('0,272?', 45, 11, 37)):
                f.write('[n4] gateway=yes gw=%s ann_tx=3 ann_far=3 ann_fwd=0 ann_rx=1 relay_tx=9 relay_own=2 relay_rx=%d '
                        'dup=%d fwd_max=1 carry_near=4 carry_far=%d\r\n' % (gl, rx, du, cf))
                f.write('[locality] tx_msgs=%d far_msgs=%d near_msgs=1\r\n' % (9 * rx, 2 * rx))
                f.write('[n5-kdds] pubs=1 wide=2 kf_lo=3 kf_hi=4 kf_dup=5\r\n')
        collect(dd, os.path.join(dd, 'c'), ['N=1', 'nodes=1:256:wide'])
        if ' gwb=- gwa=0,272? rrx=40 dup=10 cfar=30 far=80' not in open(os.path.join(dd, 'c')).read():
            fails.append('gw-collect: ' + open(os.path.join(dd, 'c')).read())
        # the coordinator (node 1, wide 99) must not move K5
        out = []
        judge(rec(dd, 'a8', 16, 0.0), rec(dd, 'b8', 48, 0.0), out.append)
        if not any('K5 PASS A=0.000 B=0.000' in s for s in out):
            fails.append('coord: the coordinator entered K5: %s' % out)
    for f in fails:
        print('[n5kf-self] FAIL ' + f)
    print('[n5kf-self] %s' % ('ALL PASS' if not fails else 'RED'))
    return 1 if fails else 0


def main(a):
    if a[:1] == ['--self-test']:
        return self_test()
    if a[:1] == ['--settled']:
        print(settled(a[1], int(a[2]), int(a[3])))
        return 0
    if a[:1] == ['--collect']:
        return collect(a[1], a[2], a[3:])
    if len(a) != 2:
        print(__doc__)
        return 2
    return judge(a[0], a[1])


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
