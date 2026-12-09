#!/usr/bin/env python3
"""b6_selftest.py - [b6-self]: the B6 judge (b6_curve_check.py) is checked on logs made here.

The lines are the ones fixed before any run in
docs/architecture/30-module/research/b6-entry.md section 3:

  J1  logs where every line passes -> the judge says ALL PASS
  J2  M seed 2 gains only 0.09 from 1.5 MB to 6 MB -> red on E1 only
  J3  S seed 1 at 6 MB closes the size gap (M-S -0.08 vs -0.10 at 1.5 MB) -> red on E2 only
  J4  M-freeze keeps learning after 1.5 MB (E1 would pass on it) -> red on NC1 only
  J5  NC2: the S logs handed in as the M logs (head says M) -> red on E1 and E2
  J6  one arm's log missing (M-freeze) -> red on ALL-ARMS, G1 and NC1
  J7  M-freeze's head says mode=plain -> red on ALL-ARMS, G1 and NC1 (not a freeze arm,
      so it cannot be the negative control)
  J8  a skipped held window on S-2 -> red on G1 only
  J9  M-rep4 missing a U point -> red on ALL-ARMS and G1 (rep4 is a reading, not a gate)
  J10 the M-S gap opens by 0.02 only (seed 1) -> red on E2 only (the 0.03 margin)
  J11 the gap closes on seed 2 only -> red on E2 only (E2 reads both seeds)
  J12 M-2 printed every point but not "done" -> red on ALL-ARMS and G1 (audit-262)
  J13 every head says held_windows=330 and every point wins=330 -> red on G1 only
      (a different held text; audit-262)
  Step 2 (research/b6-step2.md sections 3 and 4b):
  J14 the real step 1 logs (b6_fixtures/step1-lr3e-3, lr 3e-3, heads without lr=)
      -> red on ST only (M-1 +0.165 from 1.5 to 3 MB); E1 and E2 are not judged
  J15 S-1 gets worse by 0.019 from 1.5 to 3 MB -> ALL PASS; by 0.021 -> red on ST only
  J16 heads without lr= (the step 1 form) -> ALL PASS (read as 3e-3)
  J17 no M-rep4 log (not in the default arms since step 2) -> ALL PASS
  J18 M-2 trained at another lr -> red on ALL-ARMS and G1
  J19 S-1 gets worse by 0.021 from 3 to 6 MB -> red on ST only (ST reads both
      pairs; audit-269: a judge that read only 1.5 -> 3 MB passed J1..J18)
  J20 an old M-rep4 log (no lr=, 3e-3) next to lr=0.001 arms -> red on ALL-ARMS
      and G1 (audit-269: reading old heads as 1e-3 passed J1..J18)

  b6_selftest.py           exit 0 = ALL PASS
"""
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
US = [1572864, 3145728, 6291456]
fails = []

# bpb on b1_held at U = 1.5, 3, 6 MB. M gains 0.15, S 0.03; M-S goes from -0.10 to -0.22.
BASE = {
    "S-1": [3.50, 3.48, 3.47], "S-2": [3.51, 3.49, 3.48],
    "M-1": [3.40, 3.30, 3.25], "M-2": [3.41, 3.31, 3.26],
    "M-rep4": [3.40, 3.32, 3.28], "M-freeze": [3.40, 3.40, 3.40],
}
HEAD = {"S-1": ("S", 1, "plain"), "S-2": ("S", 2, "plain"), "M-1": ("M", 1, "plain"),
        "M-2": ("M", 2, "plain"), "M-rep4": ("M", 1, "rep4"), "M-freeze": ("M", 1, "freeze")}


def item(ok, gid, what):
    print("[b6-self] %s %s %s" % ("PASS" if ok else "FAIL", gid, what))
    if not ok:
        fails.append(gid)


def write_logs(d, brk=None):
    vals = {k: list(v) for k, v in BASE.items()}
    head = dict(HEAD)
    us_of = {k: list(US) for k in BASE}
    if brk == "E1":
        vals["M-2"][2] = 3.32           # 3.41 -> 3.32 = -0.09; M-S at 6 MB -0.16 still <= -0.13
    if brk == "E2":
        vals["S-1"][2] = 3.33           # M-S at 6 MB 3.25-3.33 = -0.08 > -0.10-0.03
    if brk == "E2M":
        vals["S-1"][2] = 3.37           # the gap opens by 0.02 only (-0.10 -> -0.12): the 0.03 margin bites
    if brk == "E2b":
        vals["S-2"][2] = 3.34           # seed 2 only: M-S at 6 MB 3.26-3.34 = -0.08 (E2 reads both seeds)
    if brk == "NC1":
        vals["M-freeze"] = [3.40, 3.30, 3.25]
    if brk == "NC2":
        vals["M-1"], vals["M-2"] = list(vals["S-1"]), list(vals["S-2"])
    if brk == "HEAD":
        head["M-freeze"] = ("M", 1, "plain")
    if brk == "REP":
        us_of["M-rep4"] = US[:2]
    if brk == "ST19":
        vals["S-1"][1] = 3.519          # 3.50 -> 3.519 = +0.019: inside the ST line
    if brk == "ST21":
        vals["S-1"][1] = 3.521          # +0.021: over the ST line
    if brk == "ST36":
        vals["S-1"][2] = 3.501          # 3.48 -> 3.501 = +0.021 on the second pair (3 -> 6 MB)
    for name in BASE:
        if brk == "ARMS" and name == "M-freeze":
            continue
        if brk == "NOREP" and name == "M-rep4":
            continue
        t, s, m = head[name]
        hw = 330 if brk == "HW" else 331
        lr = "" if brk == "OLDLR" or (brk == "OLDREP" and name == "M-rep4") else \
            " lr=%g" % (0.0005 if brk == "MIXLR" and name == "M-2" else 0.001)
        lines = ["noise line", "[b6] arm tier=%s seed=%d mode=%s held64=0 held_windows=%d%s" % (t, s, m, hw, lr)]
        for i, u in enumerate(US):
            if u not in us_of[name]:
                continue
            b = vals[name][i]
            skip = 1 if brk == "G1" and name == "S-2" and i == 0 else 0
            lines.append("[b6] point U=%d k=%d bpb=%.4f held_a=%.4f held_b=%.4f gen=%.4f wins=%d skipped=%d"
                         % (u, u // 32, b, b, b, b - 0.4, hw - skip, skip))
        if not (brk == "DONE" and name == "M-2"):
            lines.append("[b6] done")
        with open(os.path.join(d, name + ".log"), "w") as fh:
            fh.write("\n".join(lines) + "\n")


def main():
    cases = [("J1", None, None), ("J2", "E1", ["E1"]), ("J3", "E2", ["E2"]), ("J4", "NC1", ["NC1"]),
             ("J5", "NC2", ["E1", "E2"]), ("J6", "ARMS", ["ALL-ARMS", "G1", "NC1"]),
             ("J7", "HEAD", ["ALL-ARMS", "G1", "NC1"]), ("J8", "G1", ["G1"]), ("J9", "REP", ["ALL-ARMS", "G1"]),
             ("J10", "E2M", ["E2"]), ("J11", "E2b", ["E2"]),
             ("J12", "DONE", ["ALL-ARMS", "G1"]), ("J13", "HW", ["G1"]),
             ("J14", "FIXTURE", ["ST"]), ("J15a", "ST19", None), ("J15b", "ST21", ["ST"]),
             ("J16", "OLDLR", None), ("J17", "NOREP", None), ("J18", "MIXLR", ["ALL-ARMS", "G1"]),
             ("J19", "ST36", ["ST"]), ("J20", "OLDREP", ["ALL-ARMS", "G1"])]
    for jid, brk, want in cases:
        with tempfile.TemporaryDirectory() as d:
            if brk == "FIXTURE":
                d = os.path.join(HERE, "b6_fixtures", "step1-lr3e-3")
            else:
                write_logs(d, brk)
            p = subprocess.run([sys.executable, os.path.join(HERE, "b6_curve_check.py"), d],
                               capture_output=True, text=True)
            red = sorted(re.findall(r"^\[b6-data\] FAIL (\S+)", p.stdout, re.M))
            if brk == "FIXTURE":    # E1 and E2 are printed but not judged while ST is red
                ok = (p.returncode == 1 and red == want
                      and len(re.findall(r"^\[b6-data\] NOT-MEASURED (E1|E2) ", p.stdout, re.M)) == 2)
            elif want is None:
                ok = p.returncode == 0 and "[b6-data] ALL PASS" in p.stdout and not red
            else:
                ok = p.returncode == 1 and red == sorted(want)
            item(ok, jid, "%s -> rc %d, red %s" % ("nothing broken" if brk is None else "break " + brk,
                                                   p.returncode, red))
    print("[b6-self] %s" % ("ALL PASS" if not fails else "RED (" + " ".join(fails) + ")"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
