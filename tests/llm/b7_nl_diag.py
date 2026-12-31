#!/usr/bin/env python3
"""b7_nl_diag.py - B7 (#54, #66 2): does a student end its line on the teacher's
own text? The diagnosis of research/b7-learn1.md §4, outside the run script
(b7_learn_run.py is not changed; the lines, the bundle, the text and the 36 B
of b7_conv are not changed either).

  b7_nl_diag.py pick <learn.txt> <n1.txt> <seed> <n> <out.json>
      The conversations of learn.txt that start at or after the end of the
      train windows (st_held_split: the first 3/4 of the 32 B windows; the
      students of b7_train learn only those bytes). A conversation that crosses
      the line is not used. <n> of them drawn by random.Random(seed), in text
      order. Also counts how many of their lines appear whole in the train part
      of learn.txt and of n1.txt (the N1 text moves lines between
      conversations, so SN1 / MN1 may have learned some of them).
  b7_nl_diag.py run <exe> <picks.json> <out.json> ARM...
      ARM = name:tier[:blob] as b7_measure.py. For every picked conversation and
      exchange k (0..2), the context is b7_conv.render with the teacher's own
      history (ending "B:"), the student makes LINE_MAX + 1 bytes with the seed
      of b7_conv.m3 (seed * 1000003 + i * 7 + k), seeds 1 and 2, and the line is
      sorted by b7_conv.drop_reason (no tag, no copy check): cut (no "\\n"
      within 36 B), empty, utf8 (a "\\n" in time but the bytes before it are
      not UTF-8), repeat, or ok.
  b7_nl_diag.py run --tail <N> <exe> <picks.json> <out.json> ARM...
      The same, but a context over N bytes is cut to its last N bytes, moved
      forward to the start of a character (tail()). Nothing is learned again;
      the seeds are the same as without the cut.
  b7_nl_diag.py selftest [nc-cut|nc-utf8|nc-held|nc-overlap|nc-tail-mid]
      exit 0 = ALL PASS. Made-up texts and a fake student only; reads no real
      text, no bundle, no weights. Each nc- mode miscounts on purpose and must
      turn its own items red.
"""
import json
import os
import random
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import b7_conv as C          # noqa: E402

SEQLEN = 32                  # b7_learn_run.SEQLEN (the product's baby)
STUDENT_SEED = 0x0BABE
KINDS = ("ok", "repeat", "empty", "utf8", "cut")
NC = os.environ.get("B7NL_NC_MODE", "")   # only the self-test sets it


class Refused(Exception):
    pass


def train_end(n, seqlen=SEQLEN):
    """held_indep.h st_held_split: total windows n / seqlen, train 3/4 (>= 2)."""
    total = n // seqlen
    trainw = max(total * 3 // 4, 2)
    return trainw * seqlen


def parse(text):
    """learn.txt (b7_learn.render of each conversation) -> [(start, end, turns)].
    Refuses anything that is not 6 lines A:, B:, A:, B:, A:, B: per conversation."""
    if not text.endswith(b"\n"):
        raise Refused("the text does not end with a newline")
    lines = text[:-1].split(b"\n")
    if len(lines) % 6:
        raise Refused("%d lines is not a whole number of conversations" % len(lines))
    out, pos = [], 0
    for j in range(0, len(lines), 6):
        turns, start = [], pos
        for k in range(3):
            a, b = lines[j + 2 * k], lines[j + 2 * k + 1]
            if not a.startswith(b"A:") or not b.startswith(b"B:"):
                raise Refused("line %d is not A:/B: in turn" % (j + 2 * k))
            turns.append({"a": a[2:].decode("utf-8"), "b": b[2:].decode("utf-8")})
            pos += len(a) + len(b) + 2
        out.append((start, pos, turns))
    return out


def line_set(text, end):
    """The whole lines inside text[:end] (a line cut by end is not whole)."""
    part = text[:end]
    cut = part.rfind(b"\n")
    return set(part[:cut + 1].split(b"\n")) - {b""} if cut >= 0 else set()


def pick(text, n1text, seed, n):
    if len(text) != len(n1text):
        raise Refused("learn.txt %d B and n1.txt %d B differ" % (len(text), len(n1text)))
    end = train_end(len(text))
    convs = parse(text)
    if NC == "nc-held":
        held = [i for i, (s, e, _) in enumerate(convs) if e > end]
    else:
        held = [i for i, (s, e, _) in enumerate(convs) if s >= end]
    crossing = sum(1 for s, e, _ in convs if s < end < e)
    if len(held) < n:
        raise Refused("only %d held conversations, %d asked" % (len(held), n))
    chosen = sorted(random.Random(seed).sample(held, n))
    seen_l, seen_n = line_set(text, end), line_set(n1text, end)
    if NC == "nc-overlap":
        seen_n = seen_l
    ov = {"learn_lines": 0, "learn_b": 0, "n1_lines": 0, "n1_b": 0,
          "convs_b_in_n1": 0, "convs_b_in_learn": 0}
    picks = []
    for i in chosen:
        t = convs[i][2]
        bl = [("B:" + e["b"]).encode("utf-8") for e in t]
        al = [("A:" + e["a"]).encode("utf-8") for e in t]
        ov["learn_lines"] += sum(1 for x in al + bl if x in seen_l)
        ov["n1_lines"] += sum(1 for x in al + bl if x in seen_n)
        ov["learn_b"] += sum(1 for x in bl if x in seen_l)
        ov["n1_b"] += sum(1 for x in bl if x in seen_n)
        ov["convs_b_in_learn"] += any(x in seen_l for x in bl)
        ov["convs_b_in_n1"] += any(x in seen_n for x in bl)
        picks.append({"index": i, "start": convs[i][0], "turns": t})
    return {"bytes": len(text), "train_end": end, "convs": len(convs), "held": len(held),
            "crossing": crossing, "seed": seed, "n": n, "overlap": ov, "picks": picks}


def kind(line):
    r = C.drop_reason(line, "", None, copy_check=False)
    if NC == "nc-cut" and line.find(b"\n") == C.LINE_MAX:
        r = "cut"                   # one byte off: a newline after 36 bytes taken as late
    if NC == "nc-utf8" and r == "utf8":
        r = None
    return r or "ok"


def tail(ctx, cut):
    """The last `cut` bytes of the context, moved forward past UTF-8 continuation
    bytes so it starts on a character (at most `cut`, at least cut - 3 bytes).
    A context within `cut` is returned as it is. nc-tail-mid keeps the raw cut."""
    if len(ctx) <= cut:
        return ctx
    t = ctx[-cut:]
    if NC == "nc-tail-mid":
        return t
    j = 0
    while j < 3 and j < len(t) and t[j] & 0xC0 == 0x80:
        j += 1
    return t[j:]


def count(student, picks, seed, cut=None):
    c = {k: 0 for k in KINDS}
    per = [{k: 0 for k in KINDS} for _ in range(C.N_TURN)]
    c["tail_cut"] = [0] * C.N_TURN
    for i, p in enumerate(picks):
        for k in range(C.N_TURN):
            ctx = C.render(p["turns"], k)
            if cut is not None and len(ctx) > cut:
                ctx = tail(ctx, cut)
                c["tail_cut"][k] += 1
            line = C.head(student.gen(ctx, seed * 1000003 + i * 7 + k, C.LINE_MAX + 1))
            r = kind(line)
            c[r] += 1
            per[k][r] += 1
    tot = sum(c[k] for k in KINDS)
    c["lines"] = tot
    c["nl_pct"] = 100.0 * (tot - c["cut"]) / tot
    c["clean_pct"] = 100.0 * (c["ok"] + c["repeat"]) / tot
    c["per_exchange"] = per
    return c


def run(exe, picks_path, out, specs, cut=None):
    import b7_student as W
    import hashlib
    with open(picks_path) as f:
        pk = json.load(f)
    res = {"picks_sha256": hashlib.sha256(open(picks_path, "rb").read()).hexdigest(), "arms": {},
           "tail": cut}
    for spec in specs:
        parts = spec.split(":", 2)
        name, tier = parts[0], parts[1]
        blob = parts[2] if len(parts) > 2 else None
        st = W.Student(tier, STUDENT_SEED, blob=blob, exe=exe)
        r = {"tier": tier, "blob": blob,
             "blob_sha256": hashlib.sha256(open(blob, "rb").read()).hexdigest() if blob else None}
        for seed in (1, 2):
            r["seed%d" % seed] = count(st, pk["picks"], seed, cut=cut)
            s = r["seed%d" % seed]
            print("[b7-nl] %s seed %d nl %.1f%% clean %.1f%% ok %d repeat %d empty %d utf8 %d cut %d" % (
                name, seed, s["nl_pct"], s["clean_pct"], s["ok"], s["repeat"], s["empty"],
                s["utf8"], s["cut"]), flush=True)
        st.close()
        res["arms"][name] = r
        with open(out, "w") as f:
            json.dump(res, f, ensure_ascii=False, indent=1, sort_keys=True)
    print("[b7-nl] DONE", flush=True)
    return 0


# ---- self-test ---------------------------------------------------------------

def _conv(j):
    return [{"a": "あ%d" % j, "b": "い%d" % j}, {"a": "う%d" % j, "b": "え%d" % j},
            {"a": "お%d" % j, "b": "か%d" % j}]


def _render(turns):
    return "".join("A:%s\nB:%s\n" % (e["a"], e["b"]) for e in turns).encode("utf-8")


U36 = bytes(range(0x41, 0x41 + 36))   # 36 bytes, no 3 characters twice


class Fake:
    """Answers by exchange k (read from the context's count of "A:"):
    k=0 ok (a newline after exactly 36 bytes), k=1 by conversation parity: cut
    (the newline would be byte 38, past maxb) / utf8 broken before a newline,
    k=2 cut (no newline)."""

    def gen(self, ctx, seed, maxb):
        k = ctx.count(b"A:") - 1
        i = (seed % 1000003) // 7
        if k == 0:
            return (U36 + b"\nzz")[:maxb]
        if k == 1:
            return (U36 + b"!\n")[:maxb] if i % 2 == 0 else b"\xe3\x81\nq"
        return b"z" * maxb


class Rec:
    """Writes down what it is asked; answers a clean line."""

    def __init__(self):
        self.calls = []

    def gen(self, ctx, seed, maxb):
        self.calls.append((ctx, seed, maxb))
        return U36[:9] + b"\n"


class FakeEmpty:
    """k=0 an empty line, k=1 ok, k=2 cut (k from the count of "A:")."""

    def gen(self, ctx, seed, maxb):
        k = ctx.count(b"A:") - 1
        return (b"\nq", U36[:6] + b"\n", b"z" * maxb)[k][:maxb]


def _conv2(j):
    """Like _conv, with numbers of a fixed width (changing one line keeps every length)."""
    return [{"a": "あ%02d" % j, "b": "い%02d" % j}, {"a": "う%02d" % j, "b": "え%02d" % j},
            {"a": "お%02d" % j, "b": "か%02d" % j}]


def selftest(mode):
    global NC
    NC = mode or ""
    fails = []

    def say(t, ok, msg):
        print("[%s] %s %s" % (t, "ok" if ok else "FAIL", msg))
        if not ok:
            fails.append(t)

    # D1 the split matches st_held_split, and the made-up text is cut where it should be
    say("D1", train_end(331180) == 7761 * 32 and train_end(100) == 64 and train_end(64) == 64,
        "train_end 331180 -> %d" % train_end(331180))
    # D2 pick: held = starts at or after the end; the crossing one is out
    convs = [_conv(j) for j in range(40)]
    text = b"".join(_render(t) for t in convs)
    end = train_end(len(text))
    starts, pos = [], 0
    for t in convs:
        starts.append(pos)
        pos += len(_render(t))
    want = [j for j in range(40) if starts[j] >= end]
    cross = [j for j in range(40) if starts[j] < end < starts[j] + len(_render(convs[j]))]
    n1 = list(convs)
    n1t = b"".join(_render(t) for t in n1[::-1])     # held lines all sit early here
    p = pick(text, n1t, 7, len(want))
    got = [x["index"] for x in p["picks"]]
    say("D2", got == want and p["held"] == len(want) and len(cross) == 1 and p["crossing"] == 1,
        "held %s want %s crossing %d" % (got, want, p["crossing"]))
    # D3 the same seed picks the same; another seed, another set (from more held)
    p1, p2 = pick(text, n1t, 1, 3), pick(text, n1t, 1, 3)
    p3 = pick(text, n1t, 2, 3)
    say("D3", p1 == p2 and [x["index"] for x in p1["picks"]] != [x["index"] for x in p3["picks"]],
        "seeds 1,1,2 -> %s %s" % ([x["index"] for x in p1["picks"]], [x["index"] for x in p3["picks"]]))
    # D4 overlap: none in learn's train part; in n1 (reversed order) every held line is early
    ov = p["overlap"]
    nb = 3 * len(want)
    say("D4", ov["learn_lines"] == 0 and ov["learn_b"] == 0 and ov["n1_b"] == nb and
        ov["n1_lines"] == 2 * nb and ov["convs_b_in_n1"] == len(want),
        "overlap %s" % ov)
    # D5 refusals: odd lines, not A/B, sizes differ, too few held
    bad = []
    for t, a, b in ((b"A:x\nB:y\n", b"A:x\nB:y\n", "odd"),
                    (text.replace(b"B:", b"C:", 1), text, "AB"),
                    (text, text[:-1], "size")):
        try:
            pick(t, a, 1, 1)
            bad.append(b)
        except Refused:
            pass
    try:
        pick(text, n1t, 1, len(want) + 1)
        bad.append("few")
    except Refused:
        pass
    say("D5", not bad, "not refused: %s" % bad)
    # D6 counting with the fake student on 4 conversations, 12 lines:
    # k0 4 ok (newline at byte 36), k1 2 cut (newline at 37) + 2 utf8, k2 4 cut
    c = count(Fake(), [{"turns": _conv(j)} for j in range(4)], 1)
    say("D6", (c["ok"], c["cut"], c["utf8"], c["empty"], c["repeat"], c["lines"]) == (4, 6, 2, 0, 0, 12),
        "ok %d cut %d utf8 %d empty %d lines %d" % (c["ok"], c["cut"], c["utf8"], c["empty"], c["lines"]))
    say("D7", abs(c["nl_pct"] - 50.0) < 1e-9 and abs(c["clean_pct"] - 100.0 / 3) < 1e-9 and
        c["per_exchange"][1]["cut"] == 2 and c["per_exchange"][1]["utf8"] == 2 and
        c["per_exchange"][2]["cut"] == 4,
        "nl %.2f clean %.2f per %s" % (c["nl_pct"], c["clean_pct"], c["per_exchange"]))
    # D8 the kinds agree with b7_conv.m3's reasons on lines m3 would see
    samples = [b"\xe3\x81\x82\n", b"\n", b"a" * 37, U36 + b"\n", b"\xff\n", b"abcabc\n"]
    ref = [C.drop_reason(s, "", None, copy_check=False) or "ok" for s in samples]
    say("D8", [kind(s) for s in samples] == ref == ["ok", "empty", "cut", "ok", "utf8", "repeat"],
        "%s" % [kind(s) for s in samples])
    # D9 what the student is asked: the teacher's own history, the m3 seed with
    # i and k, LINE_MAX + 1 bytes (audit-347 holes m1, m3)
    rec = Rec()
    cv = [{"turns": _conv(j)} for j in range(3)]
    count(rec, cv, 2)
    want9 = [(C.render(cv[i]["turns"], k), 2 * 1000003 + i * 7 + k, C.LINE_MAX + 1)
             for i in range(3) for k in range(C.N_TURN)]
    say("D9", rec.calls == want9, "calls %s" % rec.calls[:4])
    # D10 an empty line is a newline in time but not clean (holes m6, m10):
    # k0 4 empty, k1 4 ok, k2 4 cut -> nl 8/12, clean 4/12
    c = count(FakeEmpty(), [{"turns": _conv(j)} for j in range(4)], 1)
    say("D10", (c["empty"], c["ok"], c["cut"]) == (4, 4, 4) and abs(c["nl_pct"] - 200.0 / 3) < 1e-9 and
        abs(c["clean_pct"] - 100.0 / 3) < 1e-9,
        "empty %d ok %d cut %d nl %.2f clean %.2f" % (c["empty"], c["ok"], c["cut"], c["nl_pct"], c["clean_pct"]))
    # D11 an A line of a held conversation that also sits in the train part counts
    # as a line, not as a B line (hole m9)
    cv11 = [_conv2(j) for j in range(40)]
    t11 = b"".join(_render(t) for t in cv11)
    e11 = train_end(len(t11))
    s11, pos = [], 0
    for t in cv11:
        s11.append(pos)
        pos += len(_render(t))
    h11 = [j for j in range(40) if s11[j] >= e11]
    cv11[0][0]["a"] = cv11[h11[0]][0]["a"]          # same length: the split does not move
    t11 = b"".join(_render(t) for t in cv11)
    o11 = pick(t11, t11, 1, len(h11))["overlap"]
    say("D11", (o11["learn_lines"], o11["learn_b"], o11["convs_b_in_learn"]) == (1, 0, 0),
        "overlap %s" % o11)
    # D12 the tail cut: a context within the cut is not touched; a longer one keeps
    # its last `cut` bytes, moved forward to the start of a character, so it is
    # valid UTF-8, at most `cut` bytes, and still ends with "B:"
    short = C.render(_conv(1), 0)
    t_ok = tail(b"x" * 40 + b"A:abc\nB:", 32)
    mid = "A:" + "あ" * 20 + "\nB:"                  # 3-byte characters: the cut falls inside one
    raw = mid.encode("utf-8")
    t_mid = tail(raw, 32)
    good = True
    try:
        t_mid.decode("utf-8")
    except UnicodeDecodeError:
        good = False
    say("D12", tail(short, 32) == short and t_ok == (b"x" * 40 + b"A:abc\nB:")[-32:] and
        len(t_ok) == 32 and good and raw.endswith(t_mid) and 30 <= len(t_mid) <= 32 and
        t_mid.endswith(b"B:") and raw[-32] & 0xC0 == 0x80,
        "tail lengths %d %d" % (len(t_ok), len(t_mid)))
    # D13 count with the cut: every context the student sees is tail(render), the
    # seeds are the same as without the cut, and nothing is cut when all fit
    rec = Rec()
    longc = [{"turns": [{"a": "あ" * 8, "b": "い" * 8}] * 3}]
    c = count(rec, longc, 1, cut=32)
    want13 = [(tail(C.render(longc[0]["turns"], k), 32), 1 * 1000003 + k, C.LINE_MAX + 1)
              for k in range(C.N_TURN)]
    rec2 = Rec()
    small = [{"turns": [{"a": "a", "b": "b"}] * 3}]
    c2 = count(rec2, small, 1, cut=32)
    rec3 = Rec()
    count(rec3, small, 1)
    say("D13", rec.calls == want13 and all(len(x[0]) <= 32 for x in rec.calls) and
        c["tail_cut"] == [0, 1, 1] and rec2.calls == rec3.calls and c2["tail_cut"] == [0, 0, 0],
        "cut %s %s" % (c["tail_cut"], [len(x[0]) for x in rec.calls]))
    print("[b7-nl-selftest] %s" % ("ALL PASS" if not fails else "FAIL " + " ".join(fails)))
    return 0 if not fails else 1


def main(argv):
    if argv and argv[0] == "selftest":
        return selftest(argv[1] if len(argv) > 1 else "")
    if len(argv) == 6 and argv[0] == "pick":
        with open(argv[1], "rb") as f:
            t = f.read()
        with open(argv[2], "rb") as f:
            n1 = f.read()
        try:
            r = pick(t, n1, int(argv[3]), int(argv[4]))
        except Refused as e:
            print("[b7-nl] refused: %s" % e)
            return 3
        with open(argv[5], "w") as f:
            json.dump(r, f, ensure_ascii=False, indent=1, sort_keys=True)
        print("[b7-nl] bytes %d train_end %d convs %d held %d crossing %d picked %d overlap %s" % (
            r["bytes"], r["train_end"], r["convs"], r["held"], r["crossing"], r["n"], r["overlap"]))
        return 0
    if len(argv) >= 6 and argv[0] == "run" and argv[1] == "--tail":
        return run(argv[3], argv[4], argv[5], argv[6:], cut=int(argv[2]))
    if len(argv) >= 4 and argv[0] == "run":
        return run(argv[1], argv[2], argv[3], argv[4:])
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
