#!/usr/bin/env python3
"""b7_learn_run_selftest.py - the self-test of b7_learn_run.py, on made-up
conversations and a made-up bundle (b7_student.CONVS) only: the real bundle
and the real teacher's text are never read, and nothing is scored on them.

  R1 freeze refuses kept_bytes under the need, a file with one conversation
     less than the progress, and bytes that differ; takes the right one
  R2 run refuses a changed file (1 byte, the same count), a manifest whose
     need is under NEED (300000, the CLI) and a file under it
  R3 a RED gate (a 24-byte run of a bundle utterance in the text, separate
     bypassed) stops before learning: rc 1, no blob, table.json says RED
  R4 verdict at the lines: M1 35 / 34.99, M2 8 / 7.99, 53.2 / 53.19 at either
     seed, N1 M2 7.99 / 8, N1 at 53.2 both, BIRTH2 failed or not measured
  R5 b7_train: under 3 windows refused (rc 3), the same twice gives the same
     blob, the blob is not the birth's and its held loss went down
  R6 the whole run on S with the made-up texts (need lowered for the test
     only): gate OK, S0 S1 SN1 measured, a verdict row, S1 and SN1 differ

  modes: nc-gate (R3 red), nc-sha (R2 red), nc-need (R1 R2 red), nc-n1 and
  nc-birth2 (R4 red), nc-nostep (b7_train without the Adam step: R5 R6 red)
"""
import copy
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

NC_REDS = {"nc-gate": ["R3"], "nc-sha": ["R2"], "nc-need": ["R1", "R2"], "nc-n1": ["R4"],
           "nc-birth2": ["R4"], "nc-nostep": ["R5", "R6"]}

WORDS = ["みかん", "かさ", "ほん", "いす", "つくえ", "まど", "くつ", "ぼうし", "かばん", "はさみ",
         "えんぴつ", "ちゃわん", "おなべ", "やかん", "まくら", "ふとん", "せっけん", "たおる",
         "かがみ", "とけい", "でんわ", "てがみ", "きって", "ふうとう", "のり", "ほうき"]
SAY = ["どこに置いた", "きのう買った", "少し古いね", "色がいいね", "重たいよ", "小さいね",
       "あとで見る", "ここにある", "借りてもいい", "もう一つ要る", "洗っておく", "しまっておく"]


def fake_convs(n, salt=0):
    out = []
    for i in range(n):
        k = (i * 7 + salt) % len(WORDS)
        t, o, o2 = WORDS[k], WORDS[(k + 3) % len(WORDS)], WORDS[(k + 11) % len(WORDS)]
        s1, s2 = SAY[(i + salt) % len(SAY)], SAY[(i * 5 + 2 + salt) % len(SAY)]
        out.append({"id": i, "tag": t, "other": o, "other2": o2, "turns": [
            {"a": "%s%sと%s%d" % (t, o, o2, i), "b": s1},
            {"a": "%s%d" % (s2, i), "b": "そうだね%d" % (i % 10)},
            {"a": "%sは何？" % SAY[i % len(SAY)][:2], "b": "%sだよ" % t}]})
    return out


def write_gen(d, convs, L, kept_bytes=None, kept=None):
    p = os.path.join(d, "convs.jsonl")
    L._save_jsonl(p, convs)
    pr = {"kept": len(convs) if kept is None else kept, "seed": 1, "prompt_sha256": "x", "tags_sha256": "y",
          "kept_bytes": sum(len(L.render(c)) for c in convs) if kept_bytes is None else kept_bytes}
    q = p + ".progress.json"
    with open(q, "w") as f:
        json.dump(pr, f)
    return p, q


def arm(name, m1, m2, f1, f2, med=1):
    return {"arm": name, "M1": m1, "M2": m2,
            "M3_seed1": {"median": med, "full_pct": f1}, "M3_seed2": {"median": med, "full_pct": f2}}


def main(argv):
    mode = argv[0] if argv else ""
    if mode and mode not in NC_REDS:
        print(__doc__)
        return 2
    os.environ["B7R_NC"] = mode if mode != "nc-nostep" else ""
    import b7_learn as L
    import b7_learn_run as R
    import b7_student as W
    R.NC = os.environ["B7R_NC"]
    res = {}

    def say(t, ok, msg):
        res[t] = res.get(t, True) and ok
        print("[b7-run-selftest] %s %s %s" % (t, "PASS" if ok else "FAIL", msg))

    def refused(f, *a, **k):
        try:
            f(*a, **k)
            return False
        except R.Refused:
            return True

    with tempfile.TemporaryDirectory() as d:
        bundle = os.path.join(d, "bundle.jsonl")
        L._save_jsonl(bundle, W.CONVS)
        convs = fake_convs(60)
        nb = sum(len(L.render(c)) for c in convs)

        # R1
        g = os.path.join(d, "g1")
        os.makedirs(g)
        p, q = write_gen(g, convs, L)
        man = os.path.join(g, "m.json")
        a = refused(R.freeze, p, q, man, need=nb + 1)
        p2, q2 = write_gen(g, convs, L, kept=len(convs) + 1)
        b = refused(R.freeze, p2, q2, man, need=10)
        p3, q3 = write_gen(g, convs, L, kept_bytes=nb + 1)
        c = refused(R.freeze, p3, q3, man, need=10)
        p, q = write_gen(g, convs, L)
        m = R.freeze(p, q, man, need=nb)
        say("R1", a and b and c and m["bytes"] == nb and m["n"] == 60,
            "under the need refused %s, one conversation less %s, bytes differ %s, the right one %d B" % (a, b, c, m["bytes"]))

        # R2
        with open(man) as f:
            mm = json.load(f)
        ok_plain = not refused(R.verify, mm, need=nb)
        cli = refused(R.verify, mm)                       # NEED = 300000
        low = dict(mm, need=nb - 1)
        need_low = refused(R.verify, low, need=nb)
        ch = copy.deepcopy(convs)
        ch[5]["turns"][1]["b"] = "そうだね6"   # was そうだね5: same count, same bytes
        L._save_jsonl(p, ch)
        same_len = sum(len(L.render(x)) for x in ch) == nb
        sha = refused(R.verify, mm, need=nb)
        L._save_jsonl(p, convs)
        say("R2", ok_plain and cli and need_low and sha and same_len and R.NEED == 300000,
            "the frozen file passes %s; NEED %d refuses it %s; a need under it %s; one changed letter %s" % (
                ok_plain, R.NEED, cli, need_low, sha))

        # R3: the gate stops before learning
        g3 = os.path.join(d, "g3")
        os.makedirs(g3)
        leak = copy.deepcopy(convs)
        leak[7]["turns"][0]["a"] = W.CONVS[0]["turns"][0]["a"]   # 33 bytes of a bundle utterance
        p, q = write_gen(g3, leak, L)
        man3 = os.path.join(g3, "m.json")
        R.freeze(p, q, man3, need=10)
        w3 = os.path.join(g3, "w")
        calls = []
        try:
            rc = R.run(man3, w3, bundle=bundle, need=10, tiers=("S",), separate=lambda k, b: (k, 0),
                       train_exe="/nonexistent/b7_train", measure=lambda s: calls.append(s))
        except Exception as e:          # it went on to learn
            rc = "raised %s" % type(e).__name__
        t3 = {"gate": "none"}
        if os.path.exists(os.path.join(w3, "table.json")):
            with open(os.path.join(w3, "table.json")) as f:
                t3 = json.load(f)
        blobs = [x for x in os.listdir(w3) if x.endswith(".bin")]
        say("R3", rc == 1 and t3["gate"] == "RED" and not blobs and not calls,
            "rc %s gate %s blobs %d measured %d" % (rc, t3["gate"], len(blobs), len(calls)))

        # R4: the lines
        good = {"S1": arm("S1", 35.0, 8.0, 53.2, 53.2), "SN1": arm("SN1", 30.0, 7.99, 40.0, 60.0),
                "S2": arm("S2", 36.0, 9.0, 60.0, 55.0)}

        def learned(arms):
            return R.verdict(arms)[0]["learned"]
        cases = [("all at the line", good, True)]
        for k, v, why in (("S1", arm("S1", 34.99, 8.0, 53.2, 53.2), "M1 34.99"),
                          ("S1", arm("S1", 35.0, 7.99, 53.2, 53.2), "M2 7.99"),
                          ("S1", arm("S1", 35.0, 8.0, 53.19, 60.0), "seed 1 at 53.19"),
                          ("S1", arm("S1", 35.0, 8.0, 60.0, 53.19), "seed 2 at 53.19"),
                          ("SN1", arm("SN1", 30.0, 8.0, 40.0, 40.0), "N1 M2 8"),
                          ("SN1", arm("SN1", 30.0, 1.0, 53.2, 53.2), "N1 53.2 both"),
                          ("S2", arm("S2", 34.0, 9.0, 60.0, 60.0), "birth2 under C1")):
            x = dict(good)
            x[k] = v
            cases.append((why, x, False))
        x = dict(good)
        del x["S2"]
        cases.append(("birth2 not measured", x, False))
        bad = [why for why, arms, want in cases if learned(arms) != want]
        say("R4", not bad, "%d cases, wrong: %s" % (len(cases), bad or "none"))

        # R5: b7_train
        exe = R.build_train(d, nc="nostep" if mode == "nc-nostep" else None)
        small = os.path.join(d, "small.txt")
        with open(small, "wb") as f:
            f.write(b"x" * 95)
        r_small = subprocess.run([exe, "S", "1", small, "1", "0.001", "32", os.path.join(d, "no.bin")],
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE).returncode
        txt = os.path.join(d, "t.txt")
        with open(txt, "wb") as f:
            for c in convs:
                f.write(L.render(c))
        t1 = R.train(exe, "S", R.BIRTH, txt, os.path.join(d, "t1.bin"))
        t2 = R.train(exe, "S", R.BIRTH, txt, os.path.join(d, "t2.bin"))
        sx = W.build(d)
        fresh = os.path.join(d, "fresh.bin")
        s = W.Student("S", R.BIRTH, exe=sx)
        s.save(fresh)
        s.close()
        fresh_sha = R.sha_file(fresh)
        say("R5", r_small == 3 and t1["blob_sha256"] == t2["blob_sha256"] and t1["blob_sha256"] != fresh_sha
            and t1["held_after"] < t1["held_before"] - 0.05,
            "under 3 windows rc %d; twice the same %s; not the birth's %s; held %.3f -> %.3f" % (
                r_small, t1["blob_sha256"] == t2["blob_sha256"], t1["blob_sha256"] != fresh_sha,
                t1["held_before"], t1["held_after"]))

        # R6: the whole run on S
        g6 = os.path.join(d, "g6")
        os.makedirs(g6)
        p, q = write_gen(g6, convs, L)
        man6 = os.path.join(g6, "m.json")
        R.freeze(p, q, man6, need=10)
        w6 = os.path.join(g6, "w")
        rc6 = R.run(man6, w6, bundle=bundle, need=10, tiers=("S",), train_exe=exe)
        with open(os.path.join(w6, "table.json")) as f:
            t6 = json.load(f)
        names = sorted(t6.get("arms", {}))
        sh = {r["arm"]: r["blob_sha256"] for r in t6.get("train", [])}
        say("R6", rc6 == 0 and t6["gate"] == "OK" and names[:3] == ["S0", "S1", "SN1"]
            and len(t6["verdict"]) == 1 and sh.get("S1") != sh.get("SN1")
            and os.path.exists(os.path.join(w6, "table.md")),
            "rc %s gate %s arms %s verdict rows %d, S1 and SN1 differ %s" % (
                rc6, t6["gate"], names, len(t6.get("verdict", [])), sh.get("S1") != sh.get("SN1")))

    reds = sorted(k for k, v in res.items() if not v)
    if not mode:
        print("[b7-run-selftest] %s (%d of %d)" % ("ALL PASS" if not reds else "FAIL " + " ".join(reds),
                                                  sum(res.values()), len(res)))
        return 0 if not reds else 1
    if reds == NC_REDS[mode]:
        print("[b7-run-selftest] NC RED as expected: %s" % " ".join(reds))
        return 0
    print("[b7-run-selftest] NC WRONG: red %s, expected %s" % (reds, NC_REDS[mode]))
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
