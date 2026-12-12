#!/usr/bin/env python3
"""b6_quad_check.py - the judge of [b6-quad] (ROADMAP B6, step 5).

Four M nodes (lr 5e-4) each learn 1.5 MB of their own quarter of 6 MB and
merge every K steps (st_round_merge over the other three, Adam restarted).
The lines were fixed before any run in
docs/architecture/30-module/research/b6-step5.md section 3:

  ALL-ARMS  shard4-1/2 (and same4-1/2 if in the dir) printed both points
            (0.75 and 1.5 MB a node), "done", lr 5e-4, merges k/K; shard4's
            head says mode=shard4 starts=0,W/4,W/2,3W/4 build=plain, same4's
            mode=shard4 starts=0,0,0,0 build=nc_zero
  G1        every point predicts every held window (331, skipped 0)
  COPY      the step 4 copy (b6_fixtures/step4-pair: shard-1/2, same-1/2) and
            the step 3 copy (step3-m5e-4: M-1/2) are those files (sha256)
  DET-4     at the B6_SMOKE points, for both seeds: the 4-node tool run on 2
            nodes (det-shard2) prints the same [b6p] point lines as step 4's
            shard (det-shard), and same4 (det-same4) the same as step 4's same
            (det-same): the reason the step 4 copy's shard2 and same may be
            compared with this run. Each det log's head must say its own
            seed and the starts of its tool (shard, shard2 0,W/2; same 0,0;
            same4 0,0,0,0), or that seed's DET-4 is red (audit-282)
  V1        both seeds: shard4 <= shard2 - 0.02 at 1.5 MB a node
  V2        both seeds: shard4 <= same4 - 0.02 at 1.5 MB a node. same4 is the
            dir's same4-N.log if there, else the step 4 copy's same-N.log
            (allowed only when DET-4's same4 = same holds for that seed)
  NC        V2 with same4 handed in as shard4 is red on both seeds
Readings (not gates; the audit-280 note: shard4 - full6 is always printed
next to V1, since V1's line is below full6 on seed 1): shard4 - full6
(full6 = the step 3 copy's M-k at 6 MB: one node, four nodes' steps and text),
shard4 - alone, the share of the ideal gain, gen_held, the 0.75 MB points.

Values are compared in ten-thousandths (the logs print 4 digits).

  b6_quad_check.py <dir> --copy4 <dir> --copy3 <dir> [--smoke]   exit 0 = ALL PASS
  <dir> holds shard4-1.log shard4-2.log [same4-1.log same4-2.log] and
  det-{shard,shard2,same,same4}-{1,2}.log. --smoke: the B6_SMOKE sizes; V1,
  V2 and NC are not judged and the last line is SMOKE PASS.
"""
import hashlib
import os
import re
import sys

LR = 0.0005
HELD_WINDOWS = 331
V_LINE = 200    # 0.02
CERT = {"pts": [786432, 1572864], "K": 1536, "windows": 196608}
SMOKE = {"pts": [1536, 3072], "K": 3, "windows": 384}
COPY4_SHA = {
    "shard-1": "f1f72fefa3b39c467dfcf998b6b23ab26ca6566561ca0da5428aa24ba4454944",
    "shard-2": "37f5216cd20dae057a9f52c4ae03174938bce24d225c13562580a0bf4ccac9b9",
    "same-1": "7d59ea9c914cc700fd941e876cff2a074c39a7e2ec6c955b898df0d3fdd39544",
    "same-2": "948e0b7ab35514db44ac61caa90cdb3c86aa0a50b6bc9c5cfc484177c3707cb8",
}
COPY3_SHA = {
    "M-1": "9a498ae0ad5559a8a3ffbff87ad05f6f22220544ba716859093ae0512fcfdaf2",
    "M-2": "0b917595ee0576b8e52d6533574cf9818b6f8ad2c91c450caf5596ae6311a71e",
}
ALONE_U, FULL6_U = 1572864, 6291456
DET_HEAD = {   # det log -> (mode, build); the smoke sizes
    "shard": ("shard", "plain"),
    "shard2": ("shard2", "plain"),
    "same": ("shard", "nc_zero"),
    "same4": ("shard4", "nc_zero"),
}

HD = re.compile(r"^\[b6p\] arm mode=(shard\d?) seed=(\d+) starts=([0-9,]+) windows=(\d+) K=(\d+) "
                r"lr=([0-9.eE+-]+) build=(plain|nc_zero) held_windows=(\d+)$")
PT = re.compile(r"^\[b6p\] point U=(\d+) k=(\d+) merges=(\d+) bpb=([0-9.]+) held_a=([0-9.]+) "
                r"held_b=([0-9.]+) gen=([0-9.]+) wins=(\d+) skipped=(\d+)$")
CP = re.compile(r"^\[b6\] point U=(\d+) k=(\d+) bpb=([0-9.]+) held_a=([0-9.]+) held_b=([0-9.]+) "
                r"gen=([0-9.]+) wins=(\d+) skipped=(\d+)$")

fails = []


def item(ok, gid, what):
    print("[b6-quad] %s %s %s" % ("PASS" if ok else "FAIL", gid, what))
    if not ok:
        fails.append(gid)


def not_judged(gid, what):
    print("[b6-quad] NOT-JUDGED %s %s (--smoke)" % (gid, what))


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


def read_copy3(path):
    """the step 3 copy's [b6] points: U -> (bpb, gen)"""
    out = {}
    if os.path.exists(path):
        with open(path, errors="replace") as f:
            for line in f:
                m = CP.match(line.rstrip("\n"))
                if m:
                    out[int(m.group(1))] = (float(m.group(3)), float(m.group(6)))
    return out


def sha256(path):
    if not os.path.exists(path):
        return None
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def parse_args(argv):
    pos, opt, smoke = [], {}, False
    i = 0
    while i < len(argv):
        if argv[i] in ("--copy4", "--copy3") and i + 1 < len(argv) and argv[i] not in opt:
            opt[argv[i]] = argv[i + 1]
            i += 2
        elif argv[i] == "--smoke" and not smoke:
            smoke = True
            i += 1
        else:
            pos.append(argv[i])
            i += 1
    if len(pos) != 1 or len(opt) != 2:
        return None
    return pos[0], opt["--copy4"], opt["--copy3"], smoke


def check_arm(a, name, seed, size, same):
    """reasons the arm is incomplete (empty = complete)"""
    why = []
    if a is None:
        return ["no log"]
    h = a["head"]
    w = size["windows"]
    if h is None:
        why.append("no head")
    else:
        want_starts = "0,0,0,0" if same else ",".join(str(r * w // 4) for r in range(4))
        if h[0] != "shard4":
            why.append("mode %s" % h[0])
        if h[1] != seed:
            why.append("seed %s" % h[1])
        if h[2] != want_starts:
            why.append("starts %s (want %s)" % (h[2], want_starts))
        if (int(h[3]), int(h[4])) != (w, size["K"]):
            why.append("windows %s K %s" % (h[3], h[4]))
        if abs(float(h[5]) - LR) > 1e-12:
            why.append("lr %s" % h[5])
        if h[6] != ("nc_zero" if same else "plain"):
            why.append("build %s" % h[6])
    if sorted(a["pts"]) != size["pts"]:
        why.append("points %s" % sorted(a["pts"]))
    for u, p in a["pts"].items():
        if p["k"] != u // 32 or p["merges"] != p["k"] // size["K"]:
            why.append("U=%d k=%d merges=%d" % (u, p["k"], p["merges"]))
    if not a["done"]:
        why.append("not done")
    return why


def det_starts(name):
    """the starts a det log's head must print at the smoke sizes: the two-node
    tools shard and shard2 cut the windows (SMOKE windows / 2) in halves, same
    and same4 start every node at 0 (audit-282: the seed and the starts were
    not read, so seed 1's det logs copied to seed 2's names passed)"""
    if name == "same4":
        return "0,0,0,0"
    if name == "same":
        return "0,0"
    return "0,%d" % (SMOKE["windows"] // 4)


def det_lines(path, name, seed):
    """(point lines, why) of a det log; why is empty when the head is right"""
    if not os.path.exists(path):
        return None, "missing"
    head, pts = None, []
    with open(path, errors="replace") as f:
        for ln in f:
            ln = ln.rstrip("\n")
            m = HD.match(ln)
            if m:
                head = m.groups()
            if ln.startswith("[b6p] point "):
                pts.append(ln)
    mode, build = DET_HEAD[name]
    if head is None:
        return pts, "no head"
    if (head[0], head[6]) != (mode, build) or int(head[4]) != SMOKE["K"]:
        return pts, "head mode=%s build=%s K=%s (want %s %s %d)" % (head[0], head[6], head[4], mode, build, SMOKE["K"])
    if head[1] != seed or head[2] != det_starts(name):
        return pts, "head seed=%s starts=%s (want %s %s)" % (head[1], head[2], seed, det_starts(name))
    if len(pts) != len(SMOKE["pts"]):
        return pts, "%d point lines" % len(pts)
    return pts, ""


def main():
    args = parse_args(sys.argv[1:])
    if args is None:
        print(__doc__)
        return 2
    d, copy4, copy3, smoke = args
    size = SMOKE if smoke else CERT
    last_u = size["pts"][-1]

    arms = {}
    complete = True
    for s in ("1", "2"):
        for kind in ("shard4", "same4"):
            n = "%s-%s" % (kind, s)
            p = os.path.join(d, n + ".log")
            if kind == "same4" and not os.path.exists(p):
                continue
            arms[n] = read_arm(p)
            why = check_arm(arms[n], n, s, size, kind == "same4")
            if why:
                print("[b6-quad] arm %s incomplete: %s" % (n, "; ".join(why)))
                complete = False
    has_same4 = [s for s in ("1", "2") if "same4-" + s in arms]
    if has_same4 and len(has_same4) != 2:
        print("[b6-quad] same4 arms: only seed %s in the dir (both or neither)" % has_same4[0])
        complete = False
    item(complete, "ALL-ARMS", "shard4%s, both seeds, both points, lr %g, merges k/K, the heads' modes, starts and builds"
         % (" and same4" if has_same4 else "", LR))

    g1 = complete
    for a in arms.values():
        if a is None:
            continue
        if a["head"] is None or int(a["head"][7]) != HELD_WINDOWS:
            g1 = False
        for p in a["pts"].values():
            if p["wins"] != HELD_WINDOWS or p["skip"] != 0:
                g1 = False
    item(g1, "G1", "every point predicts every held window (%d, skipped 0)" % HELD_WINDOWS)

    c4_ok = c3_ok = True
    for n, want in COPY4_SHA.items():
        got = sha256(os.path.join(copy4, n + ".log"))
        if got != want:
            print("[b6-quad] copy4 %s.log is not the step 4 file (sha256 %s, want %s)" % (n, got, want[:16]))
            c4_ok = False
    for n, want in COPY3_SHA.items():
        got = sha256(os.path.join(copy3, n + ".log"))
        if got != want:
            print("[b6-quad] copy3 %s.log is not the step 3 file (sha256 %s, want %s)" % (n, got, want[:16]))
            c3_ok = False
    item(c4_ok and c3_ok, "COPY", "the step 4 copy (shard, same) and the step 3 copy (M-1, M-2) by sha256")

    det_ok = True
    det_same = {}
    for s in ("1", "2"):
        for a, b in (("shard2", "shard"), ("same4", "same")):
            la, wa = det_lines(os.path.join(d, "det-%s-%s.log" % (a, s)), a, s)
            lb, wb = det_lines(os.path.join(d, "det-%s-%s.log" % (b, s)), b, s)
            ok = not wa and not wb and la == lb
            if wa or wb:
                print("[b6-quad] DET-4 seed %s: det-%s %s; det-%s %s" % (s, a, wa or "ok", b, wb or "ok"))
            elif la != lb:
                for i in range(max(len(la), len(lb))):
                    if i >= len(la) or i >= len(lb) or la[i] != lb[i]:
                        print("[b6-quad] DET-4 seed %s: %s differs from %s:" % (s, a, b))
                        print("[b6-quad]   %-6s %s" % (b, lb[i] if i < len(lb) else "-"))
                        print("[b6-quad]   %-6s %s" % (a, la[i] if i < len(la) else "-"))
                        break
            else:
                print("[b6-quad] DET-4 seed %s: %s = %s in all %d point lines" % (s, a, b, len(la)))
            if a == "same4":
                det_same[s] = ok
            det_ok = det_ok and ok
    item(det_ok, "DET-4", "B6_SMOKE, both seeds: shard2 = shard and same4 = same ([b6p] point lines)")

    cp4 = {n: read_arm(os.path.join(copy4, n + ".log")) for n in COPY4_SHA}
    cp3 = {s: read_copy3(os.path.join(copy3, "M-%s.log" % s)) for s in ("1", "2")}

    def at(a, key="bpb", u=None):
        u = last_u if u is None else u
        return a["pts"][u][key] if a and u in a["pts"] else None

    print("[b6-quad] table at 1.5 MB a node (b1_held); shard2, same from the step 4 copy, alone, full6 from the step 3 copy")
    v1 = v2 = nc = True
    for s in ("1", "2"):
        sh4 = at(arms.get("shard4-" + s))
        sh2 = at(cp4["shard-" + s], u=ALONE_U)
        if "same4-" + s in arms:
            sa4, src = at(arms["same4-" + s]), "dir"
        elif det_same.get(s):
            sa4, src = at(cp4["same-" + s], u=ALONE_U), "copy"
        else:
            sa4, src = None, "none (DET-4 same4 = same is red)"
        if not c4_ok:
            sh2 = None
            if src == "copy":
                sa4, src = None, "none (copy4 is not the file)"
        al = cp3[s].get(ALONE_U, (None, None))[0]
        fu = cp3[s].get(FULL6_U, (None, None))[0]
        print("[b6-quad] seed %s: shard4 %s shard2 %s same4 %s (%s) alone %s full6 %s" % (
            s, fmt(sh4), fmt(sh2), fmt(sa4), src, fmt(al), fmt(fu)))
        if smoke:
            continue
        if sh4 is None or sh2 is None:
            v1 = False
        else:
            print("[b6-quad] V1 seed %s: shard4 - shard2 %+.4f (line <= -0.02); shard4 - full6 %s" % (
                s, (tt(sh4) - tt(sh2)) / 1e4, "-" if fu is None else "%+.4f" % ((tt(sh4) - tt(fu)) / 1e4)))
            v1 = v1 and tt(sh4) <= tt(sh2) - V_LINE
        if sh4 is None or sa4 is None:
            v2 = False
        else:
            print("[b6-quad] V2 seed %s: shard4 - same4 %+.4f (line <= -0.02)" % (s, (tt(sh4) - tt(sa4)) / 1e4))
            v2 = v2 and tt(sh4) <= tt(sa4) - V_LINE
        nc = nc and sa4 is not None and not tt(sa4) <= tt(sa4) - V_LINE
    if smoke:
        for gid in ("V1", "V2", "NC"):
            not_judged(gid, "the gates read the 1.5 MB point")
    else:
        item(v1, "V1", "both seeds: shard4 <= shard2 - 0.02 at 1.5 MB a node")
        item(v2, "V2", "both seeds: shard4 <= same4 - 0.02 at 1.5 MB a node")
        item(nc, "NC", "V2 with same4 handed in as shard4 is red on both seeds")
        readings(arms, cp3, at)

    if fails:
        print("[b6-quad] RED (%s)" % " ".join(fails))
        return 1
    print("[b6-quad] %s" % ("SMOKE PASS" if smoke else "ALL PASS"))
    return 0


def fmt(x):
    return "-" if x is None else "%.4f" % x


def readings(arms, cp3, at):
    print("[b6-quad] readings (not gates)")
    for s in ("1", "2"):
        sh4 = at(arms.get("shard4-" + s))
        al = cp3[s].get(ALONE_U, (None, None))[0]
        fu = cp3[s].get(FULL6_U, (None, None))[0]
        if None not in (sh4, al, fu):
            ideal = al - fu
            print("[b6-quad] read seed %s: shard4 - full6 %+.4f; shard4 - alone %+.4f; %.0f%% of the ideal gain (alone - full6 %.4f)" % (
                s, sh4 - fu, sh4 - al, 100.0 * (al - sh4) / ideal if ideal else 0.0, ideal))
        g = at(arms.get("shard4-" + s), "gen")
        ga = cp3[s].get(ALONE_U, (None, None))[1]
        gf = cp3[s].get(FULL6_U, (None, None))[1]
        if None not in (g, ga, gf):
            print("[b6-quad] read seed %s gen_held: shard4 %.4f alone %.4f full6 %.4f" % (s, g, ga, gf))
        h = at(arms.get("shard4-" + s), u=CERT["pts"][0])
        if h is not None:
            print("[b6-quad] read seed %s at 0.75 MB a node: shard4 %.4f" % (s, h))


if __name__ == "__main__":
    sys.exit(main())
