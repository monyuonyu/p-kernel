#!/usr/bin/env python3
"""b7_learn_selftest.py - the self-test of b7_learn.py (B7 learning, first step).

Written before b7_learn.py's functions (research/b7-learn1.md): with the stubs
it is red, with the tools green. It never opens the real bundle
(tests/llm/b7_conv3.jsonl): the bundle here is FAKE, made in this file, and
the teacher is a fake callable.

  python3 b7_learn_selftest.py        last line "[b7-learn] selftest: N of N" exit 0 = all pass
"""
import io
import json
import os
import random
import shutil
import sys
import tempfile
from contextlib import redirect_stdout

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import b7_learn as L  # noqa: E402

RESULTS = []


def item(name, fn):
    try:
        ok, note = fn()
    except Exception as e:  # a stub that raises is a red item, not a crash
        ok, note = False, "raised %s: %s" % (type(e).__name__, e)
    RESULTS.append(ok)
    print("[b7-learn] %-4s %s%s" % ("ok" if ok else "RED", name, "" if ok else "  (" + note + ")"))


def conv(tag, a1, b1, a2, b2, a3, b3):
    return {"tag": tag, "turns": [{"a": a1, "b": b1}, {"a": a2, "b": b2}, {"a": a3, "b": b3}]}


GOOD = conv("鉛筆", "鉛筆を三本削った", "朝から？", "宿題が多くて", "大変だね", "それ何本あった？", "鉛筆は三本")


def fake_bundle(n=12):
    """A FAKE bundle in the b7_conv3.jsonl shape: every utterance is unique."""
    out = []
    for i in range(n):
        t = "札%02d" % i
        out.append({"id": i, "tag": t, "other": "物%02d" % i, "other2": "品%02d" % i,
                    "turns": [{"a": "%s物%02d品%02dを見た" % (t, i, i), "b": "どこの第%02d話" % i},
                              {"a": "駅前の第%02d番" % i, "b": "近いね第%02d" % i},
                              {"a": "で何を見た第%02d" % i, "b": "%sだよ第%02d" % (t, i)}]})
    return out


# ---------------------------------------------------------------- T1 parse
def t_parse_good():
    text = "A:鉛筆を三本削った\nB:朝から？\nA:宿題が多くて\nB:大変だね\nA:それ何本あった？\nB:鉛筆は三本\n"
    c, why = L.parse(text, "鉛筆")
    if why is not None:
        return False, "dropped: %s" % why
    return c["turns"] == GOOD["turns"] and c["tag"] == "鉛筆", repr(c)


def t_parse_trailing():
    # the teacher goes on after the 6th line: only the first 6 lines count
    text = "A:鉛筆を三本削った\nB:朝から？\nA:宿題が多くて\nB:大変だね\nA:それ何本あった？\nB:鉛筆は三本\nA:次の話\nB:うん"
    c, why = L.parse(text, "鉛筆")
    return why is None and c["turns"] == GOOD["turns"], "why=%r" % why


BAD = [
    ("lines", "A:鉛筆を三本削った\nB:朝から？\nA:宿題が多くて\nB:大変だね\nA:それ何本あった？\n"),
    ("speaker", "A:鉛筆を三本削った\nA:朝から？\nA:宿題が多くて\nB:大変だね\nA:それ何本あった？\nB:鉛筆は三本\n"),
    ("long", "A:鉛筆を三本削ったけど芯が折れて困った\nB:朝から？\nA:宿題が多くて\nB:大変だね\nA:それ何本あった？\nB:鉛筆は三本\n"),
    ("empty", "A:鉛筆を三本削った\nB:\nA:宿題が多くて\nB:大変だね\nA:それ何本あった？\nB:鉛筆は三本\n"),
    ("colon", "A:鉛筆を三本削った\nB:朝:から\nA:宿題が多くて\nB:大変だね\nA:それ何本あった？\nB:鉛筆は三本\n"),
    ("tag-a1", "A:芯を三本削った\nB:朝から？\nA:宿題が多くて\nB:大変だね\nA:それ何本あった？\nB:鉛筆は三本\n"),
    ("tag-a3", "A:鉛筆を三本削った\nB:朝から？\nA:宿題が多くて\nB:大変だね\nA:鉛筆は何本？\nB:鉛筆は三本\n"),
    ("tag-b3", "A:鉛筆を三本削った\nB:朝から？\nA:宿題が多くて\nB:大変だね\nA:それ何本あった？\nB:三本だよ\n"),
    ("repeat", "A:鉛筆を三本削った\nB:朝から朝から？\nA:宿題が多くて\nB:大変だね\nA:それ何本あった？\nB:鉛筆は三本\n"),
]


def t_parse_bad():
    wrong = []
    for want, text in BAD:
        c, why = L.parse(text, "鉛筆")
        if why != want:
            wrong.append("%s->%r" % (want, why))
    return not wrong, ", ".join(wrong)


M3_BAD = [
    # audit-340: M3's own drop rules on a B line (b1 copies 4 characters of a1;
    # b2 copies 4 characters of the earlier a1)
    ("m3-copy", "A:鉛筆を三本削った\nB:三本削ったの？\nA:宿題が多くて\nB:大変だね\nA:それ何本あった？\nB:鉛筆は三本\n"),
    ("m3-copy-earlier", "A:鉛筆を三本削った\nB:朝から？\nA:宿題が多くて\nB:三本削ったね\nA:それ何本あった？\nB:鉛筆は三本\n"),
]


def t_parse_m3():
    wrong = []
    for want, text in M3_BAD:
        c, why = L.parse(text, "鉛筆")
        if why != want:
            wrong.append("%s->%r" % (want, why))
    return not wrong, ", ".join(wrong)


def t_parse_cr():
    # a "\r" from the teacher is not a newline of the bundle's form
    c, why = L.parse("A:鉛筆を三本\r削った\nB:朝から？\nA:宿題が多くて\nB:大変だね\nA:それ何本あった？\nB:鉛筆は三本\n", "鉛筆")
    return why is not None, "kept a \\r"


# ---------------------------------------------------------------- T2 render
def t_render():
    b = L.render(GOOD)
    want = "A:鉛筆を三本削った\nB:朝から？\nA:宿題が多くて\nB:大変だね\nA:それ何本あった？\nB:鉛筆は三本\n".encode("utf-8")
    return b == want, repr(b)


def t_render_roundtrip():
    c, why = L.parse(L.render(GOOD).decode("utf-8"), "鉛筆")
    return why is None and c["turns"] == GOOD["turns"], "why=%r" % why


# ---------------------------------------------------------------- T3 gate (and N2)
def _gate(train_bytes, bundle):
    d = tempfile.mkdtemp()
    tp = os.path.join(d, "train.txt")
    bp = os.path.join(d, "bundle.jsonl")
    with open(tp, "wb") as f:
        f.write(train_bytes)
    with open(bp, "w", encoding="utf-8") as f:
        for c in bundle:
            f.write(json.dumps(c, ensure_ascii=False) + "\n")
    out = io.StringIO()
    try:
        with redirect_stdout(out):
            rc = L.gate([tp], bundle=bp)
    finally:
        shutil.rmtree(d)
    return rc, out.getvalue()


def t_gate_clean():
    train = b"".join(L.render(GOOD) for _ in range(3))
    rc, out = _gate(train, fake_bundle())
    return rc == 0 and "OK" in out, "rc=%r out=%r" % (rc, out)


def t_gate_n2():
    fb = fake_bundle()
    train = L.render(GOOD) + L.mix_one(L.render(GOOD), fb, seed=3)
    rc, out = _gate(train, fb)
    return rc == 1 and "RED" in out, "rc=%r out=%r" % (rc, out)


def t_gate_quiet():
    # the gate says how many, never which: whoever makes the texts does not see the bundle
    fb = fake_bundle()
    train = L.render(GOOD) + L.mix_one(L.render(GOOD), fb, seed=3)
    rc, out = _gate(train, fb)
    leaked = [u for c in fb for e in c["turns"] for u in (e["a"], e["b"]) if u in out]
    leaked += [c["tag"] for c in fb if c["tag"] in out]
    return rc == 1 and not leaked, "leaked %r" % leaked[:3]


def t_mix_one():
    # N2 puts exactly one bundle conversation, whole, in the text
    fb = fake_bundle()
    base = L.render(GOOD) * 4
    m = L.mix_one(base, fb, seed=5)
    hits = [c["id"] for c in fb if L.render(c) in m]
    return len(hits) == 1 and len(m) == len(base) + len(L.render(fb[hits[0]])), "hits=%r" % hits


def t_gate_8byte():
    # a shared 8-byte run (a common word) is counted, not red
    fb = fake_bundle()
    train = ("A:駅前の話\nB:近いね\n").encode("utf-8") * 2
    rc, out = _gate(train, fb)
    return rc == 0 and "8-byte" in out, "rc=%r out=%r" % (rc, out)


def t_gate_whole_line():
    # a short utterance (< 24 bytes) cannot make the gate red; a training line
    # equal to it is counted (and said as a number only)
    fb = fake_bundle()
    short = fb[4]["turns"][1]["b"]  # "近いね第04": 14 bytes
    train = ("A:駅前の話\nB:%s\n" % short).encode("utf-8")
    rc, out = _gate(train, fb)
    return rc == 0 and "1 utterance(s) equal to a whole line" in out and short not in out, "rc=%r out=%r" % (rc, out)


def t_separate():
    # q5 of B3 for the bundle: a conversation with a 24-byte run of a bundle
    # utterance is dropped; only the number is said; after it the gate is OK
    fb = fake_bundle()
    hit = conv("時計", "時計を落とした", fb[7]["turns"][0]["b"] + "かも", "少しだけ", "直るといいね", "あれはどう？", "時計は平気")
    hit["turns"][0]["b"] = "どこの第07話"  # 17 bytes: under 24, not a hit by itself
    hit2 = conv("時計", "時計を落とした", "壊れた？", fb[3]["turns"][0]["a"], "直るといいね", "あれはどう？", "時計は平気")
    d = tempfile.mkdtemp()
    bp = os.path.join(d, "bundle.jsonl")
    with open(bp, "w", encoding="utf-8") as f:
        for c in fb:
            f.write(json.dumps(c, ensure_ascii=False) + "\n")
    out = io.StringIO()
    try:
        with redirect_stdout(out):
            kept, n = L.separate([GOOD, hit, hit2], bundle=bp)
    finally:
        shutil.rmtree(d)
    train = b"".join(L.render(c) for c in kept)
    rc, gout = _gate(train, fb)
    leaked = [u for c in fb for e in c["turns"] for u in (e["a"], e["b"]) if u in out.getvalue()]
    return ([k["turns"] for k in kept] == [GOOD["turns"], hit["turns"]] and n == 1 and rc == 0 and not leaked,
            "kept=%d n=%r rc=%r leaked=%r" % (len(kept), n, rc, leaked[:2]))


# ---------------------------------------------------------------- T4 N1
def many(n=40):
    rng = random.Random(7)
    out = []
    for i in range(n):
        t = "語%03d" % i
        out.append(conv(t, "%sの話%03d" % (t, i), "返%03d" % i, "問%03d" % i, "答%03d" % i, "それ何%03d" % i, "%sだ%03d" % (t, i)))
    rng.shuffle(out)
    return out


def t_n1_positions():
    cs = many()
    sw = L.n1(cs, seed=11)
    if len(sw) != len(cs):
        return False, "%d of %d" % (len(sw), len(cs))
    for k in range(3):
        for who in ("a", "b"):
            if sorted(c["turns"][k][who] for c in sw) != sorted(c["turns"][k][who] for c in cs):
                return False, "%s%d is not the same multiset" % (who, k + 1)
    return True, ""


def t_n1_moves():
    cs = many()
    sw = L.n1(cs, seed=11)
    stay = sum(1 for i in range(len(cs)) for k in range(3) for who in ("a", "b")
               if sw[i]["turns"][k][who] == cs[i]["turns"][k][who])
    whole = sum(1 for i in range(len(cs)) if sw[i]["turns"] == cs[i]["turns"])
    # 240 utterances, random within 40: about 6 stay by chance
    return stay <= 24 and whole == 0, "stay=%d whole=%d" % (stay, whole)


def t_n1_same_bytes():
    # only the context changes: the same lines, the same newlines, the same size
    cs = many()
    sw = L.n1(cs, seed=11)
    a = b"".join(L.render(c) for c in cs)
    b = b"".join(L.render(c) for c in sw)
    return len(a) == len(b) and a.count(b"\n") == b.count(b"\n") and sorted(a.split(b"\n")) == sorted(b.split(b"\n")), ""


def t_n1_few():
    # audit-340: with 40 conversations a whole one never stays by chance; with
    # 2 or 3 it does (1 in 64 per conversation for 2), so the fix is seen here
    whole, bad = 0, 0
    for n in (2, 3):
        cs = many(n)
        for s in range(300):
            sw = L.n1(cs, seed=s)
            whole += sum(1 for i in range(n) if sw[i]["turns"] == cs[i]["turns"])
            for k in range(3):
                for who in ("a", "b"):
                    if sorted(c["turns"][k][who] for c in sw) != sorted(c["turns"][k][who] for c in cs):
                        bad += 1
    return whole == 0 and bad == 0, "whole=%d multiset broken=%d" % (whole, bad)


def t_n1_seeded():
    cs = many()
    return L.n1(cs, seed=11) == L.n1(cs, seed=11) and L.n1(cs, seed=11) != L.n1(cs, seed=12), ""


def t_n1_input_kept():
    cs = many()
    before = json.dumps(cs, ensure_ascii=False)
    L.n1(cs, seed=11)
    return json.dumps(cs, ensure_ascii=False) == before, "n1 changed its input"


# ---------------------------------------------------------------- T5 prompt and tags
def t_prompt():
    p = L.prompt("時計")
    return isinstance(p, str) and p.endswith("A:") and "時計" in p.splitlines()[-2], repr(p[-40:])


def t_prompt_examples_well_formed():
    # the examples in the prompt are themselves of the form (else the teacher learns a wrong one)
    bad = []
    for ex in L.EXAMPLES:
        c, why = L.parse(L.render(ex).decode("utf-8"), ex["tag"])
        if why:
            bad.append("%s:%s" % (ex["tag"], why))
    return len(L.EXAMPLES) >= 2 and not bad, ", ".join(bad)


def t_tags_seeded():
    nouns = ["机", "時計", "鞄", "傘", "鍵", "皿"]
    a = L.draw_tags(nouns, 20, seed=4)
    return a == L.draw_tags(nouns, 20, seed=4) and set(a) <= set(nouns) and len(a) == 20 and a != L.draw_tags(nouns, 20, seed=5), repr(a[:5])


def t_nouns_file():
    # the committed noun table: one per line, 2..4 characters, no ':' or spaces, no repeats
    ns = L.load_nouns()
    bad = [n for n in ns if not (2 <= len(n) <= 4) or ":" in n or " " in n]
    return len(ns) >= 50 and not bad and len(set(ns)) == len(ns), "n=%d bad=%r" % (len(ns), bad[:5])


def t_pool_well_formed():
    # 12-28: the pool the prompt draws its examples from; each of the form
    bad = []
    for ex in L.POOL:
        c, why = L.parse(L.render(ex).decode("utf-8"), ex["tag"])
        if why:
            bad.append("%s:%s" % (ex["tag"], why))
    tags = [ex["tag"] for ex in L.POOL]
    return len(L.POOL) >= 12 and not bad and len(set(tags)) == len(tags) and L.POOL[:3] == L.EXAMPLES, ", ".join(bad)


def t_prompt_fixed_unchanged():
    # the old prompt (the 12-28 03:30 measurement) is still made, byte for byte
    want = "6996556f9ce4fc401e57e3f170d7381a523607c808fccf77b6a3c4409f6e5c7a"
    import hashlib
    return (hashlib.sha256(L.prompt("札").encode("utf-8")).hexdigest() == want
            and L.prompt("札", "fixed", 5) == L.prompt("札")), ""


def t_prompt_pool():
    # pool: N_SHOT examples drawn by the item's seed; the same seed, the same
    # prompt; different seeds use different examples; the tag line is last
    ps = [L.prompt("時計", "pool", s) for s in range(60)]
    same = L.prompt("時計", "pool", 7) == ps[7]
    ends = all(p.endswith("札:時計\nA:") for p in ps)
    shots = all(p.count("札:") == L.N_SHOT + 1 for p in ps)
    used = set()
    for s in range(60):
        used |= set(L.pool_pick(s))
    return same and ends and shots and len(set(ps)) > 30 and used == set(range(len(L.POOL))), \
        "same=%r ends=%r shots=%r distinct=%d used=%d" % (same, ends, shots, len(set(ps)), len(used))


def t_example_copies():
    # the share of utterances equal to an example line (the 03:30 measurement: 18 of 210)
    c1 = conv("机", "机を運んだ", "時計の話だよ", "宿題が多くて", "大変だね", "何が届いたの？", "机だよ")
    n, m = L.example_copies([c1, GOOD])
    return (n, m) == (2, 12), "n=%r m=%r" % (n, m)


# ---------------------------------------------------------------- T6 generate with a fake teacher
def t_generate():
    def teacher(prompt, seed):
        tag = prompt.splitlines()[-2].split(":", 1)[1]
        if seed % 3 == 0:
            return "ええと、これは会話ではない"
        return "%sを買った\nB:いいね\nA:高かった\nB:そうなの\nA:それどこで？\nB:%sは駅で\n" % (tag, tag)
    nouns = ["机", "時計", "鞄", "傘", "鍵", "皿"]
    kept, why = L.generate(teacher, nouns, 9, seed=1)
    return len(kept) == 6 and why.get("lines", 0) == 3 and all(k["tag"] in nouns for k in kept), "kept=%d why=%r" % (len(kept), why)


# ---------------------------------------------------------------- T8 stop and go on (run_convs)
def fake_batch(prompts, seed):
    """A fake teacher whose output depends only on each prompt and the batch's
    seed (as the real one under torch.manual_seed)."""
    outs = []
    for i, p in enumerate(prompts):
        tag = p.splitlines()[-2].split(":", 1)[1]
        h = (seed * 31 + i * 7 + len(p)) % 5
        if h == 0:
            outs.append("それは会話ではない")
        else:
            outs.append("%sを見た%d\nB:いいね%d\nA:高かった\nB:そうなの\nA:それどこで？\nB:%sは駅で\n" % (tag, h, seed % 97, tag))
    return outs


class Clock:
    def __init__(self, step):
        self.t, self.step = 0.0, step

    def __call__(self):
        self.t += self.step
        return self.t


def _run(d, name, tags, **kw):
    out = os.path.join(d, name)
    pr = L.run_convs(fake_batch, tags, out, seed=3, batch=4, **kw)
    with open(out, "rb") as f:
        return pr, f.read()


TAGS = ["机", "時計", "鞄", "傘", "鍵", "皿"] * 5   # 30 tries, 8 batches


def t_resume_same():
    # stopped by the clock after a few batches, then run again with resume:
    # the file and the counts are the same as one run without a stop
    d = tempfile.mkdtemp()
    try:
        full, fb = _run(d, "full.jsonl", TAGS, mode="pool", clock=Clock(1.0))
        p1, _ = _run(d, "cut.jsonl", TAGS, mode="pool", seconds=5.5, clock=Clock(1.0))
        p2, _ = _run(d, "cut.jsonl", TAGS, mode="pool", seconds=2.5, resume=True, clock=Clock(1.0))
        p3, cb = _run(d, "cut.jsonl", TAGS, mode="pool", resume=True, clock=Clock(1.0))
    finally:
        shutil.rmtree(d)
    ok = (0 < p1["done"] < p2["done"] < p3["done"] == full["done"] == len(TAGS) and cb == fb
          and p3["kept"] == full["kept"] and p3["why"] == full["why"] and full["kept"] > 0)
    # each record's examples are those of its own try's seed (seed * 10^6 + at),
    # not the batch's (audit-341 C)
    cs = [json.loads(x) for x in cb.decode("utf-8").splitlines() if x.strip()]
    ex_ok = all(c["ex"] == L.pool_pick(3 * 1000000 + c["at"]) for c in cs)
    ex_vary = len({tuple(c["ex"]) for c in cs}) > 1 and any(c["at"] % 4 for c in cs)
    return ok and ex_ok and ex_vary, "done %r/%r/%r full %r same=%r ex=%r vary=%r" % (
        p1["done"], p2["done"], p3["done"], full["done"], cb == fb, ex_ok, ex_vary)


def t_resume_torn():
    # a stop between a written conversation and the progress file: the
    # conversations after the recorded progress are dropped, then made again
    # raw is cut back the same way, a torn half line included (audit-341 A)
    d = tempfile.mkdtemp()
    try:
        fraw, craw = os.path.join(d, "full.raw"), os.path.join(d, "cut.raw")
        full, fb = _run(d, "full.jsonl", TAGS, raw=fraw, clock=Clock(1.0))
        p1, b1 = _run(d, "cut.jsonl", TAGS, raw=craw, seconds=3.5, clock=Clock(1.0))
        with open(os.path.join(d, "cut.jsonl"), "ab") as f:
            f.write(json.dumps({"tag": "机", "at": p1["done"], "turns": []}).encode() + b"\n")
        with open(craw, "ab") as f:
            for i in range(3):
                f.write(json.dumps({"at": p1["done"] + i, "tag": "机", "why": "x", "out": "zz"}).encode() + b"\n")
            f.write(b'{"at": 99, "tag": "\xe6\x9c\xba", "wh')
        p2, cb = _run(d, "cut.jsonl", TAGS, raw=craw, resume=True, clock=Clock(1.0))
        rf, rc = open(fraw, "rb").read(), open(craw, "rb").read()
    finally:
        shutil.rmtree(d)
    ok = (cb == fb and rc == rf and p2["kept"] == full["kept"] and p2["why"] == full["why"]
          and p2["raw_bytes"] == full["raw_bytes"])
    return ok, "same=%r raw same=%r" % (cb == fb, rc == rf)


def t_resume_mismatch():
    # resume with another seed, batch or prompt mode is refused (it would not
    # be the same run)
    d = tempfile.mkdtemp()
    refused = 0
    try:
        out = os.path.join(d, "x.jsonl")
        L.run_convs(fake_batch, TAGS, out, seed=3, batch=4, seconds=2.5, clock=Clock(1.0))
        # another count, or the same count with the tags in another order (audit-341 B)
        for tags, kw in ((TAGS, {"seed": 4, "batch": 4}), (TAGS, {"seed": 3, "batch": 2}),
                         (TAGS, {"seed": 3, "batch": 4, "mode": "pool"}),
                         (TAGS[:20], {"seed": 3, "batch": 4}), (TAGS + ["皿"], {"seed": 3, "batch": 4}),
                         (list(reversed(TAGS)), {"seed": 3, "batch": 4})):
            try:
                L.run_convs(fake_batch, tags, out, resume=True, clock=Clock(1.0), **kw)
            except ValueError:
                refused += 1
        # the same key is still accepted (the refusals are not a refuse-all)
        L.run_convs(fake_batch, TAGS, out, seed=3, batch=4, resume=True, clock=Clock(1.0))
    finally:
        shutil.rmtree(d)
    return refused == 6, "refused %d of 6" % refused


def t_resume_fresh():
    # without resume an old file is started again from the first try
    d = tempfile.mkdtemp()
    try:
        full, fb = _run(d, "a.jsonl", TAGS, clock=Clock(1.0))
        again, ab = _run(d, "a.jsonl", TAGS, clock=Clock(1.0))
    finally:
        shutil.rmtree(d)
    return ab == fb and again["done"] == full["done"], ""


def t_prompt_seed():
    # the prompt each try is asked with is made from that try's own seed
    # (seed * 10^6 + at), the same seed its record's ex says (audit-342 E)
    seen = []

    def rec(prompts, seed):
        seen.extend(prompts)
        return fake_batch(prompts, seed)

    d = tempfile.mkdtemp()
    try:
        out = os.path.join(d, "p.jsonl")
        L.run_convs(rec, TAGS, out, seed=3, batch=4, mode="pool", clock=Clock(1.0))
        cs = [json.loads(x) for x in open(out, encoding="utf-8") if x.strip()]
    finally:
        shutil.rmtree(d)
    if len(seen) != len(TAGS):
        return False, "asked %d of %d" % (len(seen), len(TAGS))
    want = [L.prompt(t, "pool", 3 * 1000000 + at) for at, t in enumerate(TAGS)]
    bad = [at for at in range(len(TAGS)) if seen[at] != want[at]]
    # the record's examples are the ones in the prompt that made it
    rec_ok = all(L.prompt(c["tag"], "pool", 3 * 1000000 + c["at"]) == seen[c["at"]]
                 and c["ex"] == L.pool_pick(3 * 1000000 + c["at"]) for c in cs)
    vary = len({seen[at] for at in range(4)}) == 4   # within one batch the prompts differ
    return not bad and rec_ok and vary and len(cs) > 0, "bad at %r rec=%r vary=%r" % (bad[:5], rec_ok, vary)


class TeacherClock:
    """Time passes only while the teacher works (10 s a batch), from its own
    start: a stopped run and its resume are timed on the same clock as one run."""

    def __init__(self, t0):
        self.t = float(t0)

    def __call__(self):
        return self.t

    def batch(self, prompts, seed):
        self.t += 10.0
        return fake_batch(prompts, seed)


def t_resume_seconds():
    # the seconds of a stopped and resumed run add up to those of one run
    # (audit-342 G: a resume that starts the seconds again makes B/s too good)
    d = tempfile.mkdtemp()
    try:
        c = TeacherClock(100.0)
        full = L.run_convs(c.batch, TAGS, os.path.join(d, "f.jsonl"), seed=3, batch=4, clock=c)
        c1 = TeacherClock(5000.0)
        p1 = L.run_convs(c1.batch, TAGS, os.path.join(d, "c.jsonl"), seed=3, batch=4, seconds=25, clock=c1)
        c2 = TeacherClock(90000.0)   # the resume runs later, on a clock far on
        p2 = L.run_convs(c2.batch, TAGS, os.path.join(d, "c.jsonl"), seed=3, batch=4, resume=True, clock=c2)
    finally:
        shutil.rmtree(d)
    nb = (len(TAGS) + 3) // 4
    ok = (full["seconds"] == 10.0 * nb and 0 < p1["seconds"] < full["seconds"]
          and p2["seconds"] == full["seconds"] and p2["done"] == full["done"] and p2["runs"] == 2)
    return ok, "one run %r, cut %r, resumed %r (want %r)" % (full["seconds"], p1["seconds"], p2["seconds"], 10.0 * nb)


def t_resume_prompt():
    # resume is refused when only the prompt differs (its sha256 in the key,
    # audit-342 H); with the prompt put back it is accepted again
    d = tempfile.mkdtemp()
    refused, accepted = 0, 0
    old = L.PREFACE
    try:
        for mode in ("fixed", "pool"):
            out = os.path.join(d, mode + ".jsonl")
            L.run_convs(fake_batch, TAGS, out, seed=3, batch=4, mode=mode, seconds=2.5, clock=Clock(1.0))
            try:
                L.PREFACE = old + "\n"
                try:
                    L.run_convs(fake_batch, TAGS, out, seed=3, batch=4, mode=mode, resume=True, clock=Clock(1.0))
                except ValueError:
                    refused += 1
            finally:
                L.PREFACE = old
            L.run_convs(fake_batch, TAGS, out, seed=3, batch=4, mode=mode, resume=True, clock=Clock(1.0))
            accepted += 1
    finally:
        L.PREFACE = old
        shutil.rmtree(d)
    return refused == 2 and accepted == 2, "refused %d of 2, accepted %d of 2" % (refused, accepted)


def t_raw_kept():
    # every output is written to raw with its reason (for the drop breakdown)
    d = tempfile.mkdtemp()
    try:
        raw = os.path.join(d, "raw.jsonl")
        pr, _ = _run(d, "r.jsonl", TAGS[:8], raw=raw, clock=Clock(1.0))
        rs = [json.loads(x) for x in open(raw, encoding="utf-8")]
    finally:
        shutil.rmtree(d)
    why = {}
    for r in rs:
        if r["why"]:
            why[r["why"]] = why.get(r["why"], 0) + 1
    return len(rs) == 8 and why == pr["why"] and sum(1 for r in rs if not r["why"]) == pr["kept"], "n=%d" % len(rs)


# ---------------------------------------------------------------- T7 select (q1 q3 q4)
def t_select():
    a = GOOD
    b = conv("鉛筆", "鉛筆を三本削った", "朝から？", "宿題が多くて", "大変だね", "それ何本あった？", "鉛筆は三本")  # same
    c = conv("時計", "時計を落とした", "壊れた？", "少しだけ", "直るといいね", "あれはどう？", "時計は平気")
    d = conv("時計", "時計を落とした", "壊れた？", "少しだけ", "直るといいね", "あれはどう？", "時計は平気だ")  # near
    kept, why = L.select([a, b, c, d])
    return [k["turns"] for k in kept] == [a["turns"], c["turns"]] and why.get("q3", 0) + why.get("q4", 0) == 2, "kept=%d why=%r" % (len(kept), why)


def t_select_order():
    # kept or dropped depends only on what came before
    c = conv("時計", "時計を落とした", "壊れた？", "少しだけ", "直るといいね", "あれはどう？", "時計は平気")
    k1, _ = L.select([GOOD, c])
    k2, _ = L.select([GOOD])
    return k1[:1] == k2, ""


TESTS = [
    ("T1a parse: a good conversation", t_parse_good),
    ("T1b parse: only the first 6 lines", t_parse_trailing),
    ("T1c parse: each bad form, the right reason", t_parse_bad),
    ("T1d parse: a \\r is dropped", t_parse_cr),
    ("T1e parse: M3's copy and copy-earlier on a B line", t_parse_m3),
    ("T2a render: the bundle's bytes", t_render),
    ("T2b render then parse", t_render_roundtrip),
    ("T3a gate: no shared 24-byte run -> OK", t_gate_clean),
    ("T3b gate N2: one bundle conversation mixed in -> RED", t_gate_n2),
    ("T3c gate: says how many, not which", t_gate_quiet),
    ("T3d N2 maker: exactly one conversation, whole", t_mix_one),
    ("T3e gate: 8-byte runs only counted", t_gate_8byte),
    ("T3f gate: whole-line copies of short utterances counted", t_gate_whole_line),
    ("T3g separate: drops the conversations with a 24-byte run, says how many", t_separate),
    ("T4a N1: each position keeps its multiset", t_n1_positions),
    ("T4b N1: lines move, no conversation stays whole", t_n1_moves),
    ("T4c N1: same lines, newlines and size", t_n1_same_bytes),
    ("T4f N1: 2 or 3 conversations, none stays whole (300 seeds each)", t_n1_few),
    ("T4d N1: seeded", t_n1_seeded),
    ("T4e N1: input not changed", t_n1_input_kept),
    ("T5a prompt ends with the tag line and A:", t_prompt),
    ("T5b prompt examples are of the form", t_prompt_examples_well_formed),
    ("T5c tags drawn by a seed", t_tags_seeded),
    ("T5d the committed noun table", t_nouns_file),
    ("T5e the example pool: 12 or more, each of the form, the old 3 first", t_pool_well_formed),
    ("T5f the old (fixed) prompt is byte for byte the same", t_prompt_fixed_unchanged),
    ("T5g pool prompt: examples drawn by the item's seed", t_prompt_pool),
    ("T5h example copies counted", t_example_copies),
    ("T6 generate: a fake teacher, kept and dropped counted", t_generate),
    ("T8a stop and go on: the same file and counts as one run, each record with its try's examples", t_resume_same),
    ("T8b a torn stop: the conversations and raw after the progress made again", t_resume_torn),
    ("T8c resume with another seed, batch, mode, count or tag order is refused", t_resume_mismatch),
    ("T8d without resume, started again", t_resume_fresh),
    ("T8e raw: every output with its reason", t_raw_kept),
    ("T8f each try is asked with its own seed's examples, the ones its record says", t_prompt_seed),
    ("T8g stop and go on: the seconds add up to those of one run", t_resume_seconds),
    ("T8h resume with only another prompt is refused", t_resume_prompt),
    ("T7a select: q3/q4 drop the same and the near", t_select),
    ("T7b select: depends only on what came before", t_select_order),
]


def main():
    for name, fn in TESTS:
        item(name, fn)
    n = sum(RESULTS)
    print("[b7-learn] selftest: %d of %d" % (n, len(RESULTS)))
    return 0 if n == len(RESULTS) else 1


if __name__ == "__main__":
    sys.exit(main())
