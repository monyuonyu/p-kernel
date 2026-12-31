#!/usr/bin/env python3
"""b7_learn_run.py - B7's first learning step from the teacher's text to the
table of pass and fail (research/b7-learn1.md §3; the lines are those of
conversation-continues.md §4 through b7_measure.py, not changed here).

  b7_learn_run.py freeze <convs.jsonl> <progress.json> <manifest.json>
      The generation's output becomes the input of one run: refused (exit 3)
      unless the progress says kept_bytes >= NEED (300 KB, memo §5), the file
      holds exactly progress' kept conversations and their rendered bytes add
      up to kept_bytes. Writes the sha256, the count and the bytes.
  b7_learn_run.py run <manifest.json> <work> [--tiers S,M] [--jobs N]
                      [--seqlen 2..256] [--rounds 1..64]
      (defaults 32 and 1 = memo §3; 256 is research/b7-window.md, the lines
      are the same at any window)
      Refused (exit 3) when the manifest's need is under NEED or the file is
      not the one frozen (sha256, count, bytes). Then
        select -> separate -> text, N1 (seed N1_SEED) -> text
        the gate on both texts: RED -> exit 1, nothing learns
        S and M from the birth seed 0x0BABE, 1 round, lr 0.001, seqlen 32
        (b7_train.c = the product's `baby 1 0.001 32` on that text), and the
        same on the N1 text
        b7_measure.arm on the bundle for S0 M0 (fresh), S1 M1, SN1 MN1; an arm
        over C1 is made again from BIRTH2 and measured (memo §3)
        the table: <work>/table.json and table.md
  b7_learn_run.py selftest [nc-gate|nc-sha|nc-need|nc-n1|nc-birth2]
      made-up conversations and a made-up bundle only (never the real ones);
      exit 0 = ALL PASS (an nc-* turns its own items red).

verdict(), the rule (memo §3): an arm "learned" only when
  C1: M1 >= 35 and M2 >= 8, and the 3-exchange share >= 53.2 % at both
  generation seeds, and its N1 arm has M2 < 8 and is not >= 53.2 % at both,
  and the BIRTH2 arm also passes C1 and 53.2 % at both.
"""
import hashlib
import json
import os
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import b7_conv as C          # noqa: E402
import b7_learn as L         # noqa: E402
import b7_measure as Me      # noqa: E402
import b7_student as W       # noqa: E402

NEED = 300000            # bytes of kept conversations (memo §5), not lowered
N1_SEED = 1
BIRTH = 0x0BABE          # the product's STUDENT_SEED
BIRTH2 = 0x0B7B7         # the second birth seed (memo §3: after C1), fixed here
ROUNDS, LR, SEQLEN = 1, "0.001", 32
TRAIN_C = os.path.join(HERE, "b7_train.c")
NC = os.environ.get("B7R_NC", "")


class Refused(Exception):
    pass


def sha_file(p):
    with open(p, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def conv_bytes(convs):
    return sum(len(L.render(c)) for c in convs)


def freeze(convs_path, progress_path, manifest_path, need=NEED):
    with open(progress_path) as f:
        pr = json.load(f)
    convs = L._load_jsonl(convs_path)
    nb = conv_bytes(convs)
    if pr.get("kept_bytes", 0) < need and NC != "nc-need":
        raise Refused("kept_bytes %d is under %d: generate more (--resume), do not lower it" % (
            pr.get("kept_bytes", 0), need))
    if len(convs) != pr.get("kept") or nb != pr.get("kept_bytes"):
        raise Refused("the file has %d conversations / %d bytes, the progress says %s / %s" % (
            len(convs), nb, pr.get("kept"), pr.get("kept_bytes")))
    m = {"convs": os.path.abspath(convs_path), "sha256": sha_file(convs_path), "n": len(convs),
         "bytes": nb, "need": need, "seed": pr.get("seed"), "prompt_sha256": pr.get("prompt_sha256"),
         "tags_sha256": pr.get("tags_sha256")}
    with open(manifest_path, "w") as f:
        json.dump(m, f, indent=1, sort_keys=True)
    return m


def verify(manifest, need=NEED):
    if manifest.get("need", 0) < need and NC != "nc-need":
        raise Refused("the manifest's need %s is under %d" % (manifest.get("need"), need))
    p = manifest["convs"]
    if NC != "nc-sha" and sha_file(p) != manifest["sha256"]:
        raise Refused("%s is not the file frozen (sha256)" % p)
    convs = L._load_jsonl(p)
    if len(convs) != manifest["n"] or conv_bytes(convs) != manifest["bytes"]:
        raise Refused("%s: count or bytes differ from the manifest" % p)
    if manifest["bytes"] < need and NC != "nc-need":
        raise Refused("%d bytes is under %d" % (manifest["bytes"], need))
    return convs


def c1(a):
    return a["M1"] >= 35.0 and a["M2"] >= 8.0


def full_both(a):
    return min(a["M3_seed1"]["full_pct"], a["M3_seed2"]["full_pct"]) >= Me.RULE_BEST + Me.LEARN_MARGIN


def verdict(arms):
    """arms: name -> b7_measure.arm result. Rows for each taught arm X (S1, M1)
    with its N1 arm XN1 and, when measured, its second birth X2."""
    rows = []
    for t in ("S", "M"):
        x, n = arms.get(t + "1"), arms.get(t + "N1")
        if x is None:
            continue
        x2 = arms.get(t + "2")
        r = {"tier": t, "C1": c1(x), "full53": full_both(x),
             "C2": all(x["M3_seed%d" % s]["median"] >= 1 for s in (1, 2)),
             "C3": all(x["M3_seed%d" % s]["full_pct"] >= 50.0 for s in (1, 2)),
             "N1_M2_under8": n is not None and n["M2"] < 8.0,
             "N1_full53": n is not None and full_both(n),
             "birth2": None if x2 is None else (c1(x2) and full_both(x2))}
        ok = r["C1"] and r["full53"] and r["N1_M2_under8"] and not r["N1_full53"]
        if NC == "nc-n1":
            ok = r["C1"] and r["full53"]
        if NC != "nc-birth2":
            ok = ok and r["birth2"] is True
        r["learned"] = ok
        rows.append(r)
    return rows


def build_train(out_dir, nc=None):
    exe = os.path.join(out_dir, "b7_train" + ("_" + nc if nc else ""))
    cmd = [os.environ.get("CC", "cc")] + W.CFLAGS + (["-DB7T_NC_NOSTEP"] if nc == "nostep" else []) + \
        [TRAIN_C, W.STUDENT_C, "-lm", "-o", exe]
    subprocess.check_call(cmd)
    return exe


def train(exe, tier, seed, text, blob, seqlen=SEQLEN, rounds=ROUNDS):
    if NC == "nc-seqlen":
        seqlen, rounds = SEQLEN, ROUNDS
    t0 = time.time()
    r = subprocess.run([exe, tier, str(seed), text, str(rounds), LR, str(seqlen), blob],
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if r.returncode != 0:
        raise RuntimeError("b7_train %s: rc %d %s" % (tier, r.returncode, r.stderr.decode()[-200:]))
    w = r.stdout.decode().split()
    return {"tier": tier, "seed": seed, "blob": blob, "blob_sha256": sha_file(blob),
            "seqlen": seqlen, "rounds": rounds,
            "held_before": float(w[8]), "held_after": float(w[10]), "windows": int(w[12]),
            "train_s": round(time.time() - t0, 1)}


def prepare(convs, work, bundle=None, separate=L.separate):
    """select -> separate -> text, and the N1 text. Returns (text, n1text, counts)."""
    kept, why = L.select(convs)
    sep, nsep = separate(kept, bundle)
    text, n1text = os.path.join(work, "learn.txt"), os.path.join(work, "n1.txt")
    for path, cs in ((text, sep), (n1text, L.n1(sep, N1_SEED))):
        with open(path, "wb") as f:
            for c in cs:
                f.write(L.render(c))
    return text, n1text, {"in": len(convs), "select_kept": len(kept), "select_why": why,
                          "separated": nsep, "learn": len(sep)}


def run(manifest_path, work, bundle=None, need=NEED, tiers=("S", "M"), jobs=2,
        separate=L.separate, measure=None, train_exe=None, seqlen=SEQLEN, rounds=ROUNDS):
    if NC == "nc-seqlen":
        seqlen, rounds = SEQLEN, ROUNDS
    with open(manifest_path) as f:
        man = json.load(f)
    convs = verify(man, need)
    os.makedirs(work, exist_ok=True)
    res = {"manifest": man, "bundle_sha256": sha_file(bundle or C.BUNDLE), "started": time.time(),
           "seqlen": seqlen, "rounds": rounds}
    text, n1text, res["counts"] = prepare(convs, work, bundle, separate)
    res["text_sha256"], res["n1_sha256"] = sha_file(text), sha_file(n1text)
    g = 0 if NC == "nc-gate" else L.gate([text, n1text], bundle=bundle)
    res["gate"] = "OK" if g == 0 else "RED"
    out = os.path.join(work, "table.json")
    if g != 0:
        res["learned"] = None
        with open(out, "w") as f:
            json.dump(res, f, indent=1, sort_keys=True)
        print("[b7-run] gate RED: nothing learns")
        return 1
    exe = train_exe or build_train(work)
    bundle_convs = C.load(bundle or C.BUNDLE)
    if measure is None:
        sx = W.build(work)

        def measure(spec):
            return Me.arm(sx, spec, bundle_convs)
    meas = measure
    specs = []
    res["train"] = []
    jobsl = []
    for t in tiers:
        jobsl.append((t + "1", t, BIRTH, text))
        jobsl.append((t + "N1", t, BIRTH, n1text))
    with ThreadPoolExecutor(jobs) as ex:
        tr = list(ex.map(lambda j: (j[0], train(exe, j[1], j[2], j[3], os.path.join(work, j[0] + ".bin"),
                                                seqlen, rounds)), jobsl))
    for name, r in tr:
        r["arm"] = name
        res["train"].append(r)
    for t in tiers:
        specs.append(t + "0:" + t)
    specs += ["%s:%s:%s" % (name, r["tier"], r["blob"]) for name, r in tr]
    with ThreadPoolExecutor(jobs) as ex:
        ms = list(ex.map(meas, specs))
    arms = {m["arm"]: m for m in ms}
    for t in tiers:
        a = arms.get(t + "1")
        if a is not None and c1(a):
            r2 = train(exe, t, BIRTH2, text, os.path.join(work, t + "2.bin"), seqlen, rounds)
            r2["arm"] = t + "2"
            res["train"].append(r2)
            arms[t + "2"] = meas("%s2:%s:%s" % (t, t, r2["blob"]))
    res["arms"] = arms
    res["verdict"] = verdict(arms)
    res["seconds"] = round(time.time() - res.pop("started"), 1)
    with open(out, "w") as f:
        json.dump(res, f, indent=1, sort_keys=True)
    with open(os.path.join(work, "table.md"), "w") as f:
        f.write(table_md(res))
    print("[b7-run] DONE, learned: %s" % ", ".join("%s %s" % (r["tier"], r["learned"]) for r in res["verdict"]))
    return 0


def table_md(res):
    ln = ["seqlen %s, rounds %s" % (res.get("seqlen"), res.get("rounds")), "",
          "| arm | M1 | M2 | M3 s1 med / full | M3 s2 med / full |", "|---|---|---|---|---|"]
    for k in sorted(res["arms"]):
        a = res["arms"][k]
        ln.append("| %s | %.2f | %+.2f | %s / %.1f%% | %s / %.1f%% |" % (
            k, a["M1"], a["M2"], a["M3_seed1"]["median"], a["M3_seed1"]["full_pct"],
            a["M3_seed2"]["median"], a["M3_seed2"]["full_pct"]))
    ln += ["", "| tier | C1 | 53.2 both | C2 | C3 | N1 M2<8 | N1 53.2 | birth2 | learned |",
           "|---|---|---|---|---|---|---|---|---|"]
    for r in res["verdict"]:
        ln.append("| %s | %s | %s | %s | %s | %s | %s | %s | %s |" % (
            r["tier"], r["C1"], r["full53"], r["C2"], r["C3"], r["N1_M2_under8"], r["N1_full53"],
            r["birth2"], r["learned"]))
    return "\n".join(ln) + "\n"


def parse_run_args(rest):
    """--tiers S,M --jobs N --seqlen 2..256 --rounds 1..64 (the product's
    limits: ST_MAXSEQ and the shell's 64 rounds); None when anything is off."""
    a = {"tiers": ("S", "M"), "jobs": 2, "seqlen": SEQLEN, "rounds": ROUNDS}
    rest = list(rest)
    while rest:
        if len(rest) < 2:
            return None
        k, v = rest[0], rest[1]
        try:
            if k == "--tiers":
                a["tiers"] = tuple(v.split(","))
            elif k == "--jobs":
                a["jobs"] = int(v)
            elif k == "--seqlen":
                a["seqlen"] = int(v)
            elif k == "--rounds":
                a["rounds"] = int(v)
            else:
                return None
        except ValueError:
            return None
        rest = rest[2:]
    if not (2 <= a["seqlen"] <= 256 and 1 <= a["rounds"] <= 64 and a["jobs"] >= 1):
        return None
    return a


def main(argv):
    if argv[:1] == ["selftest"]:
        import b7_learn_run_selftest as S
        return S.main(argv[1:])
    try:
        if argv[:1] == ["freeze"] and len(argv) == 4:
            m = freeze(*argv[1:])
            print("[b7-run] frozen: %d conversations, %d bytes, sha256 %s" % (m["n"], m["bytes"], m["sha256"][:16]))
            return 0
        if argv[:1] == ["run"] and len(argv) >= 3:
            a = parse_run_args(argv[3:])
            if a is None:
                print(__doc__)
                return 2
            return run(argv[1], argv[2], **a)
    except Refused as e:
        print("[b7-run] REFUSED: %s" % e)
        return 3
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
