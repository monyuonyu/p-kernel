#!/usr/bin/env python3
"""b6_pair_selftest.py - [b6p-self]: the B6 step 4 judge (b6_pair_check.py) on logs made here.

The lines are the ones fixed before any run in
docs/architecture/30-module/research/b6-step4.md section 3. alone and full come
from the real copy tests/llm/b6_fixtures/step3-m5e-4 (M-1 2.4826 / 2.3882,
M-2 2.4474 / 2.3728 at 1.5 / 3 MB). The made logs pass every line by default:
shard 2.4300 / 2.4000, same 2.4700 / 2.4400 at 1.5 MB a node.

  P1  every line passes -> ALL PASS
  P2  an empty dir -> red on ALL-ARMS, G1, DET-P, W1, W2 and NC
  P3  alone handed in as shard (shard = the copy's 1.5 MB point) -> red on W1
      only (same is put 0.05 above shard so that W2 holds; P5 and P5b too)
  P4  the copy's M-1 is not the step 3 file (sha256) -> red on COPY, W1 (not
      judged on a wrong copy) only
  P5  W1's edge: shard = alone - 0.03 on both seeds -> ALL PASS;
      shard = alone - 0.0299 on seed 2 -> red on W1 only
  P6  W2's edge: shard = same - 0.02 on both seeds -> ALL PASS;
      same = shard + 0.0199 on seed 1 -> red on W2 only
  P7  NC: the same arms' points handed in as the shard arms' (heads kept) -> red
      on W2 only (same is put at 2.4000 / 2.3700, below alone - 0.03, so that W1 holds)
  P8  DET-P: the curve tool's last point differs in one digit -> red on DET-P
      only; P8b the pair tool's solo log missing -> red on DET-P only
  P9  shard-2 is missing its 1.5 MB point -> red on ALL-ARMS and G1 (and W1, W2:
      not measured)
  P10 shard-1's head says starts=0,0 (no sharding) -> red on ALL-ARMS and G1
  P11 the same arm built without B5S_NC_ZERO (build=plain) -> red on ALL-ARMS and G1
  P12 a point with wins=330 -> red on G1 only
  P13 shard-1 at lr 1e-3 (the copy is 5e-4) -> red on ALL-ARMS and G1
  P14 shard-1 merged 31 times by 1.5 MB -> red on ALL-ARMS and G1
  P15 --smoke on smoke-sized logs -> SMOKE PASS (W1, W2, NC not judged, exit 0);
      the same logs without --smoke -> red on ALL-ARMS, G1, W1, W2 and NC (no 1.5 MB point)

  b6_pair_selftest.py           exit 0 = ALL PASS
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
COPY = os.path.join(HERE, "b6_fixtures", "step3-m5e-4")
JUDGE = os.path.join(HERE, "b6_pair_check.py")
fails = []

ALONE = {1: 2.4826, 2: 2.4474}
SHARD = {1: 2.4300, 2: 2.4000}
SAME = {1: 2.4700, 2: 2.4400}
CERT = {"pts": [786432, 1572864], "K": 1536, "windows": 98304}
SMOKE = {"pts": [1536, 3072], "K": 3, "windows": 192}
CURVE = ["[b6] point U=3072 k=96 bpb=4.1234 held_a=4.1000 held_b=4.1400 gen=4.0000 wins=331 skipped=0",
         "[b6] point U=6144 k=192 bpb=3.9876 held_a=3.9000 held_b=4.0100 gen=3.8000 wins=331 skipped=0",
         "[b6] point U=12288 k=384 bpb=3.7000 held_a=3.6000 held_b=3.8000 gen=3.5000 wins=331 skipped=0"]


def item(ok, gid, what):
    print("[b6p-self] %s %s %s" % ("PASS" if ok else "FAIL", gid, what))
    if not ok:
        fails.append(gid)


def arm_log(d, name, seed, last, size, starts=None, build=None, lr=0.0005, hw=331,
            drop_last=False, merges_off=0, wins=331):
    """one arm's log; last = bpb at the last point (the earlier point is last + 0.05)"""
    if starts is None:
        starts = "0,%d" % (size["windows"] // 2) if name.startswith("shard") else "0,0"
    if build is None:
        build = "plain" if name.startswith("shard") else "nc_zero"
    lines = ["noise", "[b6p] arm mode=shard seed=%d starts=%s windows=%d K=%d lr=%g build=%s held_windows=%d"
             % (seed, starts, size["windows"], size["K"], lr, build, hw)]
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
    with open(os.path.join(d, name + ".log"), "w") as fh:
        fh.write("\n".join(lines) + "\n")


def write(d, brk=None, size=CERT):
    shard, same = dict(SHARD), dict(SAME)
    if brk == "ALONE":
        shard = dict(ALONE)
    if brk == "W1EDGE":
        shard = {s: round(ALONE[s] - 0.03, 4) for s in (1, 2)}
    if brk == "W1OVER":
        shard = {1: SHARD[1], 2: round(ALONE[2] - 0.0299, 4)}
    if brk == "W2EDGE":
        same = {s: round(SHARD[s] + 0.02, 4) for s in (1, 2)}
    if brk == "W2OVER":
        same = {1: round(SHARD[1] + 0.0199, 4), 2: SAME[2]}
    if brk in ("ALONE", "W1EDGE", "W1OVER"):
        same = {s: round(shard[s] + 0.05, 4) for s in (1, 2)}   # W2 holds: only W1 is tried
    if brk == "NC":
        same = {1: 2.4000, 2: 2.3700}                           # below alone - 0.03: W1 holds
        shard = dict(same)
    for s in (1, 2):
        arm_log(d, "shard-%d" % s, s, shard[s], size,
                starts="0,0" if brk == "NOSHARD" and s == 1 else None,
                lr=0.001 if brk == "LR" and s == 1 else 0.0005,
                drop_last=brk == "MISS" and s == 2,
                merges_off=1 if brk == "MERGES" and s == 1 else 0,
                wins=330 if brk == "WINS" and s == 1 else 331)
        arm_log(d, "same-%d" % s, s, same[s], size,
                build="plain" if brk == "SAMEPLAIN" and s == 1 else None)
    curve = list(CURVE)
    with open(os.path.join(d, "detp-pair.log"), "w") as fh:
        fh.write("[b6] solo seed=1 lr=0.0005\n" + "\n".join(curve) + "\n[b6] done\n")
    if brk == "DETP":
        curve[2] = curve[2].replace("bpb=3.7000", "bpb=3.7001")
    with open(os.path.join(d, "detp-curve.log"), "w") as fh:
        fh.write("[b6] arm tier=M seed=1 mode=plain held64=0 held_windows=331 lr=0.0005\n"
                 + "\n".join(curve) + "\n[b6] done\n")
    if brk == "DETPMISS":
        os.remove(os.path.join(d, "detp-pair.log"))


def judge(d, copy=COPY, smoke=False):
    if not os.path.exists(JUDGE):
        return None, "", ["no judge"]
    cmd = [sys.executable, JUDGE, d, "--copy", copy] + (["--smoke"] if smoke else [])
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
    last = p.stdout.strip().splitlines()[-1] if p.stdout.strip() else ""
    m = re.match(r"^\[b6-pair\] RED \((.*)\)$", last)
    red = sorted(m.group(1).split()) if m else []
    return p.returncode, last, red


def case(gid, what, brk=None, want_red=(), copy=None, smoke=False, size=CERT, empty=False):
    with tempfile.TemporaryDirectory() as d:
        if not empty:
            write(d, brk, size)
        c = COPY
        if copy == "BADSHA":
            c = os.path.join(d, "copy")
            shutil.copytree(COPY, c)
            with open(os.path.join(c, "M-1.log"), "a") as fh:
                fh.write("one more line\n")
        rc, last, red = judge(d, c, smoke)
    if rc is None:
        item(False, gid, what + " (no judge: %s)" % JUDGE)
        return
    want = sorted(want_red)
    if not want:
        ok = rc == 0 and last in ("[b6-pair] ALL PASS", "[b6-pair] SMOKE PASS")
    else:
        ok = rc != 0 and red == want
    item(ok, gid, "%s -> %s (rc %s, %s)" % (what, "ALL PASS" if not want else "red on " + " ".join(want), rc, last))


def main():
    case("P1", "every line passes")
    case("P2", "an empty dir", empty=True, want_red=("ALL-ARMS", "G1", "DET-P", "W1", "W2", "NC"))
    case("P3", "alone handed in as shard", "ALONE", ("W1",))
    case("P4", "the copy's M-1 is not the step 3 file", copy="BADSHA", want_red=("COPY", "W1"))
    case("P5", "W1's edge: shard = alone - 0.03", "W1EDGE")
    case("P5b", "W1 over by 0.0001 on seed 2", "W1OVER", ("W1",))
    case("P6", "W2's edge: shard = same - 0.02", "W2EDGE")
    case("P6b", "W2 over by 0.0001 on seed 1", "W2OVER", ("W2",))
    case("P7", "NC: the same arms' points as the shard arms'", "NC", ("W2",))
    case("P8", "DET-P: the curve tool differs in one digit", "DETP", ("DET-P",))
    case("P8b", "DET-P: the pair tool's solo log missing", "DETPMISS", ("DET-P",))
    case("P9", "shard-2 without its 1.5 MB point", "MISS", ("ALL-ARMS", "G1", "W1", "W2"))
    case("P10", "shard-1 not sharded (starts=0,0)", "NOSHARD", ("ALL-ARMS", "G1"))
    case("P11", "same-1 built without B5S_NC_ZERO", "SAMEPLAIN", ("ALL-ARMS", "G1"))
    case("P12", "a point with wins=330", "WINS", ("G1",))
    case("P13", "shard-1 at lr 1e-3", "LR", ("ALL-ARMS", "G1"))
    case("P14", "shard-1 merged 31 times by 1.5 MB", "MERGES", ("ALL-ARMS", "G1"))
    case("P15", "--smoke on smoke-sized logs", smoke=True, size=SMOKE)
    case("P15b", "smoke-sized logs without --smoke", size=SMOKE, want_red=("ALL-ARMS", "G1", "W1", "W2", "NC"))
    print("[b6p-self] %s" % ("ALL PASS" if not fails else "FAIL (" + " ".join(fails) + ")"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
