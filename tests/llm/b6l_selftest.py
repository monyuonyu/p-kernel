#!/usr/bin/env python3
"""tests/llm/b6l_selftest.py - the self-test of b6l_check.py (B6S6-LIVE,
research/b6s6-live.md §3), written before the judge: made-up node logs in a
temporary directory, each case with the verdict the design fixes.
  L1  all good -> GREEN                    L2  shelf b short by 0.001 -> RED (V)
  L3  exactly the line -> GREEN; 0.0001 past -> RED (V)
  L4  N-S passes V on both shelves -> RED (NC); on one shelf only -> GREEN
  L5  N-R passes V on both -> RED (NC)     L6  one node short of N -> UNMEASURABLE
  L7  a node's shelf windows 0.2 of its passes -> UNMEASURABLE
  L8  A4 nodes with their own rank (node k: k-1 of 4) in 3 of 5 lines -> UNMEASURABLE; 4 of 5 -> GREEN
  L9  an A4 node log missing -> UNMEASURABLE
  L10 a node without the b1_held line -> UNMEASURABLE
  L11 A4 is the mean of its 4 (one good node does not carry it) -> RED (V)
  L12 a gen_held line does not count for V  L13 rank lines with n 3 are not distinct
  L14 V and NC both red -> RED (V NC)      L15 a held line of another file only -> UNMEASURABLE
  L16 --arms A1,A4 --shelves a (the smoke), PRE good -> SMOKE; L17 the same with a node short -> UNMEASURABLE
  L18 the rank lines after a node's b1_held line do not count (only after -> UNMEASURABLE)
  L19 a gen cut by the end of the session (one node merged it, three scored first) -> GREEN
Exit 0 when every case gives its verdict ("[b6l-self] ALL PASS")."""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
JUDGE = os.path.join(HERE, "b6l_check.py")
N = 1000


def node_log(loss, passes=N, drawn=None, ranks=None, n=4, gen_held=None, held_file="b1_held.txt", held=True):
    drawn = int(passes * 0.37) if drawn is None else drawn
    out = []
    for g, r in (ranks or []):
        out.append("[baby] auto: gen %d members %d fetched %d same-gen %d accepted 1 adopted 1 held 2.0 -> 1.9 in 3 s" % (g, n, n - 1, n))
        out.append("[b6s6-rank] auto gen %d rank %d n %d" % (g, r, n))
    if held:
        out.append("[b6l-held] file=%s windows=331 loss=%.4f passes=%d drawn=%d restores=0 rested=0" % (held_file, loss, passes, drawn))
    if gen_held is not None:
        out.append("[b6l-held] file=gen_held.txt windows=1024 loss=%.4f passes=%d drawn=%d restores=0 rested=0" % (gen_held, passes, drawn))
    return "\n".join(out) + "\n"


GENS = [100, 101, 102, 103, 104]


def good():
    """{name: text}: A1 2.50, A4 2.45 (both shelves), N-S and N-R 2.50"""
    logs = {}
    for s in "ab":
        logs["A1-%s-n1.log" % s] = node_log(2.50)
        for k in range(4):
            logs["A4-%s-n%d.log" % (s, k + 1)] = node_log(2.45, ranks=[(g, k) for g in GENS])
            logs["NS-%s-n%d.log" % (s, k + 1)] = node_log(2.50, ranks=[(g, k) for g in GENS])
            logs["NR-%s-n%d.log" % (s, k + 1)] = node_log(2.50)
    return logs


def run(logs, extra=()):
    with tempfile.TemporaryDirectory() as d:
        for name, text in logs.items():
            with open(os.path.join(d, name), "w") as f:
                f.write(text)
        if not os.path.exists(JUDGE):
            return "NO JUDGE"
        p = subprocess.run([sys.executable, JUDGE, d, "--passes", str(N)] + list(extra), capture_output=True, text=True)
        last = [l for l in p.stdout.splitlines() if l.startswith("[b6l] VERDICT ")]
        return last[-1][len("[b6l] VERDICT "):].split(" (PRE only")[0].strip() if last else "NO VERDICT (rc %d) %s" % (p.returncode, p.stderr[-200:])


def set_arm(logs, arm, shelf, loss):
    for k in range(1, 5):
        name = "%s-%s-n%d.log" % (arm, shelf, k)
        logs[name] = logs[name].replace("loss=2.5000", "loss=%.4f" % loss).replace("loss=2.4500", "loss=%.4f" % loss)


fails = 0


def case(cid, logs, want, extra=()):
    global fails
    got = run(logs, extra)
    ok = got == want
    fails += not ok
    print("  %s  %s want %s got %s" % ("PASS" if ok else "FAIL", cid, want, got))


SEED0, SEED1 = 0x0BABE, 0x0B6E1


def seeded(text, seed):
    return "[b6l-seed] seed=0x%08x\n" % seed + text


def good2():
    """LIVE2 (research/b6s6-live2.md §2-3): A1 seed 0 2.50, A1b seed 1 2.52,
    A4 2.45 (both shelves), NS 2.50, NR one node 2.5000 (= A1 to 4 digits)."""
    logs = {}
    for s in "ab":
        logs["A1-%s-n1.log" % s] = seeded(node_log(2.50), SEED0)
        logs["A1b-%s-n1.log" % s] = seeded(node_log(2.52), SEED1)
        logs["NR-%s-n1.log" % s] = seeded(node_log(2.50), SEED0)
        for k in range(4):
            logs["A4-%s-n%d.log" % (s, k + 1)] = seeded(node_log(2.45, ranks=[(g, k) for g in GENS]), SEED0)
            logs["NS-%s-n%d.log" % (s, k + 1)] = seeded(node_log(2.50, ranks=[(g, k) for g in GENS]), SEED0)
    return logs


def set_one(logs, name, loss):
    import re
    logs[name] = re.sub(r"(file=b1_held\.txt windows=\d+ loss=)[0-9.]+", lambda m: m.group(1) + "%.4f" % loss, logs[name])


def set_arm2(logs, arm, shelf, loss):
    for k in range(1, 5):
        set_one(logs, "%s-%s-n%d.log" % (arm, shelf, k), loss)


def live2_cases():
    """M1 all good -> GREEN                M2 A1b better: A4 inside min(A1, A1b) - 0.02 fails -> RED (V2)
    M3 exactly the line from min -> GREEN; 0.0001 past -> RED (V2)
    M4 NS passes V2 on both -> RED (NC); one shelf -> GREEN
    M5 NR not A1 to 4 digits -> UNMEASURABLE   M6 A1b's seed = the default -> UNMEASURABLE
    M7 A1b without a seed line -> UNMEASURABLE M8 A1b log missing -> UNMEASURABLE
    M9 NS inside A1 - 0.02 but not min - 0.02 -> GREEN (NC uses the min)
    M10 V2 and NC red -> RED (V2 NC)       M11 an A4 node on another seed -> UNMEASURABLE
    M12 A1b seed 0 (st_init turns it into 0xBABE0001) -> UNMEASURABLE
    M13 the smoke (--arms A1,A1b,A4 --shelves a) -> SMOKE
    M14 NR is 1 node: a stray NR-a-n2 log is not read -> GREEN
    M15 A1b a little worse than A1 (2.503): the min is A1, A4 inside -> GREEN"""
    L2 = ("--live2",)
    case("M1", good2(), "GREEN", L2)
    l = good2(); set_one(l, "A1b-a-n1.log", 2.46); case("M2", l, "RED (V2)", L2)
    l = good2(); set_one(l, "A1b-a-n1.log", 2.47); set_one(l, "A1b-b-n1.log", 2.47); case("M3a", l, "GREEN", L2)
    set_arm2(l, "A4", "b", 2.4501); case("M3b", l, "RED (V2)", L2)
    l = good2(); set_arm2(l, "NS", "a", 2.45); set_arm2(l, "NS", "b", 2.45); case("M4a", l, "RED (NC)", L2)
    l = good2(); set_arm2(l, "NS", "a", 2.45); case("M4b", l, "GREEN", L2)
    l = good2(); set_one(l, "NR-b-n1.log", 2.5001); case("M5", l, "UNMEASURABLE", L2)
    l = good2(); l["A1b-a-n1.log"] = seeded(node_log(2.52), SEED0); case("M6", l, "UNMEASURABLE", L2)
    l = good2(); l["A1b-b-n1.log"] = node_log(2.52); case("M7", l, "UNMEASURABLE", L2)
    l = good2(); del l["A1b-a-n1.log"]; case("M8", l, "UNMEASURABLE", L2)
    l = good2()
    for s in "ab":
        set_one(l, "A1b-%s-n1.log" % s, 2.47); set_arm2(l, "NS", s, 2.47)
    case("M9", l, "GREEN", L2)
    l = good2(); set_arm2(l, "A4", "a", 2.49); set_arm2(l, "NS", "a", 2.40); set_arm2(l, "NS", "b", 2.40); case("M10", l, "RED (V2 NC)", L2)
    l = good2(); l["A4-b-n3.log"] = seeded(node_log(2.45, ranks=[(g, 2) for g in GENS]), SEED1); case("M11", l, "UNMEASURABLE", L2)
    l = good2(); l["A1b-a-n1.log"] = seeded(node_log(2.52), 0); case("M12", l, "UNMEASURABLE", L2)
    sm = {k: v for k, v in good2().items() if k.startswith(("A1-a-", "A1b-a-", "A4-a-"))}
    case("M13", sm, "SMOKE", L2 + ("--arms", "A1,A1b,A4", "--shelves", "a"))
    l = good2(); l["NR-a-n2.log"] = "garbage\n"; case("M14", l, "GREEN", L2)
    l = good2(); set_one(l, "A1b-a-n1.log", 2.503); case("M15", l, "GREEN", L2)


def main():
    case("L1", good(), "GREEN")
    l = good(); set_arm(l, "A4", "b", 2.481); case("L2", l, "RED (V)")
    l = good(); set_arm(l, "A4", "a", 2.48); set_arm(l, "A4", "b", 2.48); case("L3a", l, "GREEN")
    l = good(); set_arm(l, "A4", "b", 2.4801); case("L3b", l, "RED (V)")
    l = good(); set_arm(l, "NS", "a", 2.45); set_arm(l, "NS", "b", 2.45); case("L4a", l, "RED (NC)")
    l = good(); set_arm(l, "NS", "a", 2.45); case("L4b", l, "GREEN")
    l = good(); set_arm(l, "NR", "a", 2.40); set_arm(l, "NR", "b", 2.40); case("L5", l, "RED (NC)")
    l = good(); l["A4-a-n3.log"] = node_log(2.45, passes=N - 1, ranks=[(g, 2) for g in GENS]); case("L6", l, "UNMEASURABLE")
    l = good(); l["NR-b-n2.log"] = node_log(2.50, drawn=int(N * 0.2)); case("L7", l, "UNMEASURABLE")
    l = good()
    for k in range(4):   # gens 100-101 collide: ranks 0 0 1 1
        r = [(g, (k // 2) if g < 102 else k) for g in GENS]
        l["A4-a-n%d.log" % (k + 1)] = node_log(2.45, ranks=r)
    case("L8a", l, "UNMEASURABLE")
    l = good()
    for k in range(4):   # only gen 100 collides: 4 of 5
        r = [(g, (k // 2) if g == 100 else k) for g in GENS]
        l["A4-a-n%d.log" % (k + 1)] = node_log(2.45, ranks=r)
    case("L8b", l, "GREEN")
    l = good(); del l["A4-b-n4.log"]; case("L9", l, "UNMEASURABLE")
    l = good(); l["A1-a-n1.log"] = node_log(2.50, held=False); case("L10", l, "UNMEASURABLE")
    l = good()
    l["A4-a-n1.log"] = node_log(2.44, ranks=[(g, 0) for g in GENS])   # the best node is inside the line
    for k in (2, 3, 4):
        l["A4-a-n%d.log" % k] = node_log(2.50, ranks=[(g, k - 1) for g in GENS])
    case("L11", l, "RED (V)")   # the mean (2.44 + 3 * 2.50) / 4 = 2.485 > 2.48
    l = good()
    for s in "ab":
        for k in range(4):
            l["A4-%s-n%d.log" % (s, k + 1)] = node_log(2.50, ranks=[(g, k) for g in GENS], gen_held=2.10)
    case("L12", l, "RED (V)")
    l = good()
    for k in range(4):
        l["A4-a-n%d.log" % (k + 1)] = node_log(2.45, ranks=[(g, min(k, 2)) for g in GENS], n=3)
    case("L13", l, "UNMEASURABLE")
    l = good(); set_arm(l, "A4", "a", 2.49); set_arm(l, "NR", "a", 2.40); set_arm(l, "NR", "b", 2.40); case("L14", l, "RED (V NC)")
    l = good(); l["NS-a-n1.log"] = node_log(2.50, held_file="other.txt", ranks=[(g, 0) for g in GENS]); case("L15", l, "UNMEASURABLE")
    l = good()
    t = node_log(2.45, ranks=[])
    for g in GENS:
        t += "[b6s6-rank] auto gen %d rank 1 n 4\n" % g
    l["A4-b-n2.log"] = t
    case("L18", l, "UNMEASURABLE")
    l = good()   # the smoke of 12-14: two whole gens, the third merged by node 3 only
    for k in range(4):
        gs = [100, 101, 102] if k == 2 else [100, 101]
        l["A4-a-n%d.log" % (k + 1)] = node_log(2.45, ranks=[(g, k) for g in gs])
    case("L19", l, "GREEN")
    sm = {k: v for k, v in good().items() if k.startswith(("A1-a-", "A4-a-"))}
    case("L16", sm, "SMOKE", ("--arms", "A1,A4", "--shelves", "a"))
    sm["A4-a-n2.log"] = node_log(2.45, passes=N - 5, ranks=[(g, 1) for g in GENS])
    case("L17", sm, "UNMEASURABLE", ("--arms", "A1,A4", "--shelves", "a"))
    live2_cases()
    print("[b6l-self] %s" % ("ALL PASS" if fails == 0 else "RED (%d)" % fails))
    return 0 if fails == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
