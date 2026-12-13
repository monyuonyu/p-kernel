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
the merge lines, restores and rests, gen_held when present, the worst A4 node."""
import argparse
import os
import re
import sys

LINE = 0.02
RANK_SHARE = 0.8
DRAWN_SHARE = 0.25
ARMS = {"A1": 1, "A4": 4, "NS": 4, "NR": 4}
SHELVES = ("a", "b")
HELD = re.compile(r"^\[b6l-held\] file=(\S+) windows=(\d+) loss=([0-9.]+) passes=(\d+) drawn=(\d+) restores=(\d+) rested=(\d+)")
RANK = re.compile(r"^\[b6s6-rank\] \S+ gen (\d+) rank (\d+) n (\d+)")
MERGE = re.compile(r"^\[baby\] auto: gen (\d+) .*adopted (\d+) ")


def read(path):
    held, gen_held, ranks, merges = None, None, [], []
    with open(path, errors="replace") as f:
        for raw in f:
            l = raw.rstrip("\r\n")
            l = re.sub(r"^(p-kernel> )+", "", l)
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
    return {"held": held, "gen_held": gen_held, "ranks": ranks, "merges": merges}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dir")
    ap.add_argument("--passes", type=int, required=True)
    ap.add_argument("--arms", default=",".join(ARMS))
    ap.add_argument("--shelves", default=",".join(SHELVES))
    a = ap.parse_args()
    N = a.passes
    arms = {k: ARMS[k] for k in a.arms.split(",") if k in ARMS}
    shelves = tuple(x for x in a.shelves.split(",") if x in SHELVES)
    full = set(arms) == set(ARMS) and shelves == SHELVES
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
                nodes.append(r)
            data[(arm, s)] = nodes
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


if __name__ == "__main__":
    sys.exit(main())
