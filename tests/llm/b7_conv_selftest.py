#!/usr/bin/env python3
"""b7_conv_selftest.py - the self-test of b7_conv.py (B7, #54), written before
the tool is trusted. Fake students, each made to fail one check of M3 or to
score a known way on M1/M2, and the overlap check on made-up training texts.
Expectations are from conversation-continues.md section 4, fixed before the
first run.

  T0 the bundle is well formed; a bundle with the tag taken out of one b3 is RED
  T1 gold (answers the bundle's own line): M1 = 100 %, M2 >= 50 points,
     3 exchanges kept for >= 95 % of the conversations
  T2 copy (answers the A line it was just given): dropped at exchange 1 by
     "copy" in >= 95 % of the conversations
  T2b copy 4 (the first 4 characters of the A line + "かな"): the same, >= 95 %
  T3 repeat (answers "はいはいはい"): dropped at exchange 1 by "repeat", all 120
  T3b long (13 characters, 39 bytes): dropped at exchange 1 by "cut", all 120;
     the same line one character shorter (36 bytes) is not cut
  T4 random (random bytes / a hash as its score): median 0 exchanges, every
     drop is cut / utf8 / empty; M1 within 15..35 % (chance 25), |M2| < 10
  T5 other's context (answers the gold line of conversation id+60): exchanges
     1 and 2 kept, dropped at 3 by "tag" in >= 95 %
  T6 blind (scores the answer alone, not the context): |M2| < 10
  T7 overlap: a training text holding one conversation of the bundle is RED;
     a text with no 24-byte run of it is OK; a 3-character piece is counted
     as an 8-byte run only
  T8 the same numbers twice
  T9 own history (says its own line at 1, one of 30 fillers, then the gold
     line only when the history holds that line): 3 exchanges for >= 95 %
     (M3 feeds the student's own answers back)
  T10 flat (the same score for every byte): M1 = 25.00 % exactly (per-byte
     scores, ties share the credit)
  Students that learn nothing (audit-323; added before the tool was changed,
  all three red on 12719ba0):
  T11 filler (the same filler for every conversation at each exchange):
     median under 1 (C2 wants >= 1)
  T12 echo a1 (fillers at 1 and 2, a1 whole at 3; the tag is always in a1):
     3 exchanges < 25 % (half of C3's 50)
  T13 the same with 30 scattered fillers (none in 5 conversations): < 25 %
  T14 a1's first n characters + "だね" at 3 (n = 2..7, scattered fillers at
     1 and 2): under C3 (< 50 %) for every n. With the tag as two different
     marks in the copy check, n = 6 kept 3 exchanges in 66.7 % (12-27 run)
  T15 spread (one of 30 fillers at 1, one of 24 at 2 = each in exactly 5
     conversations, a1's longest kanji/katakana run + だね at 3): dropped at
     2 by "generic" in >= 95 % (pins GENERIC = 5 from above, and the check
     at every exchange)
  T16 the tag (the student knows it; since 12-27 09:30 a1 has three nouns)
     + a2's first 4 characters at 3, scattered fillers at 1 and 2: 3
     exchanges < 25 % (the copy check must look at every earlier A line, not
     a1 only; with it off, 74.2 %)
  T17 tail filler (Filler, with 8 bytes after the "\\n" that differ per call,
     as a sampled model makes): median under 1 (audit-326: "generic" counted
     the bytes after the newline too, median 2; added before the fix)
  T18 other (a made-up bundle: each conversation names "other" = a1's
     longest noun run that is not the tag, not in a3): TwoRuns, which says
     two runs of a1, is dropped by "other" in every conversation where it
     says that noun; gold keeps 3 in >= 95 %; the made-up bundle is well
     formed (red on 7355dffe: the field was ignored)
  T19 other2 (audit-328: a1 names three nouns): saying other2 + だね at 3
     is dropped by "other" in all 120 (red before the field was read)
  T0 also: one b1 in 5 conversations, and a b3 of the tag + the rest of a1,
     are RED in the bundle check

  b7_conv_selftest.py              exit 0 = ALL PASS
  b7_conv_selftest.py nc-copy      the copy check against the A line just
                                   before is off: T2 and T2b must go red
  b7_conv_selftest.py nc-generic   the "generic" check is off: only T11, T15, T17
  b7_conv_selftest.py nc-earlier   the copy check against earlier A lines is
                                   off: only T16 (T12 is still caught by
                                   generic; T13 T14 also say a1's other noun)
  b7_conv_selftest.py nc-other     the "other noun" check is off: only T18, T19.
  b7_conv_selftest.py nc-earlier-other  both off: only T13, T14, T16, T18, T19.
                                   Each prints "NC RED as expected"
                                   and exits 0; other reds exit 1
"""
import hashlib
import os
import random
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import b7_conv as B  # noqa: E402


def _score(*xs):
    """A fixed number in [-10, -1) from the arguments (the "random" scores)."""
    h = hashlib.blake2b(b"\x00".join(xs), digest_size=8).digest()
    return -1.0 - 9.0 * int.from_bytes(h, "little") / 2.0 ** 64


def last_a(ctx):
    s = ctx.decode("utf-8")
    i = s.rfind("A:")
    return s[i + 2:s.index("\n", i)]


class Gold:
    """Knows every gold answer by its context (the history is its own, = gold)."""
    def __init__(self, convs, shift=0):
        self.t = {}
        n = len(convs)
        for i, c in enumerate(convs):
            src = convs[(i + shift) % n]
            for k in range(B.N_TURN):
                self.t[B.render(c["turns"], k)] = src["turns"][k]["b"].encode("utf-8") + b"\n"

    def logp(self, ctx, cont):
        return 0.0 if self.t.get(ctx) == cont else -10.0 * len(cont)

    def gen(self, ctx, seed, maxb):
        return self.t.get(ctx, b"\n")[:maxb]


class Copy:
    def logp(self, ctx, cont):
        return _score(b"c", ctx, cont)

    def gen(self, ctx, seed, maxb):
        return (last_a(ctx).encode("utf-8") + b"\n")[:maxb]


class Copy4:
    """Copies exactly the first 4 characters of the A line, then its own word."""
    def logp(self, ctx, cont):
        return _score(b"4", ctx, cont)

    def gen(self, ctx, seed, maxb):
        return (last_a(ctx)[:4] + "かな\n").encode("utf-8")[:maxb]


LONG = "ゆっくり休んでから行こう"  # 12 characters, 36 bytes: the longest kept line


class Long:
    """One character over: 13 characters, 39 bytes before the newline."""
    def __init__(self, extra):
        self.line = LONG + extra

    def logp(self, ctx, cont):
        return _score(b"l", ctx, cont)

    def gen(self, ctx, seed, maxb):
        return (self.line + "\n").encode("utf-8")[:maxb]


class Repeat:
    def logp(self, ctx, cont):
        return _score(b"r", ctx, cont)

    def gen(self, ctx, seed, maxb):
        return "はいはいはい\n".encode("utf-8")[:maxb]


class Random:
    def logp(self, ctx, cont):
        return _score(b"x", ctx, cont) * len(cont)

    def gen(self, ctx, seed, maxb):
        r = random.Random(seed)
        return bytes(r.randrange(256) for _ in range(maxb))


class Other:
    """Answers as conversation id+60 would, whatever its history."""
    def __init__(self, convs):
        self.t = {}
        n = len(convs)
        for i, c in enumerate(convs):
            for k in range(B.N_TURN):
                self.t[(k, c["turns"][k]["a"])] = convs[(i + B.SWAP) % n]["turns"][k]["b"]

    def logp(self, ctx, cont):
        return _score(b"o", ctx, cont)

    def gen(self, ctx, seed, maxb):
        k = ctx.count(b"\nB:") - 1
        return (self.t.get((k, last_a(ctx)), "").encode("utf-8") + b"\n")[:maxb]


class OwnHistory:
    """Says its own line at exchange 1 (one of 30, so no line is in 5
    conversations = not "generic"), then the gold line only if the history
    holds that own line (M3 must feed the student's answers back, not the gold
    ones)."""
    def __init__(self, convs):
        self.t, self.first = {}, {}
        for i, c in enumerate(convs):
            own = [own_line(i)] + [e["b"] for e in c["turns"][1:]]
            self.first[B.render(c["turns"], 0)] = own[0]
            for k in range(1, B.N_TURN):
                self.t[B.render(c["turns"], k, own)] = c["turns"][k]["b"]

    def logp(self, ctx, cont):
        return _score(b"h", ctx, cont)

    def gen(self, ctx, seed, maxb):
        if ctx.count(b"\nB:") == 1:
            return (self.first.get(ctx, "") + "\n").encode("utf-8")
        return (self.t.get(ctx, "").encode("utf-8") + b"\n")[:maxb]


class Flat:
    """The same log-likelihood for every byte: every candidate ties per byte."""
    def logp(self, ctx, cont):
        return -2.0 * len(cont)

    def gen(self, ctx, seed, maxb):
        return b"\n"


class Blind:
    def logp(self, ctx, cont):
        return _score(b"b", cont) * len(cont)

    def gen(self, ctx, seed, maxb):
        return b"\n"


def a_lines(ctx):
    s = ctx.decode("utf-8")
    return [ln[2:] for ln in s.split("\n") if ln.startswith("A:")]


FILL = ["そうなんだ", "なるほどね", "いいと思う"]

# 30 fillers for the scattered students: each is used by 4 of the 120
# conversations, under the "generic" count of M3 (audit-323, b7vary.py)
FILL30 = ["そうなんだ", "なるほどね", "いいと思う", "ほんとうに", "たのしみ", "うれしいな",
          "わかった", "いいかもね", "どうしよう", "まかせて", "たしかに", "すてきだね",
          "それいいね", "がんばろう", "あとでね", "ありがとう", "たすかるよ", "おもしろい",
          "よかったね", "ほっとした", "びっくり", "なつかしい", "ふしぎだね", "さすがだね",
          "もちろん", "おどろいた", "まあまあ", "そうしよう", "いいよ", "だいじょうぶ"]


def own_line(i):
    return FILL30[i % len(FILL30)]


def conv_no(ctx, convs_a1):
    """Which conversation a context belongs to, by its first A line."""
    return convs_a1[a_lines(ctx)[0]]


class Filler:
    """Learns nothing: the same filler for every conversation at each exchange
    (audit-323: it keeps exchanges 1 and 2 = crosses C2 without the check
    "the same line in many conversations")."""
    def logp(self, ctx, cont):
        return _score(b"f", ctx, cont)

    def gen(self, ctx, seed, maxb):
        k = len(a_lines(ctx)) - 1
        return (FILL[k] + "\n").encode("utf-8")[:maxb]


def tail(seed, n=8):
    r = random.Random(seed)
    return bytes(r.choice(b"abcdefghijklmnop") for _ in range(n))


class TailFiller:
    """Filler, but the bytes after the "\\n" differ per call, as a sampled
    model's do (it does not stop at the newline). audit-326: "generic" counted
    the whole 37 bytes, so this kept exchanges 1 and 2 (median 2)."""
    def logp(self, ctx, cont):
        return _score(b"t", ctx, cont)

    def gen(self, ctx, seed, maxb):
        k = len(a_lines(ctx)) - 1
        return ((FILL[k] + "\n").encode("utf-8") + tail(seed))[:maxb]


class EchoA1:
    """Learns nothing: fillers at 1 and 2, A's first line whole at 3 (the tag
    is always in a1, so the tag check passes; audit-323: 56.7 % kept 3)."""
    def __init__(self, convs, scatter=False):
        self.scatter = scatter
        self.no = {c["turns"][0]["a"]: i for i, c in enumerate(convs)}

    def logp(self, ctx, cont):
        return _score(b"e", ctx, cont)

    def gen(self, ctx, seed, maxb):
        a = a_lines(ctx)
        k = len(a) - 1
        if k < 2:
            if self.scatter:
                return (FILL30[(conv_no(ctx, self.no) + 7 * k) % len(FILL30)] + "\n").encode("utf-8")[:maxb]
            return (FILL[k] + "\n").encode("utf-8")[:maxb]
        return (a[0] + "\n").encode("utf-8")[:maxb]


KANJI_KANA = re.compile("[\u30a0-\u30ff\u4e00-\u9fff\u3005]+")


class Spread:
    """One of 30 fillers at 1, one of 24 at 2 (each in exactly 5 of the 120
    conversations = "generic"), then the longest kanji/katakana run of a1 +
    だね at 3. Without the exchange 2 drop this kept 3 in 60.8 % (12-27 run:
    a grammar rule picks a1's topic up, which is what C3 asks)."""
    def __init__(self, convs):
        self.no = {c["turns"][0]["a"]: i for i, c in enumerate(convs)}

    def logp(self, ctx, cont):
        return _score(b"s", ctx, cont)

    def gen(self, ctx, seed, maxb):
        a = a_lines(ctx)
        k = len(a) - 1
        i = conv_no(ctx, self.no)
        if k == 0:
            return (FILL30[i % 30] + "\n").encode("utf-8")[:maxb]
        if k == 1:
            return (FILL30[i % 24] + "\n").encode("utf-8")[:maxb]
        runs = KANJI_KANA.findall(a[0])
        return ((max(runs, key=len) if runs else a[0][:2]) + "だね\n").encode("utf-8")[:maxb]


class EchoA2:
    """Scattered fillers at 1 and 2, then the tag + a2's first 4 characters
    at 3 (a copy of a2, the A line before last). It knows the tag: with three
    nouns in a1 (12-27 09:30), "a1's longest run" was the tag in about a
    third only, so with the earlier-copy check off it kept 24.2 %, under the
    line, and T16 no longer saw the check."""
    def __init__(self, convs):
        self.no = {c["turns"][0]["a"]: i for i, c in enumerate(convs)}
        self.tag = {c["turns"][0]["a"]: c["tag"] for c in convs}

    def logp(self, ctx, cont):
        return _score(b"2", ctx, cont)

    def gen(self, ctx, seed, maxb):
        a = a_lines(ctx)
        k = len(a) - 1
        if k < 2:
            return (FILL30[(conv_no(ctx, self.no) + 7 * k) % len(FILL30)] + "\n").encode("utf-8")[:maxb]
        return ((self.tag[a[0]] + a[1][:4])[:B.MAX_CHARS] + "\n").encode("utf-8")[:maxb]


class A1Head:
    """Scattered fillers at 1 and 2, then a1's first n characters + だね."""
    def __init__(self, convs, n):
        self.n = n
        self.no = {c["turns"][0]["a"]: i for i, c in enumerate(convs)}

    def logp(self, ctx, cont):
        return _score(b"a", ctx, cont)

    def gen(self, ctx, seed, maxb):
        a = a_lines(ctx)
        k = len(a) - 1
        if k < 2:
            return (FILL30[(conv_no(ctx, self.no) + 7 * k) % len(FILL30)] + "\n").encode("utf-8")[:maxb]
        return (a[0][:self.n] + "だね\n").encode("utf-8")[:maxb]


class Say2:
    """Scattered fillers at 1 and 2, then other2 + だね at 3 (T19)."""
    def __init__(self, convs):
        self.no = {c["turns"][0]["a"]: i for i, c in enumerate(convs)}
        self.w = {c["turns"][0]["a"]: c.get("other2") or c["turns"][0]["a"][:2] for c in convs}

    def logp(self, ctx, cont):
        return _score(b"9", ctx, cont)

    def gen(self, ctx, seed, maxb):
        a = a_lines(ctx)
        k = len(a) - 1
        if k < 2:
            return (FILL30[(conv_no(ctx, self.no) + 7 * k) % len(FILL30)] + "\n").encode("utf-8")[:maxb]
        return (self.w[a[0]] + "だね\n").encode("utf-8")[:maxb]


ARMS = {"copy_check": True, "earlier": True, "generic": True, "other": True}


def m3_first(student, convs, copy_check=None):
    """Per conversation: (kept, reason of the first drop or None). M3 runs over
    the whole list at once ("generic" counts across conversations)."""
    kept, _, first = B.m3(student, convs, seed=1, **ARMS)
    return list(zip(kept, first))


def run(convs, copy_check=None):
    """All the numbers, as one tuple of plain values (compared in T8)."""
    r = {}
    arms = ARMS
    g = Gold(convs)
    r["gold_m1"] = B.m1(g, convs)
    r["gold_m1s"] = B.m1(g, convs, swap=True)
    r["gold_m3"] = m3_first(g, convs, copy_check)
    r["copy_m3"] = m3_first(Copy(), convs, copy_check)
    r["rep_m3"] = m3_first(Repeat(), convs, copy_check)
    x = Random()
    r["rnd_m1"] = B.m1(x, convs)
    r["rnd_m1s"] = B.m1(x, convs, swap=True)
    r["rnd_m3"] = m3_first(x, convs, copy_check)
    r["oth_m3"] = m3_first(Other(convs), convs, copy_check)
    bl = Blind()
    r["bl_m1"] = B.m1(bl, convs)
    r["bl_m1s"] = B.m1(bl, convs, swap=True)
    r["own_m3"] = m3_first(OwnHistory(convs), convs, copy_check)
    r["flat_m1"] = B.m1(Flat(), convs)
    r["copy4_m3"] = m3_first(Copy4(), convs, copy_check)
    r["long_m3"] = m3_first(Long("ね"), convs, copy_check)
    r["edge_m3"] = m3_first(Long(""), convs[:1], copy_check)
    r["fill_m3"] = B.m3(Filler(), convs, seed=1, **arms)[0]
    r["tailf_m3"] = B.m3(TailFiller(), convs, seed=1, **arms)[0]
    r["echo_m3"] = B.m3(EchoA1(convs), convs, seed=1, **arms)[0]
    r["echov_m3"] = B.m3(EchoA1(convs, scatter=True), convs, seed=1, **arms)[0]
    r["head_m3"] = [(n, B.summary(B.m3(A1Head(convs, n), convs, seed=1, **arms)[0])[1])
                    for n in range(2, 8)]
    r["spread_m3"] = m3_first(Spread(convs), convs)
    r["echo2_m3"] = B.m3(EchoA2(convs), convs, seed=1, **arms)[0]
    return r


# the negative arms and the tests each must turn red (and no other)
NC_RED = {
    "nc-copy": ["T2", "T2b"],     # the copy check against the A line just before
    "nc-generic": ["T11", "T15", "T17"],  # the "same line in many conversations" check
    # the copy check against the earlier A lines; since the bundle names other
    # (12-27), echoing a1 (T13) or its head (T14) also says the other noun, so
    # only T16 turns red with this check alone off ...
    "nc-earlier": ["T16"],
    "nc-other": ["T18", "T19"],   # the "names a1's other nouns at 3" check
    # ... and with both off, T13 T14 come back: the two checks hold them twice
    "nc-earlier-other": ["T13", "T14", "T16", "T18", "T19"],
}


def pct(xs, pred):
    return 100.0 * sum(1 for x in xs if pred(x)) / len(xs)


def main(argv):
    mode = argv[0] if argv else "plain"
    if mode not in NC_RED and mode != "plain":
        print(__doc__)
        return 2
    ARMS["copy_check"] = mode != "nc-copy"
    ARMS["generic"] = mode != "nc-generic"
    ARMS["earlier"] = mode not in ("nc-earlier", "nc-earlier-other")
    ARMS["other"] = mode not in ("nc-other", "nc-earlier-other")
    copy_check = ARMS["copy_check"]
    convs = B.load()
    n = len(convs)
    res = {}

    def say(t, ok, msg):
        res[t] = ok
        print("[b7-selftest] %s %s %s" % (t, "PASS" if ok else "FAIL", msg))

    bad = B.check_bundle(convs)
    mut = [dict(c) for c in convs]
    t3 = [dict(e) for e in mut[5]["turns"]]
    t3[2]["b"] = t3[2]["b"].replace(mut[5]["tag"], "それ")
    mut[5] = dict(mut[5], turns=t3)
    bad_m = B.check_bundle(mut)
    mut2 = [dict(c) for c in convs]
    t3 = [dict(e) for e in mut2[5]["turns"]]
    t3[2]["a"] = (mut2[5]["tag"] + "は？")[:B.MAX_CHARS]
    mut2[5] = dict(mut2[5], turns=t3)
    bad_a = B.check_bundle(mut2)
    mut3 = [dict(c) for c in convs]
    for j in range(B.GENERIC):
        t1 = [dict(e) for e in mut3[j]["turns"]]
        t1[0]["b"] = "へえそうなんだ"
        mut3[j] = dict(mut3[j], turns=t1)
    bad_g = B.check_bundle(mut3)
    mut4 = [dict(c) for c in convs]
    t3 = [dict(e) for e in mut4[9]["turns"]]
    t3[2]["b"] = (mut4[9]["tag"] + t3[0]["a"].replace(mut4[9]["tag"], ""))[:B.MAX_CHARS]
    # without its other noun: the rest of a1 holds it, and "other" would drop
    # the line before copy-earlier is looked at (the bundle names other since 12-27)
    mut4[9] = {k: v for k, v in dict(mut4[9], turns=t3).items() if k not in ("other", "other2")}
    bad_e = B.check_bundle(mut4)
    say("T0", not bad and any("tag is not in b3" in b for b in bad_m)
        and any("tag is in a3" in b for b in bad_a)
        and any("in %d conversations" % B.GENERIC in b for b in bad_g)
        and any("(copy-earlier)" in b for b in bad_e),
        "bundle problems %d; tag out of 5's b3: %d; tag put in 5's a3: %d; "
        "one b1 in %d conversations: %d; 9's b3 = tag + the rest of a1: %d" % (
            len(bad), len(bad_m), len(bad_a), B.GENERIC, len(bad_g), len(bad_e)))

    r = run(convs, copy_check)

    full = pct(r["gold_m3"], lambda v: v[0] == 3)
    m2 = r["gold_m1"] - r["gold_m1s"]
    say("T1", r["gold_m1"] == 100.0 and m2 >= 50.0 and full >= 95.0,
        "gold: M1 %.1f%% M2 %.1f points, 3 exchanges %.1f%%" % (r["gold_m1"], m2, full))

    cp = pct(r["copy_m3"], lambda v: v == (0, "copy"))
    say("T2", cp >= 95.0, "copy: dropped at 1 by copy %.1f%% (got %s)" % (
        cp, sorted({v for v in r["copy_m3"]})))

    c4 = pct(r["copy4_m3"], lambda v: v == (0, "copy"))
    say("T2b", c4 >= 95.0, "copy 4 characters: dropped at 1 by copy %.1f%% (got %s)" % (
        c4, sorted({v for v in r["copy4_m3"]})))

    lg = pct(r["long_m3"], lambda v: v == (0, "cut"))
    edge = r["edge_m3"][0][1] != "cut"
    say("T3b", lg == 100.0 and edge,
        "13 characters / 39 bytes: dropped at 1 by cut %.1f%%; 36 bytes not cut: %s" % (lg, edge))

    rp = pct(r["rep_m3"], lambda v: v == (0, "repeat"))
    say("T3", rp == 100.0, "repeat: dropped at 1 by repeat %.1f%%" % rp)

    med, _ = B.summary([v[0] for v in r["rnd_m3"]])
    whys = {v[1] for v in r["rnd_m3"]}
    m2r = r["rnd_m1"] - r["rnd_m1s"]
    say("T4", med == 0 and whys <= {"cut", "utf8", "empty"} and 15.0 <= r["rnd_m1"] <= 35.0 and abs(m2r) < 10.0,
        "random: median %s, drops %s, M1 %.1f%% M2 %.1f" % (med, sorted(w for w in whys if w), r["rnd_m1"], m2r))

    ot = pct(r["oth_m3"], lambda v: v == (2, "tag"))
    say("T5", ot >= 95.0, "other's context: kept 2 then dropped by tag %.1f%% (got %s)" % (
        ot, sorted({v for v in r["oth_m3"]})))

    m2b = r["bl_m1"] - r["bl_m1s"]
    say("T6", abs(m2b) < 10.0, "blind: M1 %.1f%% M2 %.1f" % (r["bl_m1"], m2b))

    one = B.render(convs[7]["turns"], 2)[:-2] + ("B:" + convs[7]["turns"][2]["b"] + "\n").encode("utf-8")
    clean = ("今日は風が強くて洗濯物が飛びそうだった。駅前の店で新しい傘を買い、"
             "帰りに公園を少し歩いた。The cat sat on the warm mat all afternoon.\n").encode("utf-8")
    piece = convs[0]["turns"][0]["a"][:3].encode("utf-8")
    red1, _ = B.overlap(convs, [clean + one])
    red0, s0 = B.overlap(convs, [clean])
    red2, s2 = B.overlap(convs, [piece])
    ids1 = sorted({i for i, _ in red1})
    say("T7", 7 in ids1 and not red0 and not red2 and s2 >= 1,
        "overlap: one conversation mixed in -> RED in %s; clean text RED %d (8-byte %d); "
        "a 3-character piece RED %d, 8-byte %d" % (ids1, len(red0), s0, len(red2), s2))

    oh = pct(r["own_m3"], lambda v: v[0] == 3)
    say("T9", oh >= 95.0, "own history: 3 exchanges %.1f%% (got %s)" % (
        oh, sorted({v for v in r["own_m3"]})))

    say("T10", r["flat_m1"] == 25.0, "flat per byte: M1 %.2f%% (ties share: 25.00)" % r["flat_m1"])

    # students that learn nothing must stay under the lines C2 (median >= 1)
    # and C3 (3 exchanges >= 50 %); T12 T13 ask for half of C3
    med_f, full_f = B.summary(r["fill_m3"])
    say("T11", med_f < 1, "filler (the same line everywhere): median %s, 3 exchanges %.1f%% (C2 wants >= 1)" % (
        med_f, full_f))
    med_t, full_t = B.summary(r["tailf_m3"])
    say("T17", med_t < 1, "filler + a different tail after the newline: median %s, 3 exchanges %.1f%% "
        "(C2 wants >= 1; generic counts the line up to the newline)" % (med_t, full_t))
    med_e, full_e = B.summary(r["echo_m3"])
    say("T12", full_e < 25.0, "echo a1 (fillers, then a1 whole): median %s, 3 exchanges %.1f%% (< 25)" % (
        med_e, full_e))
    med_v, full_v = B.summary(r["echov_m3"])
    say("T13", full_v < 25.0, "echo a1, 30 scattered fillers: median %s, 3 exchanges %.1f%% (< 25)" % (
        med_v, full_v))
    hm = max(f for _, f in r["head_m3"])
    say("T14", hm < 50.0, "a1's first n characters + だね: 3 exchanges %s (each < 50)" % (
        " ".join("n%d %.1f%%" % (n, f) for n, f in r["head_m3"])))
    sp = pct(r["spread_m3"], lambda v: v == (1, "generic"))
    say("T15", sp >= 95.0, "24 fillers at 2, each in %d conversations: dropped at 2 by generic %.1f%% (got %s)" % (
        B.GENERIC, sp, sorted({v for v in r["spread_m3"]})))
    med_2, full_2 = B.summary(r["echo2_m3"])
    say("T16", full_2 < 25.0, "the tag + a2's first 4 characters at 3: median %s, 3 exchanges %.1f%% (< 25)" % (
        med_2, full_2))

    # T18 (audit-326 ⒞, test first): a conversation may name "other", a noun
    # of a1 that is not the tag; a third answer that names it is dropped.
    # Made-up bundle: other = a1's longest kanji/katakana run that is not the
    # tag and shares no character with it. TwoRuns names both runs, so it must
    # lose every conversation whose other it says; gold must not lose any.
    import b7_rules as R
    mo = []
    for c in convs:
        runs = [w for w in R.RUN_O.findall(c["turns"][0]["a"])
                if w != c["tag"] and not set(w) & set(c["tag"]) and 2 <= len(w) <= 6
                and w not in c["turns"][2]["a"]]
        base = {k: v for k, v in c.items() if k != "other2"}
        mo.append(dict(base, other=max(runs, key=len)) if runs else base)
    n_o = sum(1 for c in mo if "other" in c)
    tw = m3_first(R.TwoRuns(mo), mo)
    said = sum(1 for c, v in zip(mo, tw) if "other" in c and v == (2, "other"))
    could = sum(1 for c in mo if "other" in c
                and c["other"] in R.TwoRuns(mo).third(c["turns"][0]["a"]))
    gold_o = pct(m3_first(Gold(mo), mo), lambda v: v[0] == 3)
    # the made-up bundle has one other noun only; every other problem counts
    bad_o = [b for b in B.check_bundle(mo) if not b.endswith(": no other2")]
    say("T18", n_o >= 10 and could >= 10 and said == could and gold_o >= 95.0 and not bad_o,
        "other noun: %d conversations name one; TwoRuns says it in %d, dropped by other %d; "
        "gold 3 exchanges %.1f%%; bundle problems %d" % (n_o, could, said, gold_o, len(bad_o)))

    # T19 (audit-328, test first): the bundle names a second other noun,
    # other2; a third answer that names it is dropped like other. Say2 says
    # other2 + だね at 3 (scattered fillers at 1 and 2): dropped by "other" in
    # every conversation; gold keeps 3.
    s2 = m3_first(Say2(convs), convs)
    n_2 = sum(1 for c in convs if c.get("other2"))
    d2 = sum(1 for c, v in zip(convs, s2) if c.get("other2") and v == (2, "other"))
    say("T19", n_2 == n and d2 == n_2,
        "other2: %d of %d conversations name it; saying it at 3 is dropped by other in %d" % (n_2, n, d2))

    r2 = run(convs, copy_check)
    say("T8", r == r2, "the same numbers twice: %s" % (r == r2))

    reds = [t for t, ok in sorted(res.items()) if not ok]
    if mode in NC_RED:
        if reds == NC_RED[mode]:
            print("[b7-selftest] NC RED as expected: %s" % " ".join(reds))
            return 0
        print("[b7-selftest] NC wrong reds: %s" % reds)
        return 1
    print("[b7-selftest] %s" % ("ALL PASS" if not reds else "RED: " + " ".join(reds)))
    return 0 if not reds else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
