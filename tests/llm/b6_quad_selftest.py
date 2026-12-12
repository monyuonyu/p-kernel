#!/usr/bin/env python3
"""b6_quad_selftest.py - [b6q-self]: the B6 step 5 judge (b6_quad_check.py) on logs made here.

The lines are the ones fixed before any run in
docs/architecture/30-module/research/b6-step5.md section 3. shard2 and same
come from the real copy tests/llm/b6_fixtures/step4-pair (shard 2.3664 /
2.3597, same 2.4801 / 2.4953 at 1.5 MB a node); alone and full6 from
tests/llm/b6_fixtures/step3-m5e-4. The made logs pass every line by default:
shard4 2.3300 / 2.3200 at 1.5 MB a node; no same4 arm (V2 reads the step 4
copy's same, allowed by DET-4's same4 = same).

  Q1   every line passes (no same4 arm) -> ALL PASS
  Q1b  every line passes with same4 arms in the dir (2.4000 / 2.3900) -> ALL PASS
  Q2   an empty dir -> red on ALL-ARMS, G1, DET-4, V1, V2 and NC
  Q3   shard2 handed in as shard4 (the copy's 1.5 MB points) -> red on V1 only
  Q4   the step 4 copy's shard-1 is not the file (sha256) -> red on COPY, V1, V2, NC
  Q4b  the step 3 copy's M-1 is not the file -> red on COPY only (readings only)
  Q5   V1's edge: shard4 = shard2 - 0.02 on both seeds -> ALL PASS;
  Q5b  shard4 = shard2 - 0.0199 on seed 2 -> red on V1 only
  Q6   V2's edge (same4 arms in the dir): same4 = shard4 + 0.02 -> ALL PASS;
  Q6b  same4 = shard4 + 0.0199 on seed 1 -> red on V2 only
  Q7   NC: the same4 arms' points handed in as shard4's (same4 2.3300 / 2.3200,
       below V1's line) -> red on V2 only
  Q7b  NC with the copy's same as shard4 (no same4 arm) -> red on V1 and V2
  Q8   DET-4: det-shard2-1 differs from det-shard-1 in one digit -> red on DET-4 only
  Q8b  DET-4: det-same4-2 differs from det-same-2 (no same4 arm) -> red on DET-4,
       V2 and NC (V2 may not read the copy's same)
  Q8c  DET-4: det-shard2-1 is det-shard-1 copied (head mode=shard) -> red on DET-4 only
  Q8d  DET-4: det-shard2-2 missing -> red on DET-4 only
  Q9   shard4-2 without its 1.5 MB point -> red on ALL-ARMS, G1, V1, V2
  Q10  shard4-1's head says starts=0,0,0,0 -> red on ALL-ARMS and G1
  Q11  shard4-1's head says mode=shard (two nodes) -> red on ALL-ARMS and G1
  Q12  a point with wins=330 -> red on G1 only
  Q13  shard4-1 at lr 1e-3 -> red on ALL-ARMS and G1
  Q14  shard4-1 merged 31 times by 1.5 MB -> red on ALL-ARMS and G1
  Q15  --smoke on smoke-sized logs -> SMOKE PASS (V1, V2, NC not judged)
  Q15b the same logs without --smoke -> red on ALL-ARMS, G1, V1, V2
  Q16  a same4 arm built plain (no B5S_NC_ZERO) -> red on ALL-ARMS and G1

  b6_quad_selftest.py           exit 0 = ALL PASS
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
COPY4 = os.path.join(HERE, "b6_fixtures", "step4-pair")
COPY3 = os.path.join(HERE, "b6_fixtures", "step3-m5e-4")
JUDGE = os.path.join(HERE, "b6_quad_check.py")
fails = []

SHARD2 = {1: 2.3664, 2: 2.3597}      # the step 4 copy at 1.5 MB a node
SAME2 = {1: 2.4801, 2: 2.4953}
SHARD4 = {1: 2.3300, 2: 2.3200}
SAME4 = {1: 2.4000, 2: 2.3900}
CERT = {"pts": [786432, 1572864], "K": 1536, "windows": 196608}
SMOKE = {"pts": [1536, 3072], "K": 3, "windows": 384}
DET = {
    "shard": ("shard", "0,96", 192, "plain", [4.4511, 4.0327]),
    "shard2": ("shard2", "0,96", 192, "plain", [4.4511, 4.0327]),
    "same": ("shard", "0,0", 192, "nc_zero", [4.5300, 4.1500]),
    "same4": ("shard4", "0,0,0,0", 384, "nc_zero", [4.5300, 4.1500]),
}


def item(ok, gid, what):
    print("[b6q-self] %s %s %s" % ("PASS" if ok else "FAIL", gid, what))
    if not ok:
        fails.append(gid)


def starts4(w, zero=False):
    return ",".join("0" if zero else str(r * w // 4) for r in range(4))


def arm_log(path, seed, last, size, mode="shard4", starts=None, build="plain", lr=0.0005,
            drop_last=False, merges_off=0, wins=331):
    """one arm's log; last = bpb at the last point (the earlier point is last + 0.05)"""
    if starts is None:
        starts = starts4(size["windows"], build == "nc_zero")
    lines = ["noise", "[b6p] arm mode=%s seed=%d starts=%s windows=%d K=%d lr=%g build=%s held_windows=331"
             % (mode, seed, starts, size["windows"], size["K"], lr, build)]
    for i, u in enumerate(size["pts"]):
        if drop_last and i == len(size["pts"]) - 1:
            continue
        b = last + (0.05 if i == 0 else 0.0)
        k = u // 32
        m = k // size["K"] - (merges_off if i == len(size["pts"]) - 1 else 0)
        lines.append("[b6p] point U=%d k=%d merges=%d bpb=%.4f held_a=%.4f held_b=%.4f gen=%.4f wins=%d skipped=0"
                     % (u, k, m, b, b + 0.01, b - 0.01, b - 0.3, wins if i == 0 else 331))
    if not drop_last:
        lines.append("[b6p] done")
    with open(path, "w") as fh:
        fh.write("\n".join(lines) + "\n")


def det_log(path, name, seed, bump=0.0, as_name=None, starts_as=None):
    mode, starts, w, build, vals = DET[as_name or name]
    if starts_as:
        starts = starts_as
    lines = ["[b6p] arm mode=%s seed=%d starts=%s windows=%d K=3 lr=0.0005 build=%s held_windows=331"
             % (mode, seed, starts, w, build)]
    for i, u in enumerate(SMOKE["pts"]):
        b = vals[i] + seed * 0.001 + (bump if i == 1 else 0.0)
        lines.append("[b6p] point U=%d k=%d merges=%d bpb=%.4f held_a=%.4f held_b=%.4f gen=%.4f wins=331 skipped=0"
                     % (u, u // 32, u // 32 // 3, b, b - 0.01, b + 0.01, b + 0.1))
    lines.append("[b6p] done")
    with open(path, "w") as fh:
        fh.write("\n".join(lines) + "\n")


def write(d, brk=None, size=CERT, same4=False):
    shard, same = dict(SHARD4), dict(SAME4)
    if brk == "SHARD2":
        shard = dict(SHARD2)
    if brk == "V1EDGE":
        shard = {s: round(SHARD2[s] - 0.02, 4) for s in (1, 2)}
    if brk == "V1OVER":
        shard = {1: SHARD4[1], 2: round(SHARD2[2] - 0.0199, 4)}
    if brk == "V2EDGE":
        same = {s: round(SHARD4[s] + 0.02, 4) for s in (1, 2)}
    if brk == "V2OVER":
        same = {1: round(SHARD4[1] + 0.0199, 4), 2: SAME4[2]}
    if brk == "NC":
        same = dict(SHARD4)
        shard = dict(same)
    if brk == "NCCOPY":
        shard = dict(SAME2)
    for s in (1, 2):
        arm_log(os.path.join(d, "shard4-%d.log" % s), s, shard[s], size,
                mode="shard" if brk == "MODE2" and s == 1 else "shard4",
                starts="0,0,0,0" if brk == "NOSHARD" and s == 1 else None,
                lr=0.001 if brk == "LR" and s == 1 else 0.0005,
                drop_last=brk == "MISS" and s == 2,
                merges_off=1 if brk == "MERGES" and s == 1 else 0,
                wins=330 if brk == "WINS" and s == 1 else 331)
        if same4:
            arm_log(os.path.join(d, "same4-%d.log" % s), s, same[s], size,
                    build="plain" if brk == "SAMEPLAIN" and s == 1 else "nc_zero",
                    starts="0,0,0,0")
        for n in ("shard", "shard2", "same", "same4"):
            p = os.path.join(d, "det-%s-%d.log" % (n, s))
            if brk == "DETMISS" and n == "shard2" and s == 2:
                continue
            bump = 0.0001 if (brk == "DETDIG" and n == "shard2" and s == 1) or \
                             (brk == "DETSAME" and n == "same4" and s == 2) else 0.0
            as_name = "shard" if brk == "DETCOPY" and n == "shard2" and s == 1 else None
            # DETSEED: every det-*-2 is det-*-1 copied (audit-282: seed 1's
            # evidence stood for seed 2); DETSTART: det-same4-1 sharded
            ds = 1 if brk == "DETSEED" and s == 2 else s
            st = starts4(DET["same4"][2]) if brk == "DETSTART" and n == "same4" and s == 1 else None
            det_log(p, n, ds, bump, as_name, st)


def judge(d, copy4=COPY4, copy3=COPY3, smoke=False):
    if not os.path.exists(JUDGE):
        return None, "", ["no judge"]
    cmd = [sys.executable, JUDGE, d, "--copy4", copy4, "--copy3", copy3] + (["--smoke"] if smoke else [])
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
    last = p.stdout.strip().splitlines()[-1] if p.stdout.strip() else ""
    m = re.match(r"^\[b6-quad\] RED \((.*)\)$", last)
    red = sorted(m.group(1).split()) if m else []
    return p.returncode, last, red


def case(gid, what, brk=None, want_red=(), bad=None, smoke=False, size=CERT, empty=False, same4=False):
    with tempfile.TemporaryDirectory() as d:
        if not empty:
            write(d, brk, size, same4)
        c4, c3 = COPY4, COPY3
        if bad in ("COPY4", "COPY3"):
            src, f = (COPY4, "shard-1.log") if bad == "COPY4" else (COPY3, "M-1.log")
            c = os.path.join(d, "copy")
            shutil.copytree(src, c)
            with open(os.path.join(c, f), "a") as fh:
                fh.write("one more line\n")
            if bad == "COPY4":
                c4 = c
            else:
                c3 = c
        rc, last, red = judge(d, c4, c3, smoke)
    if rc is None:
        item(False, gid, what + " (no judge: %s)" % JUDGE)
        return
    want = sorted(want_red)
    if not want:
        ok = rc == 0 and last in ("[b6-quad] ALL PASS", "[b6-quad] SMOKE PASS")
    else:
        ok = rc != 0 and red == want
    item(ok, gid, "%s -> %s (rc %s, %s)" % (what, "ALL PASS" if not want else "red on " + " ".join(want), rc, last))


def main():
    case("Q1", "every line passes")
    case("Q1b", "every line passes, same4 arms in the dir", same4=True)
    case("Q2", "an empty dir", empty=True, want_red=("ALL-ARMS", "G1", "DET-4", "V1", "V2", "NC"))
    case("Q3", "shard2 handed in as shard4", "SHARD2", ("V1",))
    case("Q4", "the step 4 copy's shard-1 is not the file", bad="COPY4", want_red=("COPY", "V1", "V2", "NC"))
    case("Q4b", "the step 3 copy's M-1 is not the file", bad="COPY3", want_red=("COPY",))
    case("Q5", "V1's edge: shard4 = shard2 - 0.02", "V1EDGE")
    case("Q5b", "V1 over by 0.0001 on seed 2", "V1OVER", ("V1",))
    case("Q6", "V2's edge: same4 = shard4 + 0.02", "V2EDGE", same4=True)
    case("Q6b", "V2 over by 0.0001 on seed 1", "V2OVER", ("V2",), same4=True)
    case("Q7", "NC: the same4 arms' points as shard4's", "NC", ("V2",), same4=True)
    case("Q7b", "NC: the copy's same as shard4", "NCCOPY", ("V1", "V2"))
    case("Q8", "DET-4: det-shard2-1 differs in one digit", "DETDIG", ("DET-4",))
    case("Q8b", "DET-4: det-same4-2 differs in one digit", "DETSAME", ("DET-4", "V2", "NC"))
    case("Q8c", "DET-4: det-shard2-1 is det-shard-1 copied", "DETCOPY", ("DET-4",))
    case("Q8d", "DET-4: det-shard2-2 missing", "DETMISS", ("DET-4",))
    case("Q8e", "DET-4: every det-*-2 is det-*-1 copied (seed 1 for seed 2)", "DETSEED", ("DET-4", "V2", "NC"))
    case("Q8f", "DET-4: det-same4-1 sharded (starts 0,W/4,W/2,3W/4)", "DETSTART", ("DET-4", "V2", "NC"))
    case("Q9", "shard4-2 without its 1.5 MB point", "MISS", ("ALL-ARMS", "G1", "V1", "V2"))
    case("Q10", "shard4-1 not sharded (starts=0,0,0,0)", "NOSHARD", ("ALL-ARMS", "G1"))
    case("Q11", "shard4-1 is two nodes (mode=shard)", "MODE2", ("ALL-ARMS", "G1"))
    case("Q12", "a point with wins=330", "WINS", ("G1",))
    case("Q13", "shard4-1 at lr 1e-3", "LR", ("ALL-ARMS", "G1"))
    case("Q14", "shard4-1 merged 31 times by 1.5 MB", "MERGES", ("ALL-ARMS", "G1"))
    case("Q15", "--smoke on smoke-sized logs", smoke=True, size=SMOKE)
    case("Q15b", "smoke-sized logs without --smoke", size=SMOKE, want_red=("ALL-ARMS", "G1", "V1", "V2"))
    case("Q16", "same4-1 built without B5S_NC_ZERO", "SAMEPLAIN", ("ALL-ARMS", "G1"), same4=True)
    print("[b6q-self] %s" % ("ALL PASS" if not fails else "FAIL (" + " ".join(fails) + ")"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
