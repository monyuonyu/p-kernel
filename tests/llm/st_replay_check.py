#!/usr/bin/env python3
"""st_replay_check.py - the judge of [st-replay] (research/b-replay.md).

Reads <out>/plain-<seed>.log and <out>/nc-<seed>.log, the line
  [strp] seed S o0 O ring OLD CUR GEN rp OLD CUR GEN foreign OLD CUR GEN
Lines (fixed in the design before the judgement seeds 431-438, after the
seen seeds 403 404: rp.old - ring.old -0.471 -0.442, X1 is under half of it):
  R1  plain: rp.old  <= ring.old - X1     in at least NEED seeds (the past lessons are held better)
  R2  plain: rp.cur  <= ring.cur + X2     in at least NEED seeds (the price on the new lesson is bounded)
  R4  plain: rp.gen  <= ring.gen + X4     in at least NEED seeds (general text no worse)
  NC  nc (the store never gives a window): R1 must be RED
  a missing or unreadable log is a FAIL, never a pass
Reading only (not a gate): rp.old - foreign.old. On the seen seeds it was
-0.024 -0.011 = the win is the amount of text, not THOSE lessons (the 8
lessons are all from one text, so there is little to forget). A gate "it is
those lessons" (R3) was dropped before the judgement for that reason.
"""
import os
import re
import sys

X1 = 0.20
X2 = 0.05
X4 = 0.02
NEED = 6
NUM = r"(\S+) (\S+) (\S+)"
LINE = re.compile(r"^\[strp\] seed (\d+) o0 (\d+) ring " + NUM + " rp " + NUM + " foreign " + NUM)
KEYS = ("old", "cur", "gen")


def parse(ln):
    m = LINE.match(ln)
    if not m:
        return None
    try:
        v = [float(x) for x in m.groups()[2:]]
    except ValueError:
        return None
    if not all(x == x and 0 < x < 100 for x in v):
        return None
    return {a: dict(zip(KEYS, v[3 * i:3 * i + 3])) for i, a in enumerate(("ring", "rp", "foreign"))}


def read(path):
    try:
        with open(path) as f:
            for ln in f:
                r = parse(ln)
                if r:
                    return r
    except OSError:
        pass
    return None


def gates(r):
    return (r["rp"]["old"] <= r["ring"]["old"] - X1,
            r["rp"]["cur"] <= r["ring"]["cur"] + X2,
            r["rp"]["gen"] <= r["ring"]["gen"] + X4)


def judge(plain, nc, out=print):
    bad = [f"plain {s}" for s, r in plain.items() if r is None] + [f"nc {s}" for s, r in nc.items() if r is None]
    if bad:
        for b in bad:
            out(f"[st-replay] {b}: log missing or unreadable")
        out("[result] FAIL st-replay (missing logs)")
        return 1
    cnt = [0, 0, 0]
    ncr1 = 0
    for s in plain:
        r = plain[s]
        g = gates(r)
        cnt = [c + x for c, x in zip(cnt, g)]
        ncr1 += gates(nc[s])[0]
        out(f"[st-replay] seed {s}: old ring {r['ring']['old']:.4f} rp {r['rp']['old']:.4f} foreign {r['foreign']['old']:.4f} | "
            f"cur ring {r['ring']['cur']:.4f} rp {r['rp']['cur']:.4f} | gen ring {r['ring']['gen']:.4f} rp {r['rp']['gen']:.4f} "
            f"| rp-foreign old {r['rp']['old'] - r['foreign']['old']:+.4f} (reading) "
            f"-> " + " ".join(f"{k} {'ok' if x else 'RED'}" for k, x in zip(("R1", "R2", "R4"), g)))
    n = len(plain)
    ok = True
    for c, x, k, what in zip(cnt, (X1, X2, X4), ("R1", "R2", "R4"),
                             ("rp.old <= ring.old -", "rp.cur <= ring.cur +", "rp.gen <= ring.gen +")):
        g = c >= NEED
        ok = ok and g
        out(f"[st-replay] {'PASS' if g else 'FAIL'} {k} {what} {x} in {c}/{n} (need {NEED})")
    gn = ncr1 < NEED
    out(f"[st-replay] {'PASS' if gn else 'FAIL'} NC the store-gives-nothing build turns R1 red ({ncr1}/{n})")
    good = ok and gn
    out(f"[result] {'PASS' if good else 'FAIL'} st-replay")
    return 0 if good else 1


def row(ro, rc, rg, po, pc, pg, fo, fc, fg):
    return {"ring": dict(old=ro, cur=rc, gen=rg), "rp": dict(old=po, cur=pc, gen=pg), "foreign": dict(old=fo, cur=fc, gen=fg)}


def self_test():
    seeds = list(range(8))
    good = {s: row(4.0, 3.5, 3.4, 3.6, 3.52, 3.38, 3.9, 3.55, 3.39) for s in seeds}
    ncr = {s: row(4.0, 3.5, 3.4, 4.0, 3.5, 3.4, 3.9, 3.55, 3.39) for s in seeds}

    def some(bad):
        return {s: (bad if s < 3 else good[s]) for s in seeds}
    cases = [
        ("green", good, ncr, 0),
        ("r1-near-pass", some(row(4.0, 3.5, 3.4, 3.795, 3.52, 3.38, 3.9, 3.55, 3.39)), ncr, 0),
        ("r1-red", some(row(4.0, 3.5, 3.4, 3.85, 3.52, 3.38, 4.1, 3.55, 3.39)), ncr, 1),
        ("r2-red", some(row(4.0, 3.5, 3.4, 3.6, 3.60, 3.38, 3.9, 3.55, 3.39)), ncr, 1),
        ("foreign-same-ok", some(row(4.0, 3.5, 3.4, 3.6, 3.52, 3.38, 3.6, 3.52, 3.38)), ncr, 0),
        ("r4-red", some(row(4.0, 3.5, 3.4, 3.6, 3.52, 3.45, 3.9, 3.55, 3.39)), ncr, 1),
        ("two-red-ok", {s: (row(4.0, 3.5, 3.4, 3.95, 3.52, 3.38, 4.1, 3.55, 3.39) if s < 2 else good[s]) for s in seeds}, ncr, 0),
        ("nc-green", good, good, 1),
        ("missing-plain", good | {3: None}, ncr, 1),
        ("missing-nc", good, ncr | {5: None}, 1),
    ]
    bad = 0
    for name, p, n, want in cases:
        got = judge(p, n, out=lambda *_: None)
        print(f"  {'ok' if got == want else 'BAD'} {name} (rc {got}, want {want})")
        bad += got != want
    t = "[strp] seed 1 o0 0 ring 4.0 3.5 3.4 rp 3.6 3.52 3.38 foreign 3.9 3.55 3.39\n"
    r = parse(t)
    pk = r is not None and r["rp"]["cur"] == 3.52 and r["foreign"]["old"] == 3.9
    print(f"  {'ok' if pk else 'BAD'} parse")
    bad += not pk
    nn = parse(t.replace("3.52", "nan")) is None
    print(f"  {'ok' if nn else 'BAD'} nan-refused")
    bad += not nn
    print("self-test", "FAIL" if bad else "PASS")
    return 1 if bad else 0


def main():
    a = sys.argv[1:]
    if a and a[0] == "--self-test":
        return self_test()
    if len(a) != 3 or a[0] != "--seeds":
        print("usage: st_replay_check.py --self-test | --seeds '<s ...>' <out>")
        return 2
    seeds = a[1].split()
    plain = {s: read(os.path.join(a[2], f"plain-{s}.log")) for s in seeds}
    nc = {s: read(os.path.join(a[2], f"nc-{s}.log")) for s in seeds}
    return judge(plain, nc)


if __name__ == "__main__":
    sys.exit(main())
