#!/usr/bin/env python3
"""tests/llm/b6l_check.py - the judge of B6S6-LIVE (research/b6s6-live.md §3,
the lines fixed before measuring, 2026-12-14).

  b6l_check.py <log dir> --passes N
The dir holds one log per node: <arm>-<shelf>-n<k>.log, arms A1 (1 node), A4,
NS (-DB6S6_NC_NO_SHARD), NR (no round) (4 nodes each), shelves a and b. Each
node prints "[b6l-held] file=b1_held.txt ... loss=L passes=P drawn=D" once at
its N-th DMN pass (the B6L_TEST_HOOK build) and, in a round, "[b6s6-rank] auto
gen G rank r n m" after each merge.
  PRE  every log there with its b1_held line, passes >= N, drawn >= passes/4;
       each A4 node k: of its rank lines before its b1_held line (at least
       one), 80% or more say n 4 and rank k-1 (its id's place among ids
       0..3: the same 4 members seen = 4 distinct ranks). Per node, not per
       gen: a gen cut by the end of the session (the 12-14 smoke) does not
       count against it (else UNMEASURABLE: no verdict)
  V    both shelves: mean(A4) <= A1 - 0.02
  NC   NS and NR each must not pass V (both shelves inside the line)
Verdict line "[b6l] VERDICT GREEN | RED (V) | RED (NC) | RED (V NC) |
UNMEASURABLE"; exit 0, 1, 1, 1, 2. --arms/--shelves (the smoke: a subset
without NS and NR or one shelf) judge PRE only: "VERDICT SMOKE" (exit 0). Readings (not gates): the adopted share of
the merge lines, restores and rests, gen_held when present, the worst A4 node.

--live2 (B6S6-LIVE2, research/b6s6-live2.md §3, fixed before measuring 12-20):
arms A1 (seed 0), A1b (seed 1), A4, NS (4 nodes), NR (1 node). Each node of the
B6L_TEST_HOOK build prints "[b6l-seed] seed=0x..." at birth.
  PRE  the PRE above, plus: every node has its seed line; A1b's seed is neither
       0 nor the default (0x0BABE), every other node's is the default; NR's
       b1_held is A1's to 4 digits (both shelves)
  V2   both shelves: mean(A4) <= min(A1, A1b) - 0.02
  NC   NS must not pass V2 (NR is a PRE now)
Verdict "GREEN | RED (V2) | RED (NC) | RED (V2 NC) | UNMEASURABLE". Reading:
the A1 width |A1 - A1b| per shelf."""
import argparse
import os
import re
import sys

LINE = 0.02
RANK_SHARE = 0.8
DRAWN_SHARE = 0.25
ARMS = {"A1": 1, "A4": 4, "NS": 4, "NR": 4}
ARMS2 = {"A1": 1, "A1b": 1, "A4": 4, "NS": 4, "NR": 1}
DEFAULT_SEED = 0x0BABE          # STUDENT_SEED, student_shell.c
SEED = re.compile(r"^\[b6l-seed\] seed=0x([0-9a-fA-F]+)")
SHELVES = ("a", "b")
HELD = re.compile(r"^\[b6l-held\] file=(\S+) windows=(\d+) loss=([0-9.]+) passes=(\d+) drawn=(\d+) restores=(\d+) rested=(\d+)")
RANK = re.compile(r"^\[b6s6-rank\] \S+ gen (\d+) rank (\d+) n (\d+)")
MERGE = re.compile(r"^\[baby\] auto: gen (\d+) .*adopted (\d+) ")


def read(path):
    held, gen_held, ranks, merges, seed = None, None, [], [], None
    with open(path, errors="replace") as f:
        for raw in f:
            l = raw.rstrip("\r\n")
            l = re.sub(r"^(p-kernel> )+", "", l)
            m = SEED.match(l)
            if m:
                if seed is None:
                    seed = int(m.group(1), 16)
                continue
            m = HELD.match(l)
            if m:
                rec = {"loss": float(m.group(3)), "passes": int(m.group(4)), "drawn": int(m.group(5)),
                       "restores": int(m.group(6)), "rested": int(m.group(7))}
                if m.group(1) == "b1_held.txt" and held is None:
                    held = rec
                elif m.group(1) == "gen_held.txt" and gen_held is None:
                    gen_held = rec
                continue
            m = RANK.match(l)
            if m:
                if held is None:      # only the ranks before this node's N-th pass count
                    ranks.append((int(m.group(1)), int(m.group(2)), int(m.group(3))))
                continue
            m = MERGE.match(l)
            if m:
                merges.append(int(m.group(2)))
    return {"held": held, "gen_held": gen_held, "ranks": ranks, "merges": merges, "seed": seed}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dir")
    ap.add_argument("--passes", type=int, required=True)
    ap.add_argument("--arms", default=None)
    ap.add_argument("--shelves", default=",".join(SHELVES))
    ap.add_argument("--live2", action="store_true")
    a = ap.parse_args()
    N = a.passes
    TABLE = ARMS2 if a.live2 else ARMS
    arms = {k: TABLE[k] for k in (a.arms or ",".join(TABLE)).split(",") if k in TABLE}
    shelves = tuple(x for x in a.shelves.split(",") if x in SHELVES)
    full = set(arms) == set(TABLE) and shelves == SHELVES
    pre = []
    data = {}
    for arm, cnt in arms.items():
        for s in shelves:
            nodes = []
            for k in range(1, cnt + 1):
                p = os.path.join(a.dir, "%s-%s-n%d.log" % (arm, s, k))
                if not os.path.exists(p):
                    pre.append("%s-%s-n%d: no log" % (arm, s, k))
                    continue
                r = read(p)
                h = r["held"]
                if h is None:
                    pre.append("%s-%s-n%d: no b1_held line" % (arm, s, k))
                elif h["passes"] < N:
                    pre.append("%s-%s-n%d: passes %d < %d" % (arm, s, k, h["passes"], N))
                elif h["drawn"] * 4 < h["passes"]:
                    pre.append("%s-%s-n%d: shelf windows %d of %d passes < 1/4" % (arm, s, k, h["drawn"], h["passes"]))
                if a.live2:
                    sd = r["seed"]
                    if sd is None:
                        pre.append("%s-%s-n%d: no seed line" % (arm, s, k))
                    elif arm == "A1b" and sd in (0, DEFAULT_SEED):
                        pre.append("%s-%s-n%d: seed 0x%x is not a second seed" % (arm, s, k, sd))
                    elif arm != "A1b" and sd != DEFAULT_SEED:
                        pre.append("%s-%s-n%d: seed 0x%x is not the default" % (arm, s, k, sd))
                nodes.append(r)
            data[(arm, s)] = nodes
    if a.live2 and "NR" in arms and "A1" in arms:
        for s in shelves:
            nr, a1 = data.get(("NR", s), []), data.get(("A1", s), [])
            if len(nr) == 1 and len(a1) == 1 and nr[0]["held"] and a1[0]["held"]:
                x, y = "%.4f" % nr[0]["held"]["loss"], "%.4f" % a1[0]["held"]["loss"]
                print("[b6l] PRE-NR %s: NR %s A1 %s" % (s, x, y))
                if x != y:
                    pre.append("NR-%s-n1: held %s is not A1's %s" % (s, x, y))
    for s in shelves:
        nodes = data.get(("A4", s), [])
        if len(nodes) != 4:
            continue
        for k, n in enumerate(nodes):
            lines = n["ranks"]
            ok = sum(1 for (_, r, m) in lines if m == 4 and r == k)
            share = ok / len(lines) if lines else 0.0
            print("[b6l] PRE-RANK A4-%s-n%d: %d of %d rank lines before its N-th pass say rank %d of 4 (%.2f)"
                  % (s, k + 1, ok, len(lines), k, share))
            if not lines or share < RANK_SHARE:
                pre.append("A4-%s-n%d: own rank in %d of %d lines < %.0f%%" % (s, k + 1, ok, len(lines), RANK_SHARE * 100))
    if pre:
        for p in pre:
            print("[b6l] PRE FAIL %s" % p)
        print("[b6l] VERDICT UNMEASURABLE")
        return 2
    print("[b6l] PRE PASS")
    if not full:
        print("[b6l] VERDICT SMOKE (PRE only: arms %s, shelves %s)" % (",".join(arms), ",".join(shelves)))
        return 0

    def mean(arm, s):
        v = [n["held"]["loss"] for n in data[(arm, s)]]
        return sum(v) / len(v)

    if a.live2:
        return live2_verdict(data, mean)

    def passes_v(arm):
        return all(mean(arm, s) <= mean("A1", s) - LINE + 1e-9 for s in SHELVES)

    for s in SHELVES:
        a1 = mean("A1", s)
        print("[b6l] shelf %s: A1 %.4f  A4 %.4f (%+.4f, worst node %.4f)  NS %.4f (%+.4f)  NR %.4f (%+.4f)"
              % (s, a1, mean("A4", s), mean("A4", s) - a1, max(n["held"]["loss"] for n in data[("A4", s)]),
                 mean("NS", s), mean("NS", s) - a1, mean("NR", s), mean("NR", s) - a1))
        for arm in ARMS:
            ms = [x for n in data[(arm, s)] for x in n["merges"]]
            gh = [n["gen_held"]["loss"] for n in data[(arm, s)] if n["gen_held"]]
            rs = sum(n["held"]["restores"] for n in data[(arm, s)])
            rd = sum(n["held"]["rested"] for n in data[(arm, s)])
            print("[b6l]   read %s-%s: merges %d adopted %d, restores %d rested %d%s"
                  % (arm, s, len(ms), sum(1 for x in ms if x > 0), rs, rd,
                     (", gen_held %.4f" % (sum(gh) / len(gh))) if gh else ""))
    v = passes_v("A4")
    nc_bad = [arm for arm in ("NS", "NR") if passes_v(arm)]
    print("[b6l] V %s (both shelves A4 <= A1 - %.2f)" % ("PASS" if v else "FAIL", LINE))
    print("[b6l] NC %s%s" % ("PASS" if not nc_bad else "FAIL", "" if not nc_bad else " (inside the line: %s)" % " ".join(nc_bad)))
    reds = ([] if v else ["V"]) + (["NC"] if nc_bad else [])
    print("[b6l] VERDICT %s" % ("GREEN" if not reds else "RED (%s)" % " ".join(reds)))
    return 0 if not reds else 1


def live2_verdict(data, mean):
    def base(s):
        return min(mean("A1", s), mean("A1b", s))

    def passes_v2(arm):
        return all(mean(arm, s) <= base(s) - LINE + 1e-9 for s in SHELVES)

    for s in SHELVES:
        a1, a1b, b = mean("A1", s), mean("A1b", s), base(s)
        print("[b6l] shelf %s: A1 %.4f  A1b %.4f (width %.4f)  A4 %.4f (%+.4f from min, worst node %.4f)  NS %.4f (%+.4f)  NR %.4f"
              % (s, a1, a1b, abs(a1 - a1b), mean("A4", s), mean("A4", s) - b,
                 max(n["held"]["loss"] for n in data[("A4", s)]), mean("NS", s), mean("NS", s) - b, mean("NR", s)))
        for arm in ARMS2:
            ms = [x for n in data[(arm, s)] for x in n["merges"]]
            rs = sum(n["held"]["restores"] for n in data[(arm, s)])
            rd = sum(n["held"]["rested"] for n in data[(arm, s)])
            print("[b6l]   read %s-%s: merges %d adopted %d, restores %d rested %d"
                  % (arm, s, len(ms), sum(1 for x in ms if x > 0), rs, rd))
    v2 = passes_v2("A4")
    nc = passes_v2("NS")
    print("[b6l] V2 %s (both shelves A4 <= min(A1, A1b) - %.2f)" % ("PASS" if v2 else "FAIL", LINE))
    print("[b6l] NC %s%s" % ("FAIL (NS inside the line)" if nc else "PASS", ""))
    reds = ([] if v2 else ["V2"]) + (["NC"] if nc else [])
    print("[b6l] VERDICT %s" % ("GREEN" if not reds else "RED (%s)" % " ".join(reds)))
    return 0 if not reds else 1


if __name__ == "__main__":
    sys.exit(main())
