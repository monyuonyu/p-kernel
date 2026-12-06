#!/usr/bin/env python3
"""st_replay_shift_check.py - the judge of [st-replay-shift] (research/b-replay.md §6).

Reads <out>/plain-<seed>.log (arms ring rp foreign) and <out>/nc-<seed>.log
(arm rp of the -DSTRP_NC_NONE build), lines
  [strs] seed S arm A oldA x oldB x cur x gen x drawn N ...
Lines fixed before the judgement seeds 461-468 (seen: probe5, seeds 403-406,
rp.oldA - ring.oldA -2.82 -3.14 -2.23 -2.02, rp.oldA - foreign.oldA -1.76
-1.76 -1.29 -1.26, rp.cur - ring.cur -0.37 -0.08 -0.26 -0.32; X1 and X2 are
under half of the smallest seen gap):
  S1  rp.oldA <= ring.oldA - X1      (the store keeps the old topic)
  S2  rp.oldA <= foreign.oldA - X2   (and it is the past lessons, not the amount of text)
  S3  rp.cur  <= ring.cur + X3       (the price on the new lesson is bounded)
  S4  rp.gen  <= ring.gen + X4       (general text no worse)
  each in at least NEED of the seeds
  NC  nc.rp (store gives nothing) in place of rp: S1 and S2 must both be RED
  a missing or unreadable log is a FAIL, never a pass
Reading only: rp.cur - foreign.cur (probe5 seed 403: +1.34), oldB, drawn.
"""
import os
import re
import sys

X1 = 1.00
X2 = 0.50
X3 = 0.10
X4 = 0.02
NEED = 6
LINE = re.compile(r"^\[strs\] seed (\d+) arm (ring|rp|foreign) oldA (\S+) oldB (\S+) cur (\S+) gen (\S+) drawn (\d+)")
KEYS = ("oldA", "oldB", "cur", "gen")


def parse(ln):
    m = LINE.match(ln)
    if not m:
        return None
    try:
        v = [float(x) for x in m.groups()[2:6]]
    except ValueError:
        return None
    if not all(x == x and 0 < x < 100 for x in v):
        return None
    d = dict(zip(KEYS, v))
    d["drawn"] = int(m.group(7))
    return m.group(2), d


def read(path, want):
    arms = {}
    try:
        with open(path) as f:
            for ln in f:
                r = parse(ln)
                if r:
                    arms[r[0]] = r[1]
    except OSError:
        return None
    return arms if all(a in arms for a in want) else None


def gates(rp, ring, foreign):
    return (rp["oldA"] <= ring["oldA"] - X1,
            rp["oldA"] <= foreign["oldA"] - X2,
            rp["cur"] <= ring["cur"] + X3,
            rp["gen"] <= ring["gen"] + X4)


def judge(plain, nc, out=print):
    bad = [f"plain {s}" for s, r in plain.items() if r is None] + [f"nc {s}" for s, r in nc.items() if r is None]
    if bad:
        for b in bad:
            out(f"[st-replay-shift] {b}: log missing or unreadable")
        out("[result] FAIL st-replay-shift (missing logs)")
        return 1
    cnt = [0, 0, 0, 0]
    ncc = [0, 0]
    for s in plain:
        r = plain[s]
        g = gates(r["rp"], r["ring"], r["foreign"])
        cnt = [c + x for c, x in zip(cnt, g)]
        gn = gates(nc[s]["rp"], r["ring"], r["foreign"])
        ncc = [ncc[0] + gn[0], ncc[1] + gn[1]]
        out(f"[st-replay-shift] seed {s}: oldA ring {r['ring']['oldA']:.4f} rp {r['rp']['oldA']:.4f} "
            f"foreign {r['foreign']['oldA']:.4f} nc {nc[s]['rp']['oldA']:.4f} | cur ring {r['ring']['cur']:.4f} "
            f"rp {r['rp']['cur']:.4f} foreign {r['foreign']['cur']:.4f} | gen ring {r['ring']['gen']:.4f} "
            f"rp {r['rp']['gen']:.4f} | oldB ring {r['ring']['oldB']:.4f} rp {r['rp']['oldB']:.4f} "
            f"foreign {r['foreign']['oldB']:.4f} | drawn rp {r['rp']['drawn']} nc {nc[s]['rp']['drawn']} -> "
            + " ".join(f"{k} {'ok' if x else 'RED'}" for k, x in zip(("S1", "S2", "S3", "S4"), g)))
    n = len(plain)
    ok = True
    for c, x, k, what in zip(cnt, (X1, X2, X3, X4), ("S1", "S2", "S3", "S4"),
                             ("rp.oldA <= ring.oldA -", "rp.oldA <= foreign.oldA -",
                              "rp.cur <= ring.cur +", "rp.gen <= ring.gen +")):
        g = c >= NEED
        ok = ok and g
        out(f"[st-replay-shift] {'PASS' if g else 'FAIL'} {k} {what} {x} in {c}/{n} (need {NEED})")
    gn = ncc[0] < NEED and ncc[1] < NEED
    out(f"[st-replay-shift] {'PASS' if gn else 'FAIL'} NC the store-gives-nothing build turns S1 and S2 red "
        f"(S1 {ncc[0]}/{n}, S2 {ncc[1]}/{n})")
    good = ok and gn
    out(f"[result] {'PASS' if good else 'FAIL'} st-replay-shift")
    return 0 if good else 1


def arms(ring, rp, foreign):
    k = lambda v: dict(zip(KEYS, v)) | {"drawn": 0}
    return {"ring": k(ring), "rp": k(rp), "foreign": k(foreign)}


def self_test():
    seeds = list(range(8))
    R, P, F = (6.0, 3.0, 3.5, 5.5), (3.4, 3.0, 3.3, 3.4), (5.0, 2.9, 3.0, 4.8)
    good = {s: arms(R, P, F) for s in seeds}
    ncg = {s: {"rp": dict(zip(KEYS, R)) | {"drawn": 0}} for s in seeds}

    def some(**kw):
        p = list(P)
        for i, k in enumerate(KEYS):
            if k in kw:
                p[i] = kw[k]
        return {s: (arms(R, tuple(p), F) if s < 3 else good[s]) for s in seeds}
    cases = [
        ("green", good, ncg, 0),
        ("s2-near-pass", some(oldA=4.49), ncg, 0),
        ("s2-just-red", some(oldA=4.6), ncg, 1),
        ("s1-red", some(oldA=5.1), ncg, 1),
        ("s2-red-foreign-as-good", {s: (arms(R, P, (3.6, 2.9, 3.0, 4.8)) if s < 3 else good[s]) for s in seeds}, ncg, 1),
        ("s3-red", some(cur=3.65), ncg, 1),
        ("s4-red", some(gen=5.6), ncg, 1),
        ("two-red-ok", {s: (arms(R, P, (3.6, 2.9, 3.0, 4.8)) if s < 2 else good[s]) for s in seeds}, ncg, 0),
        ("nc-green", good, {s: {"rp": dict(zip(KEYS, P)) | {"drawn": 0}} for s in seeds}, 1),
        ("missing-plain", good | {3: None}, ncg, 1),
        ("missing-nc", good, ncg | {5: None}, 1),
    ]
    bad = 0
    for name, p, n, want in cases:
        got = judge(p, n, out=lambda *_: None)
        print(f"  {'ok' if got == want else 'BAD'} {name} (rc {got}, want {want})")
        bad += got != want
    t = "[strs] seed 1 arm rp oldA 3.4 oldB 3.0 cur 3.3 gen 3.4 drawn 5000 oa 0 ob 0 of 0\n"
    r = parse(t)
    pk = r is not None and r[0] == "rp" and r[1]["cur"] == 3.3 and r[1]["drawn"] == 5000
    print(f"  {'ok' if pk else 'BAD'} parse")
    bad += not pk
    nn = parse(t.replace("3.3", "nan")) is None
    print(f"  {'ok' if nn else 'BAD'} nan-refused")
    bad += not nn
    print("self-test", "FAIL" if bad else "PASS")
    return 1 if bad else 0


def main():
    a = sys.argv[1:]
    if a and a[0] == "--self-test":
        return self_test()
    if len(a) != 3 or a[0] != "--seeds":
        print("usage: st_replay_shift_check.py --self-test | --seeds '<s ...>' <out>")
        return 2
    seeds = a[1].split()
    plain = {s: read(os.path.join(a[2], f"plain-{s}.log"), ("ring", "rp", "foreign")) for s in seeds}
    nc = {s: read(os.path.join(a[2], f"nc-{s}.log"), ("rp",)) for s in seeds}
    return judge(plain, nc)


if __name__ == "__main__":
    sys.exit(main())
