#!/usr/bin/env python3
"""tests/llm/organ_check.py - the judge of a public model run as an organ over
three nodes (docs/architecture/30-module/research/organ-petals.md §3, §4;
G1..G3 were fixed there before any code, G0 was added here before any run).

  organ_check.py <record>       judge
  organ_check.py --self-test    the judge on made-up records ([organ-self])

The record (organ_live.py), one line each, ids and via comma separated:
  ref p=P ids=..                     one node, forward_test (lm_generate)
  run arm=g1|g2|g0 p=P rep=R start=0|1 ids=.. via=.. [kill=K killed=N,N rec_ms=T]
via = who computed the back half of each token (0 = nobody said); kill = how
many tokens were out when the harness killed; rec_ms = kill to the first
token whose via is another node.
  PRE  every prompt has a 128-id ref with >= 16 different ids; 20 g1, 20 g2
       and 3 g0 runs; a started g2 / g0 run was killed at 64..120 tokens
  G0   both backs killed: no run finishes (the front really has no back half
       of its own; without this a front that computes alone passes G1 and G2)
  G1   20 of 20 equal the ref, and every token came by way of a back node
  G2   the serving back killed: >= 19 of 20 give all 128 tokens by way of the
       other back; no run, finished or not, shows a token that is not the ref's
  G3   median rec_ms of the finished g2 runs (right or wrong, G2 says which) <= 5000
Verdict "[organ] VERDICT GREEN | RED (..) | UNMEASURABLE"; exit 0, 1, 2."""
import os
import statistics
import sys
import tempfile

N_GEN, REPS, REPS0, G2_MIN, G3_MS = 128, 20, 3, 19, 5000
KILL_LO, KILL_HI = 64, 120
FRONT = 1


def ints(s):
    return [int(x) for x in s.split(',') if x]


def load(path):
    refs, runs = {}, []
    with open(path) as f:
        for ln in f:
            w = ln.split()
            if not w or w[0] not in ('ref', 'run'):
                continue
            kv = dict(x.split('=', 1) for x in w[1:])
            kv['ids'] = ints(kv.get('ids', ''))
            if w[0] == 'ref':
                refs[kv['p']] = kv['ids']
            else:
                kv['via'] = ints(kv.get('via', ''))
                kv['killed'] = ints(kv.get('killed', ''))
                runs.append(kv)
    return refs, runs


def judge(path, say=print):
    refs, runs = load(path)
    arm = {a: [r for r in runs if r['arm'] == a] for a in ('g0', 'g1', 'g2')}
    pre = []
    for a, want in (('g0', REPS0), ('g1', REPS), ('g2', REPS)):
        if len(arm[a]) != want:
            pre.append('%d %s runs, want %d' % (len(arm[a]), a, want))
    for p in sorted({r['p'] for r in runs}):
        ref = refs.get(p, [])
        if len(ref) != N_GEN or len(set(ref)) < 16:
            pre.append('ref p=%s: %d ids, %d different' % (p, len(ref), len(set(ref))))
    for r in arm['g0'] + arm['g2']:
        if r['start'] == '1' and len(r['ids']) >= KILL_LO and not KILL_LO <= int(r.get('kill', -1)) <= KILL_HI:
            pre.append('%s rep=%s killed at %s' % (r['arm'], r['rep'], r.get('kill')))
    for s in pre:
        say('[organ] PRE FAIL ' + s)
    if pre:
        say('[organ] VERDICT UNMEASURABLE')
        return 2

    def prefix(r):
        return r['ids'] == refs[r['p']][:len(r['ids'])]

    def by_back(r):
        return len(r['via']) == len(r['ids']) and all(v not in (0, FRONT) for v in r['via'])

    bad = {}
    bad['G0'] = [r['rep'] for r in arm['g0']
                 if r['start'] != '1' or not KILL_LO <= len(r['ids']) < N_GEN or len(set(r['killed'])) != 2]
    bad['G1'] = [r['rep'] for r in arm['g1'] if r['ids'] != refs[r['p']] or not by_back(r)]
    done, wrong = [], []
    for r in arm['g2']:
        if not prefix(r):
            wrong.append(r['rep'])
        if (len(r['ids']) == N_GEN and by_back(r) and len(r['killed']) == 1
              and r['via'][-1] not in r['killed'] and int(r.get('rec_ms', -1)) >= 0):
            done.append(r)
    bad['G2'] = wrong if wrong else ([] if len(done) >= G2_MIN else ['finished %d of %d' % (len(done), REPS)])
    med = statistics.median(int(r['rec_ms']) for r in done) if done else None
    bad['G3'] = [] if med is not None and med <= G3_MS else ['median %s ms' % med]
    red = []
    for g in ('G0', 'G1', 'G2', 'G3'):
        say('[organ] %s %s %s' % (g, 'FAIL' if bad[g] else 'PASS', 'bad=' + ','.join(bad[g]) if bad[g] else ''))
        if bad[g]:
            red.append(g)
    say('[organ] read g1 equal %d/%d, g2 finished %d/%d, wrong %d, recovery median %s ms'
        % (sum(r['ids'] == refs[r['p']] for r in arm['g1']), REPS, len(done), REPS, len(wrong), med))
    say('[organ] VERDICT ' + ('RED (%s)' % ' '.join(red) if red else 'GREEN'))
    return 1 if red else 0


def self_test():
    ref = [(i * 7) % 40 for i in range(N_GEN)]
    alt = [x + 100 for x in ref]

    def rec(d, g1=None, g2=None, g0=None, n2=0, refids=ref):
        """base records; g1 g2 g0 = overrides, g2 on the first n2 runs"""
        def ln(arm, rep, ids, via, more, over):
            kv = dict(arm=arm, p='0', rep=str(rep), start='1', ids=ids, via=via, **more)
            kv.update(over or {})
            kv['ids'], kv['via'] = (','.join(map(str, kv[k])) for k in ('ids', 'via'))
            return 'run ' + ' '.join('%s=%s' % x for x in kv.items() if x[1] is not None)
        out = ['ref p=0 ids=' + ','.join(map(str, refids))]
        for i in range(REPS):
            out.append(ln('g1', i, ref, [2] * N_GEN, {}, g1 if i == 7 else None))
            out.append(ln('g2', i, ref, [2] * 65 + [3] * 63, dict(kill=64, killed=2, rec_ms=900), g2 if i < n2 else None))
        for i in range(REPS0):
            out.append(ln('g0', i, ref[:65], [2] * 65, dict(kill=64, killed='2,3'), g0 if i == 1 else None))
        p = os.path.join(d, 'r')
        with open(p, 'w') as f:
            f.write('\n'.join(out) + '\n')
        return p

    none = dict(start='0', ids=[], via=[], kill=None, killed='', rec_ms=None)
    short = dict(ids=ref[:70], via=[2] * 65 + [3] * 5)
    norep = dict(ids=ref[:65] + alt[65:])
    cases = [
        ('green', {}, 'GREEN'),
        ('one-short', dict(g2=short, n2=1), 'GREEN'),
        ('two-short', dict(g2=short, n2=2), 'RED (G2)'),
        ('no-replay', dict(g2=norep, n2=1), 'RED (G2)'),
        ('no-replay-all', dict(g2=norep, n2=20), 'RED (G2)'),
        ('wrong-then-short', dict(g2=dict(ids=ref[:65] + alt[65:70], via=[2] * 65 + [3] * 5), n2=1), 'RED (G2)'),
        ('no-reroute', dict(g2=dict(ids=ref[:65], via=[2] * 65, rec_ms=None), n2=20), 'RED (G2 G3)'),
        ('kill-did-nothing', dict(g2=dict(via=[2] * 128, rec_ms=None), n2=20), 'RED (G2 G3)'),
        ('front-after-kill', dict(g2=dict(via=[2] * 65 + [1] * 63), n2=20), 'RED (G2 G3)'),
        ('slow', dict(g2=dict(rec_ms=5001), n2=11), 'RED (G3)'),
        ('g1-one-id', dict(g1=dict(ids=ref[:127] + [999])), 'RED (G1)'),
        ('g1-front-alone', dict(g1=dict(via=[1] * 128)), 'RED (G1)'),
        ('g1-nobody-said', dict(g1=dict(via=[0] * 128)), 'RED (G1)'),
        ('g0-finishes', dict(g0=dict(ids=ref, via=[2] * 65 + [1] * 63)), 'RED (G0)'),
        ('late-kill', dict(g2=dict(kill=121), n2=1), 'UNMEASURABLE'),
        ('ref-loop', dict(refids=[5, 6] * 64), 'UNMEASURABLE'),
    ]
    fails = []
    with tempfile.TemporaryDirectory() as d:
        for name, kw, want in cases:
            out = []
            judge(rec(d, **kw), out.append)
            if out[-1] != '[organ] VERDICT ' + want:
                fails.append('%s: %s, want %s' % (name, out[-1], want))
        # the kernel does not know `organ`: every gate red, not "unmeasurable"
        out = []
        p = rec(d, g2=none, n2=20)
        with open(p) as f:
            t = f.read().split('\n')
        with open(p, 'w') as f:
            f.write('\n'.join(x if x.startswith('ref') or not x else
                              ' '.join(w for w in x.split() if w.split('=')[0] in ('run', 'arm', 'p', 'rep'))
                              + ' start=0 ids= via=' for x in t))
        judge(p, out.append)
        if out[-1] != '[organ] VERDICT RED (G0 G1 G2 G3)':
            fails.append('no-command: ' + out[-1])
        # a record that stops early is not a pass
        with open(p, 'w') as f:
            f.write('\n'.join(t[:30]))
        judge(p, out.append)
        if out[-1] != '[organ] VERDICT UNMEASURABLE':
            fails.append('cut: ' + out[-1])
    for f in fails:
        print('[organ-self] FAIL ' + f)
    print('[organ-self] ' + ('RED' if fails else 'ALL PASS'))
    return 1 if fails else 0


if __name__ == '__main__':
    if sys.argv[1:] == ['--self-test']:
        sys.exit(self_test())
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(2)
    sys.exit(judge(sys.argv[1]))
