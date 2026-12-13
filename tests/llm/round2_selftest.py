#!/usr/bin/env python3
"""round2_selftest.py - the judge round2_check.py against made-up directories
(ROADMAP 0-4 step 2, numeric-rounding-step2.md section 3: "each line red by one
break"). Each case writes logs, runs the judge, and wants its verdict word:

  Z0  a clean set                                  ALL PASS
  Z1  fma S shifted +0.02 at every seed            RED (R2a)
  Z2  one fm M seed off by more than the seed range, mean small   RED (R2b)
  Z3  off2 (the second shipped run of S seed 1) one digit off      RED (R2c)
  Z4  nc equal to off                              RED (NC)
  Z5  an arm missing                               RED (ALL-ARMS)
  Z6  a head naming another build                  RED (ALL-ARMS)
  Z7  the text's sha256 not the fixed one          RED (TEXT)
  Z8  fma M shifted +0.02 on one seed of four, the others 0 (mean 0.005)
      but noise makes |mean| < 2 SE under an R2a red elsewhere: a red
      R2a whose mean is inside 2 SE prints UNDECIDED (R2a)
  Z9  a point line missing in one arm              RED (ALL-ARMS)
Exit 0 when every case gets its word; prints "[round2-self] N/N PASS".
"""
import os
import random
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
JUDGE = os.path.join(HERE, "round2_check.py")
SHA = "33a33d7bb3840c9bceae51abfe65a931d407510caae38d264525127de0d59cea"
PTS = [49152, 98304, 196608]
SEEDS = {"S": list(range(1, 9)), "M": list(range(1, 5))}
TIER = {"S": 0, "M": 1}
LR = {"off": "0.001", "fma": "0.001", "fm": "0.001", "nc": "0.0005"}


def base(tier, seed, p):
    rnd = random.Random(TIER[tier] * 1000 + seed * 10 + p)
    start = {"S": 3.10, "M": 3.30}[tier] - 0.25 * p
    return start + rnd.uniform(-0.03, 0.03)


def write_set(d, mod=None):
    """mod(build, tier, seed, p, v) -> v or None (drop the line)"""
    os.makedirs(d, exist_ok=True)
    with open(os.path.join(d, "text.sha256"), "w") as f:
        f.write(SHA + "  train.txt\n")
    arms = [(b, t, s) for b in ("off", "fma", "fm", "nc") for t in ("S", "M") for s in SEEDS[t]]
    arms.append(("off2", "S", 1))
    for b, t, s in arms:
        name = "off" if b == "off2" else b
        lines = ["[r2] arm build=%s tier=%s seed=%d lr=%s held_windows=331" % (name, t, s, LR[name])]
        for i, u in enumerate(PTS):
            v = base(t, s, i)
            rnd = random.Random("%s-%s-%d-%d" % (b, t, s, i))
            if name in ("fma", "fm"):
                v += rnd.uniform(-0.004, 0.004)
            if name == "nc":
                v += 0.05
            if mod:
                v = mod(b, t, s, i, v)
                if v is None:
                    continue
            lines.append("[r2] point U=%d k=%d bpb=%.6f wins=331 skipped=0" % (u, u // 32, v))
        lines.append("[r2] done")
        with open(os.path.join(d, "%s-%d-%d.log" % (b, TIER[t], s)), "w") as f:
            f.write("\n".join(lines) + "\n")


def run(d):
    r = subprocess.run([sys.executable, JUDGE, d], capture_output=True, text=True)
    out = r.stdout.strip().splitlines()
    return (out[-1] if out else "(no output)"), r.returncode


def main():
    cases = []

    def case(name, want, mod=None, post=None):
        d = tempfile.mkdtemp(prefix="r2self-")
        write_set(d, mod)
        if post:
            post(d)
        last, rc = run(d)
        ok = want in last and ((want == "ALL PASS") == (rc == 0))
        cases.append(ok)
        print("[round2-self] %s %s: want %r, got %r rc=%d" % (name, "PASS" if ok else "FAIL", want, last, rc))

    case("Z0", "ALL PASS")
    case("Z1", "RED (R2a)", lambda b, t, s, i, v: v + 0.02 if (b == "fma" and t == "S") else v)
    case("Z2", "RED (R2b)", lambda b, t, s, i, v: v + (0.09 if s == 1 else -0.03) if (b == "fm" and t == "M" and i == 2) else v)
    case("Z3", "RED (R2c)", lambda b, t, s, i, v: v + 0.000001 if (b == "off2" and i == 1) else v)
    case("Z4", "RED (NC)", lambda b, t, s, i, v: base(t, s, i) if b == "nc" else v)

    def drop_arm(d):
        os.remove(os.path.join(d, "fm-1-3.log"))
    case("Z5", "RED (ALL-ARMS)", post=drop_arm)

    def wrong_head(d):
        p = os.path.join(d, "fma-0-2.log")
        s = open(p).read().replace("build=fma", "build=off")
        open(p, "w").write(s)
    case("Z6", "RED (ALL-ARMS)", post=wrong_head)

    def wrong_sha(d):
        with open(os.path.join(d, "text.sha256"), "w") as f:
            f.write("0" * 64 + "  train.txt\n")
    case("Z7", "RED (TEXT)", post=wrong_sha)
    # Z8: at M's last point the shipped seeds span 0.06 and fma's d are +0.04, -0.015,
    # -0.01, +0.031: mean 0.0115 > 0.01 (R2a red), 2 SE 0.028 (undecided), max |d| 0.04 (R2b ok)
    offa = {1: -0.03, 2: 0.03, 3: 0.0, 4: 0.01}
    shifts = {1: 0.04, 2: -0.015, 3: -0.01, 4: 0.031}

    def z8(b, t, s, i, v):
        if t != "M" or i != 2:
            return v
        if b == "off":
            return base(t, s, i) + offa[s]
        if b == "fma":
            return base(t, s, i) + offa[s] + shifts[s]
        return v
    case("Z8", "UNDECIDED (R2a)", z8)
    case("Z9", "RED (ALL-ARMS)", lambda b, t, s, i, v: None if (b == "fm" and t == "S" and s == 5 and i == 1) else v)

    n = sum(cases)
    print("[round2-self] %d/%d PASS" % (n, len(cases)))
    return 0 if n == len(cases) else 1


if __name__ == "__main__":
    sys.exit(main())
