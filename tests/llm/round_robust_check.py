#!/usr/bin/env python3
"""round_robust_check.py - the judge of [round-robust] (ROADMAP 0-4 R1,
docs/architecture/30-module/research/numeric-rounding.md section 3).

The same student training (b2_curve_test: D=3072, kmax 1536) built four
ways: the shipped build twice (-O1 -ffp-contract=off), FMA (-O2
-ffp-contract=fast -mfma), fast-math (-O2 -ffast-math -mfma), and the
negative control NC (shipped flags with -DST_LR=5e-4f, a real difference,
not rounding). The lines were fixed in the design before the code:

  POINTS  every arm printed the five points k = 96 192 384 768 1536
  FMA     the FMA and fast-math binaries hold fused multiply-adds
          (vfmadd > 0; at -O1 there were none and the arm tested nothing)
  R1a     at every point |shipped - FMA| <= 0.02 and |shipped - fast| <= 0.02
  R1b     the two shipped runs wrote the same log, byte for byte
  NC      the NC arm is red on the R1a line at some point (else 0.02 has
          no teeth)

  round_robust_check.py <dir>      exit 0 = all pass
  round_robust_check.py --self-test

<dir> holds, per tier T (0 = S, 1 = M) and seed N, the logs
off1-T-N.log off2-T-N.log fma-T-N.log fm-T-N.log nc-T-N.log, and the file
vfmadd.txt with the lines "fma <count>" and "fm <count>".
"""
import os
import re
import sys
import tempfile

LINE = 0.02
KS = (96, 192, 384, 768, 1536)
TIERS = (0, 1)
SEEDS = (1, 2)
ARMS = ("off1", "off2", "fma", "fm", "nc")
PT = re.compile(r"^\[b2\] point k=(\d+) bpb=([0-9.]+) ")


def points(path):
    try:
        with open(path, "rb") as f:
            text = f.read().decode("utf-8", "replace")
    except OSError:
        return None
    got = {}
    for ln in text.splitlines():
        m = PT.match(ln.strip())
        if m:
            got[int(m.group(1))] = float(m.group(2))
    return got


def raw(path):
    try:
        with open(path, "rb") as f:
            return f.read()
    except OSError:
        return None


def judge(d, out=print):
    red = []
    pts = {}
    miss = []
    for t in TIERS:
        for s in SEEDS:
            for a in ARMS:
                p = points(os.path.join(d, "%s-%d-%d.log" % (a, t, s)))
                pts[(a, t, s)] = p
                if p is None or any(k not in p for k in KS):
                    miss.append("%s-%d-%d" % (a, t, s))
    if miss:
        out("[round] FAIL POINTS missing or short: %s" % " ".join(miss))
        red.append("POINTS")
    else:
        out("[round] PASS POINTS 20 arms, 5 points each")
    vf = {}
    try:
        with open(os.path.join(d, "vfmadd.txt")) as f:
            for ln in f:
                w = ln.split()
                if len(w) == 2 and w[1].isdigit():
                    vf[w[0]] = int(w[1])
    except OSError:
        pass
    if vf.get("fma", 0) > 0 and vf.get("fm", 0) > 0:
        out("[round] PASS FMA vfmadd fma=%d fast=%d" % (vf["fma"], vf["fm"]))
    else:
        out("[round] FAIL FMA the other-rounding builds hold no fused multiply-add (%s)" % vf)
        red.append("FMA")
    if "POINTS" in red:
        out("[round] RED (%s)" % " ".join(red))
        return 1
    worst = 0.0
    bad = []
    for t in TIERS:
        for s in SEEDS:
            o = pts[("off1", t, s)]
            row = []
            for a in ("fma", "fm"):
                for k in KS:
                    dv = pts[(a, t, s)][k] - o[k]
                    worst = max(worst, abs(dv))
                    if abs(dv) > LINE + 1e-9:
                        bad.append("%s tier %d seed %d k=%d %+.4f" % (a, t, s, k, dv))
                row.append("%s %+.4f" % (a, pts[(a, t, s)][1536] - o[1536]))
            out("[round] tier %d seed %d at 1536: shipped %.4f, %s" % (t, s, o[1536], ", ".join(row)))
    if bad:
        out("[round] FAIL R1a %d point(s) over %.2f: %s" % (len(bad), LINE, "; ".join(bad)))
        red.append("R1a")
    else:
        out("[round] PASS R1a every point within %.2f bpb (largest %.4f)" % (LINE, worst))
    diff = []
    for t in TIERS:
        for s in SEEDS:
            a = raw(os.path.join(d, "off1-%d-%d.log" % (t, s)))
            b = raw(os.path.join(d, "off2-%d-%d.log" % (t, s)))
            if a is None or a != b:
                diff.append("tier %d seed %d" % (t, s))
    if diff:
        out("[round] FAIL R1b the two shipped runs differ: %s" % ", ".join(diff))
        red.append("R1b")
    else:
        out("[round] PASS R1b the two shipped runs are the same, byte for byte")
    nc = 0.0
    for t in TIERS:
        for s in SEEDS:
            for k in KS:
                nc = max(nc, abs(pts[("nc", t, s)][k] - pts[("off1", t, s)][k]))
    if nc > LINE + 1e-9:
        out("[round] PASS NC half the rate is red on the R1a line (largest %.4f)" % nc)
    else:
        out("[round] FAIL NC half the rate stays within %.2f (largest %.4f): the line has no teeth" % (LINE, nc))
        red.append("NC")
    if red:
        out("[round] RED (%s)" % " ".join(red))
        return 1
    out("[round] ALL PASS")
    return 0


def self_test():
    """fixtures: a green set, then one break per line; each must turn its line red"""
    def write(d, shift=None, nc_shift=0.05, off2_same=True, vf=(74, 82), drop=None):
        base = {0: 4.0, 1: 3.8}
        for t in TIERS:
            for s in SEEDS:
                for a in ARMS:
                    if drop == (a, t, s):
                        continue
                    lines = ["[b2] arm tier=%d D=3072 seed=%d" % (t, s)]
                    for i, k in enumerate(KS):
                        v = base[t] - 0.1 * i
                        if a in ("fma", "fm"):
                            v += 0.001
                            if shift and shift[0] == a and k == shift[1]:
                                v += shift[2]
                        if a == "nc":
                            v += nc_shift
                        lines.append("[b2] point k=%d bpb=%.4f wins=331 skipped=0" % (k, v))
                    if a == "off2" and not off2_same:
                        lines.append("[b2] extra")
                    lines.append("[b2] done")
                    with open(os.path.join(d, "%s-%d-%d.log" % (a, t, s)), "w") as f:
                        f.write("\n".join(lines) + "\n")
        with open(os.path.join(d, "vfmadd.txt"), "w") as f:
            f.write("fma %d\nfm %d\n" % vf)

    cases = [
        ("green", {}, 0, None),
        ("R1a over the line at k=768", {"shift": ("fma", 768, 0.025)}, 1, "R1a"),
        ("R1a just at the line is green", {"shift": ("fm", 1536, 0.019)}, 0, None),
        ("R1b the two shipped logs differ", {"off2_same": False}, 1, "R1b"),
        ("NC within the line", {"nc_shift": 0.01}, 1, "NC"),
        ("FMA arm without vfmadd", {"vf": (0, 82)}, 1, "FMA"),
        ("POINTS an arm missing", {"drop": ("fm", 1, 2)}, 1, "POINTS"),
    ]
    ok = True
    for name, kw, want_rc, want_red in cases:
        with tempfile.TemporaryDirectory() as d:
            write(d, **kw)
            lines = []
            rc = judge(d, out=lines.append)
            last = lines[-1] if lines else ""
            good = rc == want_rc and (want_red is None or want_red in last)
            print("[round-self] %s %s (rc %d, %s)" % ("PASS" if good else "FAIL", name, rc, last))
            ok = ok and good
    with tempfile.TemporaryDirectory() as d:
        lines = []
        rc = judge(d, out=lines.append)
        good = rc == 1
        print("[round-self] %s an empty dir is red (rc %d)" % ("PASS" if good else "FAIL", rc))
        ok = ok and good
    print("[round-self] %s" % ("ALL PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    if len(sys.argv) == 2 and sys.argv[1] == "--self-test":
        sys.exit(self_test())
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(2)
    sys.exit(judge(sys.argv[1]))
