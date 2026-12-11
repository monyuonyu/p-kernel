#!/usr/bin/env python3
"""b6_pair_check.py - the judge of [b6-pair] (ROADMAP B6, step 4).

Two M nodes (lr 5e-4) learn and merge every K steps (st_round_merge, the plain
average, Adam restarted). The lines were fixed before any run in
docs/architecture/30-module/research/b6-step4.md section 3:

  ALL-ARMS  shard-1/2 and same-1/2 printed both points (0.75 and 1.5 MB a node),
            "done", lr 5e-4, the merge count k/K at each point; shard's head says
            starts=0,W/2 and build=plain, same's starts=0,0 and build=nc_zero
            (the tool built with -DB5S_NC_ZERO)
  G1        every point predicts every held window (331, skipped 0)
  COPY      the copy (b6_fixtures/step3-m5e-4) is the step 3 file (sha256 below)
  DET-P     the pair tool alone (one node, no merge, mode solo) prints the same
            [b6] point lines as b6_curve_test's M-1 at the B6_SMOKE points: the
            reason the copy's alone and full may be compared with this run
  W1        both seeds: shard <= alone - 0.03 at 1.5 MB a node (alone = the
            copy's M-k at 1.5 MB: one node, the same steps)
  W2        both seeds: shard <= same - 0.02 at 1.5 MB a node
  NC        W2 with the same arm handed in as shard is red on both seeds
Readings (not gates): shard - full (full = the copy's M-k at 3 MB: one node,
both nodes' steps and text) and the share of the ideal gain, gen_held, the
0.75 MB points, same - alone (the merge and Adam restart on one text), the two
seeds' range of same.

Values are compared in ten-thousandths (the logs print 4 digits).

  b6_pair_check.py <dir> --copy <dir> [--smoke]        exit 0 = ALL PASS
  <dir> holds shard-1.log shard-2.log same-1.log same-2.log detp-pair.log
  detp-curve.log. --smoke: the B6_SMOKE sizes (1/512); W1, W2 and NC are not
  judged and the last line is SMOKE PASS.
"""
import hashlib
import os
import re
import sys

LR = 0.0005
HELD_WINDOWS = 331
W1_LINE = 300   # 0.03
W2_LINE = 200   # 0.02
CERT = {"pts": [786432, 1572864], "K": 1536, "windows": 98304}
SMOKE = {"pts": [1536, 3072], "K": 3, "windows": 192}
COPY_SHA = {
    "M-1": "9a498ae0ad5559a8a3ffbff87ad05f6f22220544ba716859093ae0512fcfdaf2",
    "M-2": "0b917595ee0576b8e52d6533574cf9818b6f8ad2c91c450caf5596ae6311a71e",
}
ALONE_U, FULL_U = 1572864, 3145728

HD = re.compile(r"^\[b6p\] arm mode=shard seed=(\d+) starts=(\d+),(\d+) windows=(\d+) K=(\d+) "
                r"lr=([0-9.eE+-]+) build=(plain|nc_zero) held_windows=(\d+)$")
PT = re.compile(r"^\[b6p\] point U=(\d+) k=(\d+) merges=(\d+) bpb=([0-9.]+) held_a=([0-9.]+) "
                r"held_b=([0-9.]+) gen=([0-9.]+) wins=(\d+) skipped=(\d+)$")
CP = re.compile(r"^\[b6\] point U=(\d+) k=(\d+) bpb=([0-9.]+) held_a=([0-9.]+) held_b=([0-9.]+) "
                r"gen=([0-9.]+) wins=(\d+) skipped=(\d+)$")

fails = []


def item(ok, gid, what):
    print("[b6-pair] %s %s %s" % ("PASS" if ok else "FAIL", gid, what))
    if not ok:
        fails.append(gid)


def not_judged(gid, what):
    print("[b6-pair] NOT-JUDGED %s %s (--smoke)" % (gid, what))


def tt(x):
    """ten-thousandths"""
    return int(round(x * 10000))


def read_arm(path):
    if not os.path.exists(path):
        return None
    a = {"head": None, "pts": {}, "done": False}
    with open(path, errors="replace") as f:
        for line in f:
            line = line.rstrip("\n")
            m = HD.match(line)
            if m:
                a["head"] = m.groups()
            m = PT.match(line)
            if m:
                g = m.groups()
                a["pts"][int(g[0])] = {"k": int(g[1]), "merges": int(g[2]), "bpb": float(g[3]),
                                       "gen": float(g[6]), "wins": int(g[7]), "skip": int(g[8])}
            if line == "[b6p] done":
                a["done"] = True
    return a


def read_copy(path):
    """the copy's [b6] points: U -> (bpb, gen)"""
    if not os.path.exists(path):
        return {}
    out = {}
    with open(path, errors="replace") as f:
        for line in f:
            m = CP.match(line.rstrip("\n"))
            if m:
                out[int(m.group(1))] = (float(m.group(3)), float(m.group(6)))
    return out


def point_lines(path):
    if not os.path.exists(path):
        return None
    with open(path, errors="replace") as f:
        return [ln.rstrip("\n") for ln in f if ln.startswith("[b6] point ")]


def sha256(path):
    if not os.path.exists(path):
        return None
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def parse_args(argv):
    pos, copy, smoke = [], None, False
    i = 0
    while i < len(argv):
        if argv[i] == "--copy" and i + 1 < len(argv) and copy is None:
            copy = argv[i + 1]
            i += 2
        elif argv[i] == "--smoke" and not smoke:
            smoke = True
            i += 1
        else:
            pos.append(argv[i])
            i += 1
    if len(pos) != 1 or copy is None:
        return None
    return pos[0], copy, smoke


def at(arms, name, key="bpb", u=None):
    a = arms.get(name)
    u = CERT["pts"][-1] if u is None else u
    return a["pts"][u][key] if a and u in a["pts"] else None


def main():
    args = parse_args(sys.argv[1:])
    if args is None:
        print(__doc__)
        return 2
    d, copy, smoke = args
    size = SMOKE if smoke else CERT
    names = ["shard-1", "shard-2", "same-1", "same-2"]
    arms = {n: read_arm(os.path.join(d, n + ".log")) for n in names}

    complete = True
    for n in names:
        a = arms[n]
        seed = n[-1]
        shard = n.startswith("shard")
        why = []
        if a is None:
            why.append("no log")
        else:
            h = a["head"]
            if h is None:
                why.append("no head")
            else:
                want_starts = ("0", str(size["windows"] // 2)) if shard else ("0", "0")
                if h[0] != seed:
                    why.append("seed %s" % h[0])
                if (h[1], h[2]) != want_starts:
                    why.append("starts %s,%s (want %s)" % (h[1], h[2], ",".join(want_starts)))
                if (int(h[3]), int(h[4])) != (size["windows"], size["K"]):
                    why.append("windows %s K %s" % (h[3], h[4]))
                if abs(float(h[5]) - LR) > 1e-12:
                    why.append("lr %s" % h[5])
                if h[6] != ("plain" if shard else "nc_zero"):
                    why.append("build %s" % h[6])
            if sorted(a["pts"]) != size["pts"]:
                why.append("points %s" % sorted(a["pts"]))
            for u, p in a["pts"].items():
                if p["k"] != u // 32 or p["merges"] != p["k"] // size["K"]:
                    why.append("U=%d k=%d merges=%d" % (u, p["k"], p["merges"]))
            if not a["done"]:
                why.append("not done")
        if why:
            print("[b6-pair] arm %s incomplete: %s" % (n, "; ".join(why)))
            complete = False
    item(complete, "ALL-ARMS", "shard and same, both seeds, both points, lr %g, merges k/K, the heads' starts and builds" % LR)

    g1 = complete
    for n in names:
        a = arms[n]
        if a is None:
            continue
        if a["head"] is None or int(a["head"][7]) != HELD_WINDOWS:
            g1 = False
        for p in a["pts"].values():
            if p["wins"] != HELD_WINDOWS or p["skip"] != 0:
                g1 = False
    item(g1, "G1", "every point predicts every held window (%d, skipped 0)" % HELD_WINDOWS)

    copy_ok = True
    for n, want in COPY_SHA.items():
        got = sha256(os.path.join(copy, n + ".log"))
        if got != want:
            print("[b6-pair] copy %s.log is not the step 3 file (sha256 %s, want %s)" % (n, got, want[:16]))
            copy_ok = False
    item(copy_ok, "COPY", "the copy is the step 3 M-1 and M-2 (sha256)")
    cp = {s: read_copy(os.path.join(copy, "M-%s.log" % s)) for s in ("1", "2")}

    want = point_lines(os.path.join(d, "detp-curve.log"))
    got = point_lines(os.path.join(d, "detp-pair.log"))
    detp = want is not None and got is not None and len(want) == 3 and got == want
    if want is None or got is None:
        print("[b6-pair] DET-P a log is missing (detp-pair.log, detp-curve.log)")
    elif got != want:
        print("[b6-pair] DET-P the pair tool alone differs from b6_curve_test:")
        for i in range(max(len(got), len(want))):
            if i >= len(got) or i >= len(want) or got[i] != want[i]:
                print("[b6-pair]   curve %s" % (want[i] if i < len(want) else "-"))
                print("[b6-pair]   pair  %s" % (got[i] if i < len(got) else "-"))
                break
    else:
        print("[b6-pair] DET-P the pair tool alone equals b6_curve_test in all %d point lines" % len(want))
    item(detp, "DET-P", "one node, no merge: the same [b6] point lines as b6_curve_test M-1 (B6_SMOKE)")

    print("[b6-pair] table at 1.5 MB a node (b1_held / gen_held); alone and full from the copy")
    w1 = w2 = nc = True
    for s in ("1", "2"):
        sh, sa = at(arms, "shard-" + s), at(arms, "same-" + s)
        al = cp[s].get(ALONE_U, (None, None))[0]
        fu = cp[s].get(FULL_U, (None, None))[0]
        print("[b6-pair] seed %s: shard %s same %s alone %s full %s" % (
            s, fmt(sh), fmt(sa), fmt(al), fmt(fu)))
        if smoke:
            continue
        if sh is None or al is None or not copy_ok:
            w1 = False
        else:
            print("[b6-pair] W1 seed %s: shard - alone %+.4f (line <= -0.03)" % (s, (tt(sh) - tt(al)) / 1e4))
            w1 = w1 and tt(sh) <= tt(al) - W1_LINE
        if sh is None or sa is None:
            w2 = False
        else:
            print("[b6-pair] W2 seed %s: shard - same %+.4f (line <= -0.02)" % (s, (tt(sh) - tt(sa)) / 1e4))
            w2 = w2 and tt(sh) <= tt(sa) - W2_LINE
        nc = nc and sa is not None and not tt(sa) <= tt(sa) - W2_LINE
    if smoke:
        for gid in ("W1", "W2", "NC"):
            not_judged(gid, "the gates read the 1.5 MB point")
    else:
        item(w1, "W1", "both seeds: shard <= alone - 0.03 at 1.5 MB a node")
        item(w2, "W2", "both seeds: shard <= same - 0.02 at 1.5 MB a node")
        item(nc, "NC", "W2 with same handed in as shard is red on both seeds")
        readings(arms, cp)

    if fails:
        print("[b6-pair] RED (%s)" % " ".join(fails))
        return 1
    print("[b6-pair] %s" % ("SMOKE PASS" if smoke else "ALL PASS"))
    return 0


def fmt(x):
    return "-" if x is None else "%.4f" % x


def readings(arms, cp):
    print("[b6-pair] readings (not gates)")
    for s in ("1", "2"):
        sh, sa = at(arms, "shard-" + s), at(arms, "same-" + s)
        al = cp[s].get(ALONE_U, (None, None))[0]
        fu = cp[s].get(FULL_U, (None, None))[0]
        if None not in (sh, al, fu):
            ideal = al - fu
            print("[b6-pair] read seed %s: shard - full %+.4f; shard got %.0f%% of the ideal gain (alone - full %.4f)" % (
                s, sh - fu, 100.0 * (al - sh) / ideal if ideal else 0.0, ideal))
        if None not in (sa, al):
            print("[b6-pair] read seed %s: same - alone %+.4f (the merge and Adam restart on one text)" % (s, sa - al))
        g = [at(arms, n + s, "gen") for n in ("shard-", "same-")]
        ga = cp[s].get(ALONE_U, (None, None))[1]
        if None not in g and ga is not None:
            print("[b6-pair] read seed %s gen_held: shard %.4f same %.4f alone %.4f" % (s, g[0], g[1], ga))
        h = [at(arms, n + s, u=CERT["pts"][0]) for n in ("shard-", "same-")]
        if None not in h:
            print("[b6-pair] read seed %s at 0.75 MB a node: shard %.4f same %.4f (%+.4f)" % (s, h[0], h[1], h[0] - h[1]))
    s1, s2 = at(arms, "same-1"), at(arms, "same-2")
    if None not in (s1, s2):
        print("[b6-pair] read the two seeds of same at 1.5 MB: %.4f and %.4f (range %.4f)" % (s1, s2, abs(s1 - s2)))


if __name__ == "__main__":
    sys.exit(main())
