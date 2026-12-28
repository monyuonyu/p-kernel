#!/usr/bin/env python3
"""b7_measure.py - B7 (#54, #66 2): the first measurement of the real students on
the bundle (research/conversation-continues.md §3 5; the plan, fixed before the
run, is research/b7-measure.md).

  b7_measure.py <exe> <out.json> ARM...
    ARM = name:tier[:blob]   e.g. S0:S  M8:M:/build/sm/out/M.bin

Every arm is a b7_student server of student.c, born from STUDENT_SEED (0x0BABE,
the product's birth seed); with a blob it loads the weights the product saved
(ns1_student.bin of `baby 8 0.001 32`). For each arm: M1, M1 with the swapped
context, M2 = M1 - M1(swap), and M3 with generation seeds 1 and 2 (median turns,
the percentage of conversations kept 3 exchanges, the drop reasons).
The lines C1..C3 are those of the memo §4 and are not changed here.
Nothing learns; the bundle goes into no training.
"""
import hashlib
import json
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import b7_conv as C          # noqa: E402
import b7_student as W       # noqa: E402

STUDENT_SEED = 0x0BABE
RULE_BEST = 44.2             # b7_rules.py, the best of 44 rules (memo §4)
LEARN_MARGIN = 9.0           # memo §4: rule best + about 9 points, and C1


def sha(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def arm(exe, spec, convs):
    parts = spec.split(":", 2)
    name, tier = parts[0], parts[1]
    blob = parts[2] if len(parts) > 2 else None
    st = W.Student(tier, STUDENT_SEED, blob=blob, exe=exe)
    r = {"arm": name, "tier": tier, "blob": blob,
         "blob_sha256": sha(blob) if blob else None}
    t0 = time.time()
    r["M1"] = C.m1(st, convs)
    r["M1_swap"] = C.m1(st, convs, swap=True)
    r["M2"] = r["M1"] - r["M1_swap"]
    r["m1_s"] = round(time.time() - t0, 1)
    for seed in (1, 2):
        t1 = time.time()
        kept, why, first = C.m3(st, convs, seed=seed)
        med, full = C.summary(kept)
        r["M3_seed%d" % seed] = {"median": med, "full_pct": full, "why": why,
                                 "kept_hist": [kept.count(v) for v in range(4)]}
        r["m3_s%d" % seed] = round(time.time() - t1, 1)
    st.close()
    c1 = r["M1"] >= 35.0 and r["M2"] >= 8.0
    c2 = all(r["M3_seed%d" % s]["median"] >= 1 for s in (1, 2))
    c3 = all(r["M3_seed%d" % s]["full_pct"] >= 50.0 for s in (1, 2))
    learned = c1 and min(r["M3_seed%d" % s]["full_pct"] for s in (1, 2)) >= RULE_BEST + LEARN_MARGIN
    r["C1_this_seed"], r["C2"], r["C3"], r["learned"] = c1, c2, c3, learned
    return r


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    exe, out, specs = argv[0], argv[1], argv[2:]
    convs = C.load()
    res = {"bundle_sha256": sha(C.BUNDLE), "student_c_sha256": sha(W.STUDENT_C),
           "arms": []}
    for s in specs:
        r = arm(exe, s, convs)
        res["arms"].append(r)
        print("[b7-measure] %s %s M1 %.2f%% swap %.2f%% M2 %+.2f | M3 s1 med %s full %.1f%% %s | s2 med %s full %.1f%% %s | C1 %s C2 %s C3 %s learned %s" % (
            r["arm"], r["tier"], r["M1"], r["M1_swap"], r["M2"],
            r["M3_seed1"]["median"], r["M3_seed1"]["full_pct"], r["M3_seed1"]["why"],
            r["M3_seed2"]["median"], r["M3_seed2"]["full_pct"], r["M3_seed2"]["why"],
            r["C1_this_seed"], r["C2"], r["C3"], r["learned"]), flush=True)
        with open(out, "w") as f:
            json.dump(res, f, ensure_ascii=False, indent=1, sort_keys=True)
    print("[b7-measure] DONE", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
