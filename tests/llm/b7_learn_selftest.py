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
    ("T6 generate: a fake teacher, kept and dropped counted", t_generate),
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
