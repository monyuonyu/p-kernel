#!/usr/bin/env python3
"""round2_check.py - the judge of [round2] (ROADMAP 0-4 step 2). Lines fixed
before any run in docs/architecture/30-module/research/numeric-rounding-step2.md
section 3 (do not move them after seeing numbers):

  TEXT      <dir>/text.sha256 names the fixed text (the audit-275 note 2)
  ALL-ARMS  builds off, fma, fm, nc x tier S seeds 1-8 and tier M seeds 1-4,
            plus off2-0-1 (the shipped S seed 1 again): each log's head names
            its build, tier and seed, and the 3 points (48/96/192 KB) with
            331 windows, 0 skipped, and "done"
  R2c       off2-0-1's point lines are the same bytes as off-0-1's
  R2a       for fma and fm, every tier and point: |mean d| <= 0.01, d = the
            build's bpb - off's bpb of the same seed (paired)
  R2b       for fma and fm, every tier and point: max |d| <= off's seed range
            (max - min over the seeds) at that point
  NC        the R2a test applied to nc (half the rate) is red
Readings: mean d +- 2 standard errors per (build, tier, point). Audit-275
note 1: when R2a is the only red and every R2a breach has |mean| < 2 SE, the
verdict is UNDECIDED (R2a) (the line is not moved; four M seeds may not
separate a bias from the spread).

  round2_check.py <dir>    exit 0 ALL PASS, 1 RED, 3 UNDECIDED
Logs are <build>-<tier 0|1>-<seed>.log (run_round2.sh).
"""
import math
import os
import re
import sys

TEXT_SHA = "33a33d7bb3840c9bceae51abfe65a931d407510caae38d264525127de0d59cea"
PTS = [49152, 98304, 196608]
SEEDS = {0: list(range(1, 9)), 1: list(range(1, 5))}
TNAME = {0: "S", 1: "M"}
BUILDS = ("off", "fma", "fm", "nc")
LINE_A = 0.01
HEAD = re.compile(r"^\[r2\] arm build=(\S+) tier=(\S) seed=(\d+) lr=\S+ held_windows=331$")
POINT = re.compile(r"^\[r2\] point U=(\d+) k=\d+ bpb=([0-9.]+) wins=331 skipped=0$")


def read_arm(path, build, tier, seed, why):
    if not os.path.exists(path):
        why.append("missing %s" % os.path.basename(path))
        return None, None
    lines = [l.rstrip("\n") for l in open(path, errors="replace")]
    m = HEAD.match(lines[0]) if lines else None
    if not m or m.group(1) != build or m.group(2) != TNAME[tier] or int(m.group(3)) != seed:
        why.append("%s: head %r" % (os.path.basename(path), lines[0] if lines else ""))
        return None, None
    pts, raw = {}, []
    for l in lines:
        p = POINT.match(l)
        if p:
            pts[int(p.group(1))] = float(p.group(2))
            raw.append(l)
    if sorted(pts) != PTS or "[r2] done" not in lines:
        why.append("%s: points %s, done %s" % (os.path.basename(path), sorted(pts), "[r2] done" in lines))
        return None, None
    return pts, raw


def stats(ds):
    n = len(ds)
    mean = sum(ds) / n
    sd = math.sqrt(sum((x - mean) ** 2 for x in ds) / (n - 1)) if n > 1 else 0.0
    return mean, 2.0 * sd / math.sqrt(n)


def r2a(arms, build, out, tag):
    """the R2a breaches of a build against off: list of (tier, U, mean, 2se)"""
    bad = []
    for t in (0, 1):
        for u in PTS:
            ds = [arms[(build, t, s)][u] - arms[("off", t, s)][u] for s in SEEDS[t]]
            mean, se2 = stats(ds)
            out.append("[round2] %s %s %s U=%d: mean d %+.4f +- %.4f (2 SE), max |d| %.4f" %
                       (tag, build, TNAME[t], u, mean, se2, max(abs(x) for x in ds)))
            if abs(mean) > LINE_A:
                bad.append((t, u, mean, se2))
    return bad


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    d = sys.argv[1]
    reds, out, why = [], [], []
    try:
        sha = open(os.path.join(d, "text.sha256")).read().split()[0]
    except (OSError, IndexError):
        sha = ""
    if sha != TEXT_SHA:
        reds.append("TEXT")
        out.append("[round2] RED TEXT the text's sha256 is %r, not the fixed one" % sha[:16])

    arms, raws = {}, {}
    for b in BUILDS:
        for t in (0, 1):
            for s in SEEDS[t]:
                pts, raw = read_arm(os.path.join(d, "%s-%d-%d.log" % (b, t, s)), b, t, s, why)
                if pts is not None:
                    arms[(b, t, s)] = pts
                    raws[(b, t, s)] = raw
    pts2, raw2 = read_arm(os.path.join(d, "off2-0-1.log"), "off", 0, 1, why)
    if why:
        reds.append("ALL-ARMS")
        out.append("[round2] RED ALL-ARMS " + "; ".join(why[:6]))
        for l in out:
            print(l)
        print("[round2] RED (%s)" % " ".join(reds))
        return 1
    out.append("[round2] PASS ALL-ARMS 4 builds x (S 8 + M 4 seeds) and off2, 3 points each")

    if raw2 == raws[("off", 0, 1)]:
        out.append("[round2] PASS R2c the shipped S seed 1 twice: the same point lines")
    else:
        reds.append("R2c")
        out.append("[round2] RED R2c the shipped S seed 1 twice differ")

    a_bad = []
    for b in ("fma", "fm"):
        bb = r2a(arms, b, out, "R2a")
        a_bad += [(b,) + x for x in bb]
    if a_bad:
        reds.append("R2a")
        for b, t, u, mean, se2 in a_bad:
            out.append("[round2] RED R2a %s %s U=%d |mean d| %.4f > %.2f (2 SE %.4f)" % (b, TNAME[t], u, abs(mean), LINE_A, se2))
    else:
        out.append("[round2] PASS R2a every |mean d| <= %.2f" % LINE_A)

    b_bad = []
    for b in ("fma", "fm"):
        for t in (0, 1):
            for u in PTS:
                offs = [arms[("off", t, s)][u] for s in SEEDS[t]]
                rng = max(offs) - min(offs)
                mx = max(abs(arms[(b, t, s)][u] - arms[("off", t, s)][u]) for s in SEEDS[t])
                if mx > rng:
                    b_bad.append((b, t, u, mx, rng))
    if b_bad:
        reds.append("R2b")
        for b, t, u, mx, rng in b_bad:
            out.append("[round2] RED R2b %s %s U=%d max |d| %.4f > seed range %.4f" % (b, TNAME[t], u, mx, rng))
    else:
        out.append("[round2] PASS R2b every max |d| within the shipped seed range")

    nc_bad = r2a(arms, "nc", out, "NC")
    if nc_bad:
        out.append("[round2] PASS NC half the rate is R2a red (%d of 6 points)" % len(nc_bad))
    else:
        reds.append("NC")
        out.append("[round2] RED NC half the rate is not R2a red: the 0.01 line has no tooth")

    for l in out:
        print(l)
    if not reds:
        print("[round2] ALL PASS")
        return 0
    if reds == ["R2a"] and all(abs(m) < se2 for _, _, _, m, se2 in a_bad):
        print("[round2] UNDECIDED (R2a)")
        return 3
    print("[round2] RED (%s)" % " ".join(reds))
    return 1


if __name__ == "__main__":
    sys.exit(main())
