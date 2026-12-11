#!/usr/bin/env python3
"""b6_curve_check.py - the judge of [b6-data] (ROADMAP B6, first step).

Reads the per-arm logs of the B6 runs (M or S trained on up to 6 MB of unique
text, evaluated at U = 1.5, 3 and 6 MB) and applies the lines fixed before any
run in docs/architecture/30-module/research/b6-entry.md section 3:

  ALL-ARMS  every arm asked for printed every U, its head names its tier, seed
            and mode, and it printed "done"
  G1        every point predicts every held window (331, skipped 0)
  E1        (M still learns) both M seeds: bpb(6 MB) - bpb(1.5 MB) <= -0.10
  E2        (the size gap opens) both seeds: (M-S)(6 MB) <= (M-S)(1.5 MB) - 0.03
  NC1       (negative control) M-freeze, which stops learning after 1.5 MB,
            fails the E1 line (its gain is > -0.10)
  ST        (step 2, research/b6-step2.md: still learning) no plain arm gets
            worse than its previous point by more than 0.02. When ST is red, E1
            and E2 print their numbers but are not judged ("not measured")

M-rep4 is optional since step 2 (a reading; run it with B6_ARMS). When its log
is there it must be complete. Every head names the arm's lr (old heads without
lr= read as 3e-3, the step 1 rate); since step 3 the arms of one tier share one lr
(M and S may differ).

Step 3 (research/b6-step3.md section 3): M at 5e-4 against S from the step 2 copy.

  --s-from <dir>  S-1 and S-2 come from <dir>, and must be the step 2 files
                  (sha256 fixed below; else ALL-ARMS is red). The M arms come from
                  the first dir.
  --replay <dir>  <dir>/S-1.log is S-1 trained again at 1e-3.
  DET       (with --s-from) every [b6] line of the replayed S-1 equals the copy's.
            Red when --replay is missing: across runs nothing else says the code
            and the text are the same
  H3        (with --s-from) both seeds: M(1.5 MB) < S(1.5 MB)

The baseline is each arm's own 1.5 MB point in the same run (not B3's numbers).
Readings (not gates): M-rep4 (the first 1.5 MB four times) against unique 6 MB,
and whether only gen_held drops; with --s-from also M at this lr against M in the
copy, the two M seeds at 1.5 MB, and M-1 against M-freeze at 1.5 MB (the same
seed and text: a check of the M path within the run).

  b6_curve_check.py <dir with <arm>.log>                       exit 0 = ALL PASS
  b6_curve_check.py <M dir> --s-from <dir> --replay <dir>      (step 3)
"""
import hashlib
import os
import re
import sys

US = [1572864, 3145728, 6291456]
E1_LINE = -0.10
E2_MARGIN = 0.03
HELD_WINDOWS = 331
ST_LINE = 0.02
OLD_LR = 3e-3

PT = re.compile(r"^\[b6\] point U=(\d+) k=(\d+) bpb=([0-9.]+) held_a=([0-9.]+) held_b=([0-9.]+) "
                r"gen=([0-9.]+) wins=(\d+) skipped=(\d+)$")
HD = re.compile(r"^\[b6\] arm tier=([SM]) seed=(\d+) mode=(plain|rep4|freeze) held64=(-?\d+) "
                r"held_windows=(\d+)(?: lr=([0-9.eE+-]+))?$")

# tests/llm/b6_fixtures/step2-lr1e-3 (the step 2 runs, lr 1e-3); --s-from must hand in these
S_FROM_SHA = {
    "S-1": "8c18035ad2e6d86639638461bda39f18f583a9689f165fc4de37a24424ccc983",
    "S-2": "d4605356cae44c71d0c1925cf3730fc8677401c1c6e11e93ee1429e177059725",
}

OPTIONAL = ("M-rep4",)
PLAIN = ("M-1", "M-2", "S-1", "S-2")

# arm name -> (tier, seed, mode)
ARMS = {
    "M-1": ("M", "1", "plain"), "M-2": ("M", "2", "plain"),
    "S-1": ("S", "1", "plain"), "S-2": ("S", "2", "plain"),
    "M-rep4": ("M", "1", "rep4"), "M-freeze": ("M", "1", "freeze"),
}

fails = []


def item(ok, gid, what):
    print("[b6-data] %s %s %s" % ("PASS" if ok else "FAIL", gid, what))
    if not ok:
        fails.append(gid)


def read_arm(path):
    if not os.path.exists(path):
        return None
    arm = {"pts": {}, "done": False, "head": None}
    with open(path, errors="replace") as f:
        for line in f:
            line = line.rstrip("\n")
            m = HD.match(line)
            if m:
                arm["head"] = m.groups()
            m = PT.match(line)
            if m:
                g = m.groups()
                arm["pts"][int(g[0])] = {"bpb": float(g[2]), "gen": float(g[5]),
                                         "wins": int(g[6]), "skip": int(g[7])}
            if line == "[b6] done":
                arm["done"] = True
    return arm


def bpb(arms, name, u, key="bpb"):
    a = arms.get(name)
    return a["pts"][u][key] if a and u in a["pts"] else None


def gain(arms, name, key="bpb"):
    lo, hi = bpb(arms, name, US[0], key), bpb(arms, name, US[-1], key)
    return None if lo is None or hi is None else hi - lo


def parse_args(argv):
    """-> (dir, s_from, replay) or None."""
    pos, opt = [], {}
    i = 0
    while i < len(argv):
        if argv[i] in ("--s-from", "--replay"):
            if i + 1 >= len(argv) or argv[i] in opt:
                return None
            opt[argv[i]] = argv[i + 1]
            i += 2
        else:
            pos.append(argv[i])
            i += 1
    if len(pos) != 1 or ("--replay" in opt and "--s-from" not in opt):
        return None
    return pos[0], opt.get("--s-from"), opt.get("--replay")


def sha256(path):
    if not os.path.exists(path):
        return None
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def b6_lines(path):
    if not os.path.exists(path):
        return None
    with open(path, errors="replace") as f:
        return [ln.rstrip("\n") for ln in f if ln.startswith("[b6] ")]


def main():
    args = parse_args(sys.argv[1:])
    if args is None:
        print(__doc__)
        return 2
    d, s_from, replay = args
    arms = {n: read_arm(os.path.join(s_from if s_from and ARMS[n][0] == "S" else d, n + ".log"))
            for n in ARMS}

    complete = True
    if s_from:
        print("[b6-data] step 3: M arms from %s, S arms from %s" % (d, s_from))
        for n, want in S_FROM_SHA.items():
            got = sha256(os.path.join(s_from, n + ".log"))
            if got != want:
                print("[b6-data] --s-from %s.log is not the step 2 file (sha256 %s, want %s)" % (
                    n, got, want[:16]))
                complete = False
    lrs = {}
    for n, (tier, seed, mode) in ARMS.items():
        a = arms[n]
        if a is None and n in OPTIONAL:
            print("[b6-data] arm %s not run (optional reading)" % n)
            continue
        if a is not None and a["head"] is not None:
            lrs[n] = float(a["head"][5]) if a["head"][5] is not None else OLD_LR
        ok = (a is not None and a["done"] and a["head"] is not None and sorted(a["pts"]) == US
              and a["head"][:3] == (tier, seed, mode))
        if not ok:
            print("[b6-data] arm %s incomplete (%s)" % (n, "no log" if a is None else
                  "points %s, done %s, head %s" % (sorted(a["pts"]), a["done"], a["head"])))
            complete = False
    print("[b6-data] lr per arm: %s" % " ".join("%s=%g" % (n, v) for n, v in lrs.items()))
    for tier in ("M", "S"):
        if len(set(v for n, v in lrs.items() if ARMS[n][0] == tier)) > 1:
            print("[b6-data] the %s arms were trained at different lr" % tier)
            complete = False
    item(complete, "ALL-ARMS", "every arm asked for printed every U and finished, at one lr per tier")

    print("[b6-data] table: bpb on b1_held / gen_held")
    print("[b6-data] arm        " + " ".join("U=%-9d" % u for u in US))
    for n in ARMS:
        a = arms[n]
        if a is None:
            continue
        print("[b6-data] %-10s %s" % (n, " ".join(
            ("%.4f/%.4f" % (a["pts"][u]["bpb"], a["pts"][u]["gen"])) if u in a["pts"] else "-          "
            for u in US)))

    g1 = complete
    for n in ARMS:
        a = arms[n]
        if a is None:
            continue
        hw = int(a["head"][4]) if a["head"] else 0
        if hw != HELD_WINDOWS:
            g1 = False
        for p in a["pts"].values():
            if p["skip"] != 0 or p["wins"] != hw:
                g1 = False
    item(g1, "G1", "every point predicts every held window (%d, skipped 0)" % HELD_WINDOWS)

    st = True
    for n in PLAIN:
        a = arms[n]
        if a is None:
            st = False
            continue
        for u0, u1 in zip(US, US[1:]):
            if u0 in a["pts"] and u1 in a["pts"]:
                d = a["pts"][u1]["bpb"] - a["pts"][u0]["bpb"]
                if d > ST_LINE:
                    st = False
                    print("[b6-data] ST %s gets worse from U=%d to U=%d by %+.4f (line %.2f)" % (n, u0, u1, d, ST_LINE))
            else:
                st = False
    item(st, "ST", "no plain arm gets worse than its previous point by more than %.2f" % ST_LINE)
    judge = item if st else not_judged

    gs = [gain(arms, "M-" + s) for s in ("1", "2")]
    print("[b6-data] E1 M gain 1.5 MB -> 6 MB: seed 1 %s seed 2 %s (line <= %.2f)" % (
        fmt(gs[0]), fmt(gs[1]), E1_LINE))
    judge(None not in gs and all(g <= E1_LINE for g in gs), "E1", "both M seeds gain at least %.2f" % -E1_LINE)

    e2 = True
    for s in ("1", "2"):
        m0, m1 = bpb(arms, "M-" + s, US[0]), bpb(arms, "M-" + s, US[-1])
        s0, s1 = bpb(arms, "S-" + s, US[0]), bpb(arms, "S-" + s, US[-1])
        if None in (m0, m1, s0, s1):
            e2 = False
            print("[b6-data] E2 seed %s not measured" % s)
            continue
        print("[b6-data] E2 seed %s: M-S at 1.5 MB %+.4f, at 6 MB %+.4f (line <= %+.4f)" % (
            s, m0 - s0, m1 - s1, m0 - s0 - E2_MARGIN))
        if not (m1 - s1 <= (m0 - s0) - E2_MARGIN):
            e2 = False
    judge(e2, "E2", "both seeds: the M-S gap opens by at least %.2f" % E2_MARGIN)

    gf = gain(arms, "M-freeze")
    print("[b6-data] NC1 M-freeze gain %s (must fail the E1 line)" % fmt(gf))
    item(gf is not None and arms["M-freeze"]["head"] is not None and arms["M-freeze"]["head"][2] == "freeze"
         and gf > E1_LINE, "NC1", "M-freeze does not pass E1")

    if s_from:
        want = b6_lines(os.path.join(s_from, "S-1.log"))
        got = b6_lines(os.path.join(replay, "S-1.log")) if replay else None
        if got is None:
            print("[b6-data] DET no replayed S-1 (--replay <dir>/S-1.log)")
        elif got != want:
            diff = [i for i in range(max(len(got), len(want)))
                    if i >= len(got) or i >= len(want) or got[i] != want[i]]
            print("[b6-data] DET the replayed S-1 differs from the copy in %d of %d [b6] lines, first:" % (
                len(diff), len(want)))
            print("[b6-data]   copy   %s" % (want[diff[0]] if diff[0] < len(want) else "-"))
            print("[b6-data]   replay %s" % (got[diff[0]] if diff[0] < len(got) else "-"))
        else:
            print("[b6-data] DET the replayed S-1 equals the copy in all %d [b6] lines" % len(want))
        item(got is not None and want is not None and got == want and "[b6] done" in got, "DET",
             "S-1 trained again equals the step 2 copy, every digit")

        h3 = True
        for s in ("1", "2"):
            m0, s0 = bpb(arms, "M-" + s, US[0]), bpb(arms, "S-" + s, US[0])
            if None in (m0, s0):
                h3 = False
                print("[b6-data] H3 seed %s not measured" % s)
                continue
            print("[b6-data] H3 seed %s: M %.4f, S %.4f at 1.5 MB (M must be lower; %+.4f)" % (s, m0, s0, m0 - s0))
            if not m0 < s0:
                h3 = False
        item(h3, "H3", "both seeds: M is below S at 1.5 MB")

    readings(arms)
    if s_from:
        readings3(arms, s_from)
    print("[b6-data] %s" % ("ALL PASS" if not fails else "RED (" + " ".join(fails) + ")"))
    return 1 if fails else 0


def not_judged(ok, gid, what):
    print("[b6-data] NOT-MEASURED %s %s (would be %s; ST is red, the curves do not settle)" % (
        gid, what, "PASS" if ok else "FAIL"))


def fmt(x):
    return "-" if x is None else "%+.4f" % x


def readings(arms):
    print("[b6-data] readings (not gates)")
    r, p = bpb(arms, "M-rep4", US[-1]), bpb(arms, "M-1", US[-1])
    if r is not None and p is not None:
        print("[b6-data] read REP4 (1.5 MB four times) vs unique 6 MB, M seed 1: %.4f vs %.4f (%+.4f)" % (r, p, r - p))
    for n in ("M-1", "M-2", "S-1", "S-2"):
        h, g = gain(arms, n), gain(arms, n, "gen")
        if h is not None and g is not None:
            print("[b6-data] read %s: b1_held %+.4f, gen_held %+.4f from 1.5 MB%s" % (
                n, h, g, " (only gen_held drops: learned the teacher's habits)" if g < -0.05 and h > -0.02 else ""))


def readings3(arms, s_from):
    for s in ("1", "2"):
        old = read_arm(os.path.join(s_from, "M-%s.log" % s))
        a = arms.get("M-" + s)
        if old is None or a is None:
            continue
        print("[b6-data] read M-%s this lr minus the copy's: %s" % (s, " ".join(
            ("U=%d %+.4f" % (u, a["pts"][u]["bpb"] - old["pts"][u]["bpb"])) if u in a["pts"] and u in old["pts"]
            else "U=%d -" % u for u in US)))
    m1, m2 = bpb(arms, "M-1", US[0]), bpb(arms, "M-2", US[0])
    if m1 is not None and m2 is not None:
        print("[b6-data] read the two M seeds at 1.5 MB: %.4f and %.4f (%+.4f)" % (m1, m2, m2 - m1))
    a, f = arms.get("M-1"), arms.get("M-freeze")
    if a and f and US[0] in a["pts"] and US[0] in f["pts"]:
        same = a["pts"][US[0]] == f["pts"][US[0]]
        print("[b6-data] read M-1 and M-freeze at 1.5 MB (same seed and text): %s" % (
            "the same" if same else "DIFFERENT %s vs %s" % (a["pts"][US[0]], f["pts"][US[0]])))


if __name__ == "__main__":
    sys.exit(main())
