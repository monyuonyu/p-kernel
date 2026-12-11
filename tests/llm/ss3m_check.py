#!/usr/bin/env python3
"""ss3m_check.py - the judge of [ss3m] (research/ss3-merge.md §4 and the audit-277 note).

Reads <out>/<arm>-<seed>.log for the arms plain, tfis, tswap, pmore, the line
  [ss3m] seed S U u arm A bpb X bothzero n
Lines (fixed in the design before the judgement seeds 471-478):
  F1  tfis <= plain - X1 in at least NEED seeds
  F2  tfis <= tswap - X1 in at least NEED seeds (what works is the content of F)
  F3  tfis <= plain + X3 in every seed           (no seed is hurt much)
  NC  tswap <= plain - X1 in FEWER than NEED seeds (the negative is red in F1)
  a missing or unreadable log is a FAIL, never a pass
P (a condition for the next step, not a gate; audit-277 note 2): with F1-F3
green, tfis <= pmore in at least NEED seeds is needed before B6's M is read;
fewer = "the gain is explained by the extra compute".
"""
import os
import re
import sys

X1 = 0.01
X3 = 0.03
NEED = 6
ARMS = ("plain", "tfis", "tswap", "pmore")
LINE = re.compile(r"^\[ss3m\] seed (\d+) U (\d+) arm (\w+) bpb (\S+) bothzero (\d+)")


def read(path, arm):
    try:
        with open(path) as f:
            for ln in f:
                m = LINE.match(ln)
                if m and m.group(3) == arm:
                    v = float(m.group(4))
                    if v == v and 0 < v < 100:
                        return v
    except (OSError, ValueError):
        pass
    return None


def judge(rows, out=print):
    """rows: {seed: {arm: float or None}}. Returns 0 = F1 F2 F3 green and NC red."""
    miss = [(s, a) for s, r in rows.items() for a in ARMS if r.get(a) is None]
    for s, a in miss:
        out(f"[ss3m] seed {s}: {a} log missing or unreadable")
    if miss or not rows:
        out("[result] FAIL ss3m (missing logs)")
        return 1
    f1 = f2 = f3 = nc = p = 0
    n = len(rows)
    for s, r in rows.items():
        a = r["tfis"] <= r["plain"] - X1
        b = r["tfis"] <= r["tswap"] - X1
        c = r["tfis"] <= r["plain"] + X3
        d = r["tswap"] <= r["plain"] - X1
        e = r["tfis"] <= r["pmore"]
        f1 += a; f2 += b; f3 += c; nc += d; p += e
        out(f"[ss3m] seed {s}: plain {r['plain']:.4f} tfis {r['tfis']:.4f} ({r['tfis'] - r['plain']:+.4f}) "
            f"tswap {r['tswap']:.4f} ({r['tfis'] - r['tswap']:+.4f}) pmore {r['pmore']:.4f} ({r['tfis'] - r['pmore']:+.4f}) "
            f"-> F1 {'ok' if a else 'RED'} F2 {'ok' if b else 'RED'} F3 {'ok' if c else 'RED'} NC {'green' if d else 'red'} P {'ok' if e else 'no'}")
    g1, g2, g3, gn = f1 >= NEED, f2 >= NEED, f3 == n, nc < NEED
    out(f"[ss3m] {'PASS' if g1 else 'FAIL'} F1 tfis <= plain - {X1} in {f1}/{n} (need {NEED})")
    out(f"[ss3m] {'PASS' if g2 else 'FAIL'} F2 tfis <= tswap - {X1} in {f2}/{n} (need {NEED})")
    out(f"[ss3m] {'PASS' if g3 else 'FAIL'} F3 tfis <= plain + {X3} in {f3}/{n} (need all)")
    out(f"[ss3m] {'PASS' if gn else 'FAIL'} NC tswap is red in F1 ({nc}/{n}, red below {NEED})")
    good = g1 and g2 and g3 and gn
    if good:
        out(f"[ss3m] P tfis <= pmore in {p}/{n}: "
            + ("read it in B6's M next" if p >= NEED else "the gain is explained by the extra compute (do not go to B6's M)"))
    else:
        out(f"[ss3m] P not read (F1-F3 not all green); tfis <= pmore in {p}/{n}")
    out(f"[result] {'PASS' if good else 'FAIL'} ss3m")
    return 0 if good else 1


def self_test():
    def row(pl, tf, ts, pm):
        return dict(plain=pl, tfis=tf, tswap=ts, pmore=pm)
    seeds = list(range(8))
    good = {s: row(3.32, 3.30, 3.33, 3.31) for s in seeds}
    cases = [
        ("green", good, 0),
        ("f1-near-pass", {s: row(3.32, 3.3095, 3.33, 3.31) for s in seeds}, 0),
        ("f1-red", {s: (row(3.32, 3.315, 3.34, 3.31) if s < 3 else good[s]) for s in seeds}, 1),
        ("f1-six", {s: (row(3.32, 3.315, 3.34, 3.31) if s < 2 else good[s]) for s in seeds}, 0),
        ("f2-red", {s: (row(3.32, 3.30, 3.305, 3.31) if s < 3 else good[s]) for s in seeds}, 1),
        ("f3-red", {s: (row(3.32, 3.36, 3.40, 3.31) if s == 0 else good[s]) for s in seeds}, 1),
        ("nc-green", {s: row(3.32, 3.28, 3.30, 3.31) for s in seeds}, 1),
        ("missing", good | {3: dict(good[3], tswap=None)}, 1),
        ("missing-pmore", good | {4: dict(good[4], pmore=None)}, 1),
        ("empty", {}, 1),
    ]
    bad = 0
    for name, rows, want in cases:
        got = judge(rows, out=lambda *_: None)
        print(f"  {'ok' if got == want else 'BAD'} {name} (rc {got}, want {want})")
        bad += got != want
    t = "[ss3m] seed 471 U 98304 arm tfis bpb 3.3116 bothzero 106624\n"
    m = LINE.match(t)
    ok = bool(m) and float(m.group(4)) == 3.3116 and m.group(3) == "tfis"
    print(f"  {'ok' if ok else 'BAD'} parse")
    bad += not ok
    import tempfile
    with tempfile.TemporaryDirectory() as d:
        p = os.path.join(d, "x.log")
        for txt, arm, want, name in ((t, "tfis", 3.3116, "read"), (t, "plain", None, "wrong-arm"),
                                     (t.replace("3.3116", "nan"), "tfis", None, "nan-refused"),
                                     ("", "tfis", None, "empty-log")):
            with open(p, "w") as f:
                f.write(txt)
            got = read(p, arm)
            print(f"  {'ok' if got == want else 'BAD'} {name}")
            bad += got != want
        got = read(os.path.join(d, "none.log"), "tfis")
        print(f"  {'ok' if got is None else 'BAD'} no-file")
        bad += got is not None
    print("self-test", "FAIL" if bad else "PASS")
    return 1 if bad else 0


def main():
    a = sys.argv[1:]
    if a and a[0] == "--self-test":
        return self_test()
    if len(a) != 3 or a[0] != "--seeds":
        print("usage: ss3m_check.py --self-test | --seeds '<s ...>' <out>")
        return 2
    seeds = a[1].split()
    rows = {s: {arm: read(os.path.join(a[2], f"{arm}-{s}.log"), arm) for arm in ARMS} for s in seeds}
    return judge(rows)


if __name__ == "__main__":
    sys.exit(main())
