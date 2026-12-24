#!/usr/bin/env python3
"""b5_shard_check.py - the judge of [b5-shard] (B5 step 12, research/b5-shard.md).

Reads <out>/plain-<seed>.log and <out>/nczero-<seed>.log, the line
  [b5s] seed S U u E e starts s0 s1 alone A shard SH same SA full F
Lines (fixed in the design before the judgement seeds 411-418):
  S1  plain: shard <= alone - X1 in at least NEED seeds  (two members with
      different windows beat the lone node with the same corpus and compute)
  S2  plain: shard <= same - X2 in at least NEED seeds   (different windows beat
      the product's one shared order)
  NC  nczero (every rank from window 0): S2 must be RED (fewer than NEED)
  a missing or unreadable log is a FAIL, never a pass
Reading only: full and eff = (alone - shard) / (alone - full).
"""
import os
import re
import sys

X1 = 0.05
X2 = 0.04
NEED = 6
SEEDS = [str(s) for s in range(411, 419)]   # the judgement seeds (fixed in the design)
LINE = re.compile(r"^\[b5s\] seed (\d+) U (\d+) E \S+ starts (-?\d+) (-?\d+) alone (\S+) shard (\S+) same (\S+) full (\S+)")


def read(path):
    try:
        with open(path) as f:
            for ln in f:
                m = LINE.match(ln)
                if m:
                    v = [float(x) for x in m.groups()[4:]]
                    if all(x == x and 0 < x < 100 for x in v):
                        return dict(alone=v[0], shard=v[1], same=v[2], full=v[3])
    except OSError:
        pass
    return None


def judge(rows_plain, rows_nc, out=print, full=None):
    """rows_*: {seed: dict or None}. Returns 0 = S1 S2 green and NC red."""
    ok = True
    for s, r in rows_plain.items():
        if r is None:
            out(f"[b5-shard] seed {s}: plain log missing or unreadable")
            ok = False
    for s, r in rows_nc.items():
        if r is None:
            out(f"[b5-shard] seed {s}: nczero log missing or unreadable")
            ok = False
    if not ok:
        out("[result] FAIL b5-shard (missing logs)")
        return 1
    s1 = s2 = nc2 = 0
    for s in rows_plain:
        r, n = rows_plain[s], rows_nc[s]
        a = r["shard"] <= r["alone"] - X1
        b = r["shard"] <= r["same"] - X2
        c = n["shard"] <= n["same"] - X2
        s1 += a; s2 += b; nc2 += c
        span = r["alone"] - r["full"]
        eff = (r["alone"] - r["shard"]) / span if span else 0.0
        out(f"[b5-shard] seed {s}: alone {r['alone']:.4f} shard {r['shard']:.4f} ({r['shard'] - r['alone']:+.4f}) "
            f"same {r['same']:.4f} ({r['shard'] - r['same']:+.4f}) full {r['full']:.4f} eff {eff:.2f} "
            f"-> S1 {'ok' if a else 'RED'} S2 {'ok' if b else 'RED'}; nczero shard-same {n['shard'] - n['same']:+.4f}")
    g1, g2, gn = s1 >= NEED, s2 >= NEED, nc2 < NEED
    out(f"[b5-shard] {'PASS' if g1 else 'FAIL'} S1 shard <= alone - {X1} in {s1}/{len(rows_plain)} (need {NEED})")
    out(f"[b5-shard] {'PASS' if g2 else 'FAIL'} S2 shard <= same - {X2} in {s2}/{len(rows_plain)} (need {NEED})")
    out(f"[b5-shard] {'PASS' if gn else 'FAIL'} NC nczero turns S2 red ({nc2}/{len(rows_nc)})")
    good = g1 and g2 and gn
    if full is not None and sorted(rows_plain) != full:
        # test-holes H13 (as b5_step7_check.py): another seed set is a reading, never PASS
        out(f"[result] PARTIAL b5-shard (not the {len(full)} judgement seeds: a reading, not the judgement)")
        return 1
    out(f"[result] {'PASS' if good else 'FAIL'} b5-shard")
    return 0 if good else 1


def self_test():
    def row(a, sh, sa, f):
        return dict(alone=a, shard=sh, same=sa, full=f)
    seeds = list(range(8))
    good = {s: row(3.40, 3.20, 3.38, 3.15) for s in seeds}
    ncr = {s: row(3.40, 3.38, 3.38, 3.15) for s in seeds}
    cases = [
        ("green", good, ncr, 0),
        ("s1-near-pass", {s: row(3.305, 3.20, 3.305, 3.1) for s in seeds}, ncr, 0),
        ("s1-red", {s: (row(3.40, 3.38, 3.50, 3.1) if s < 3 else good[s]) for s in seeds}, ncr, 1),
        ("s2-red", {s: (row(3.40, 3.20, 3.22, 3.1) if s < 3 else good[s]) for s in seeds}, ncr, 1),
        ("s2-five", {s: (row(3.40, 3.20, 3.22, 3.1) if s < 3 else good[s]) for s in seeds[:7]} | {7: good[7]}, ncr, 1),
        ("nc-green", good, good, 1),
        ("missing-plain", good | {3: None}, ncr, 1),
        ("missing-nc", good, ncr | {5: None}, 1),
    ]
    bad = 0
    for name, p, n, want in cases:
        got = judge(p, n, out=lambda *_: None)
        print(f"  {'ok' if got == want else 'BAD'} {name} (rc {got}, want {want})")
        bad += got != want
    for name, sd, want in (("the 8 judgement seeds", SEEDS, 0), ("H13: 7 of them are PARTIAL", SEEDS[:7], 1)):
        got = judge({s: good[0] for s in sd}, {s: ncr[0] for s in sd}, out=lambda *_: None, full=SEEDS)
        print(f"  {'ok' if got == want else 'BAD'} {name} (rc {got}, want {want})")
        bad += got != want
    t = "[b5s] seed 1 U 98304 E 0.500 starts 0 1536 alone 3.4 shard 3.2 same 3.3 full 3.1\n"
    m = LINE.match(t)
    print(f"  {'ok' if m and float(m.group(6)) == 3.2 else 'BAD'} parse")
    bad += not (m and float(m.group(6)) == 3.2)
    m = LINE.match(t.replace("3.2", "nan"))
    print(f"  {'ok' if m and read_line_value_bad(m) else 'BAD'} nan-refused")
    print("self-test", "FAIL" if bad else "PASS")
    return 1 if bad else 0


def read_line_value_bad(m):
    v = [float(x) for x in m.groups()[4:]]
    return not all(x == x and 0 < x < 100 for x in v)


def main():
    a = sys.argv[1:]
    if a and a[0] == "--self-test":
        return self_test()
    if len(a) != 3 or a[0] != "--seeds":
        print("usage: b5_shard_check.py --self-test | --seeds '<s ...>' <out>")
        return 2
    seeds = a[1].split()
    out = a[2]
    plain = {s: read(os.path.join(out, f"plain-{s}.log")) for s in seeds}
    nc = {s: read(os.path.join(out, f"nczero-{s}.log")) for s in seeds}
    return judge(plain, nc, full=SEEDS)


if __name__ == "__main__":
    sys.exit(main())
