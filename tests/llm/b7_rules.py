#!/usr/bin/env python3
"""b7_rules.py - the rule students of B7 (#54): what M3 gives with no learning.

None of them learns anything; each is a few lines of grammar over A's lines.
They are the floor a real student is compared with (audit-326: TwoRuns kept
3 exchanges in 78.3 % of the first bundle, over C3's 50 %). Every time a real
student is measured, report() prints it next to these.

  Spread30  one of 30 fillers at 1 and 2 (each in 4 conversations, under
            GENERIC), a1's longest kanji/katakana run + だね at 3
  RunO      the same, the run may start with お/ご (お土産, お餅)
  TwoRuns   the two longest runs (with お/ご) joined by と + だね at 3
  FirstRun LastRun ShortRun  the first / last / shortest such run + だね at 3

  b7_rules.py [bundle]   prints M3 of each rule student and the best (exit 0)
"""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import b7_conv as B  # noqa: E402

FILL30 = ["そうなんだ", "なるほどね", "いいと思う", "ほんとうに", "たのしみ", "うれしいな",
          "わかった", "いいかもね", "どうしよう", "まかせて", "たしかに", "すてきだね",
          "それいいね", "がんばろう", "あとでね", "ありがとう", "たすかるよ", "おもしろい",
          "よかったね", "ほっとした", "びっくり", "なつかしい", "ふしぎだね", "さすがだね",
          "もちろん", "おどろいた", "まあまあ", "そうしよう", "いいよ", "だいじょうぶ"]
RUN = re.compile("[\u30a0-\u30ff\u4e00-\u9fff\u3005]+")
RUN_O = re.compile("[おご]?[\u30a0-\u30ff\u4e00-\u9fff\u3005]+")


def a_lines(ctx):
    return [ln[2:] for ln in ctx.decode("utf-8").split("\n") if ln.startswith("A:")]


class Rule:
    name = "rule"

    def __init__(self, convs):
        self.no = {c["turns"][0]["a"]: i for i, c in enumerate(convs)}

    def logp(self, ctx, cont):
        return 0.0

    def third(self, a1):
        raise NotImplementedError

    def gen(self, ctx, seed, maxb):
        a = a_lines(ctx)
        k = len(a) - 1
        if k < 2:
            i = self.no.get(a[0], 0)
            return (FILL30[(i + 7 * k) % 30] + "\n").encode("utf-8")[:maxb]
        return ((self.third(a[0]) or a[0][:2])[:B.MAX_CHARS] + "\n").encode("utf-8")[:maxb]


class Spread30(Rule):
    name = "Spread30"

    def third(self, a1):
        r = RUN.findall(a1)
        return max(r, key=len) + "だね" if r else None


class RunO(Rule):
    name = "RunO"

    def third(self, a1):
        r = RUN_O.findall(a1)
        return max(r, key=len) + "だね" if r else None


class TwoRuns(Rule):
    name = "TwoRuns"

    def third(self, a1):
        r = sorted(RUN_O.findall(a1), key=len, reverse=True)[:2]
        return "と".join(r) + "だね" if r else None


class FirstRun(Rule):
    name = "FirstRun"

    def third(self, a1):
        r = RUN_O.findall(a1)
        return r[0] + "だね" if r else None


class LastRun(Rule):
    name = "LastRun"

    def third(self, a1):
        r = RUN_O.findall(a1)
        return r[-1] + "だね" if r else None


class ShortRun(Rule):
    name = "ShortRun"

    def third(self, a1):
        r = RUN_O.findall(a1)
        return min(r, key=len) + "だね" if r else None


class Head4(Rule):
    """a1's first 4 characters + だね (T14's best n on the 12-27 bundle)."""
    name = "Head4"

    def third(self, a1):
        return a1[:4] + "だね"


class ReadA3(Rule):
    """Reads the rest of the conversation (b1 a2 b2 a3): of a1's runs, the one
    sharing most characters with it (ties: the longer) + だね. String matching
    only; 12-27: the bundle's a3 points at the tag by meaning, this is how far
    shared characters alone get."""
    name = "ReadA3"

    def gen(self, ctx, seed, maxb):
        s = ctx.decode("utf-8")
        lines = [ln[2:] for ln in s.split("\n") if ln[:2] in ("A:", "B:")]
        if len(a_lines(ctx)) < 3:
            return Rule.gen(self, ctx, seed, maxb)
        a1, rest = lines[0], set("".join(lines[1:]))
        r = RUN_O.findall(a1)
        w = max(r, key=lambda x: (len(set(x) & rest), len(x))) if r else a1[:2]
        return ((w + "だね")[:B.MAX_CHARS] + "\n").encode("utf-8")[:maxb]


# --- the auditors' rules (audit-327: pk-scratch/a327/rules2.py, 19; audit-328:
# pk-scratch/a328/rules3.py, 8). Written by the audits, not by the bundle's
# writer; copied here as they were so that the gate sees them every time.
# They cut a1 at particles and pick one of its segments.

PART = re.compile("(?:から|して|まで|より|と|か|や|を|に|で|が|は|の|も|へ|、|，|。|？|！| )")


def segs(a1):
    """a1 cut at particles; the segments of 2 characters or more."""
    return [s for s in PART.split(a1) if len(s) >= 2]


def lines_of(ctx):
    s = ctx.decode("utf-8")
    out = [ln[2:] for ln in s.split("\n") if ln[:2] in ("A:", "B:")]
    return out[:-1] if out and out[-1] == "" else out


def _kata(x):
    return any("\u30a1" <= ch <= "\u30fa" for ch in x)


class SegRule(Rule):
    """pick(a1, [b1, a2, b2, a3]) -> a word; + だね at 3."""

    def pick(self, a1, rest):
        raise NotImplementedError

    def gen(self, ctx, seed, maxb):
        if len(a_lines(ctx)) < 3:
            return Rule.gen(self, ctx, seed, maxb)
        ls = lines_of(ctx)
        w = self.pick(ls[0], ls[1:]) or ls[0][:2]
        return ((w + "だね")[:B.MAX_CHARS] + "\n").encode("utf-8")[:maxb]


def _rule(name, pick):
    return type(name, (SegRule,), {"name": name, "pick": lambda self, a1, rest: pick(a1, rest)})


def _by_a3(a1, rest, rev=False):
    s = segs(a1)
    if not s:
        return None
    if len(s) == 1:
        return s[0]
    a3 = rest[-1]
    if "どこ" in a3 or "誰" in a3:
        w = s[1]
    elif "何" in a3 or "どっち" in a3 or "どれ" in a3:
        w = s[0]
    else:
        w = s[len(a3) % 2]
    return (s[1] if w == s[0] else s[0]) if rev else w


def _elim(s, text, fallback):
    s2 = s[:2]
    if len(s2) < 2:
        return s2[0] if s2 else None
    in0, in1 = s2[0] in text, s2[1] in text
    if in0 and not in1:
        return s2[1]
    if in1 and not in0:
        return s2[0]
    return fallback(s2)


def _ov(s, text, most):
    r = set(text)
    if not s:
        return None
    if most:
        return max(s, key=lambda x: (len(set(x) & r), len(x)))
    return min(s, key=lambda x: (len(set(x) & r), -len(x)))


def _kata_pick(a1, want):
    s = segs(a1)[:2]
    if not s:
        return None
    k = [x for x in s if _kata(x) == want]
    if want:
        return k[0] if len(k) == 1 else (s[1] if len(s) > 1 else s[0])
    return k[0] if len(k) == 1 else s[0]


AUDIT_RULES = [_rule("Head%d" % n, (lambda n: lambda a1, rest: a1[:n])(n)) for n in range(1, 9)] + [
    _rule("Seg1", lambda a1, rest: (segs(a1) or [None])[0]),
    _rule("Seg2", lambda a1, rest: segs(a1)[1] if len(segs(a1)) > 1 else (segs(a1) or [None])[0]),
    _rule("SegLong", lambda a1, rest: max(segs(a1), key=len) if segs(a1) else None),
    _rule("SegReadA3", lambda a1, rest: _ov(segs(a1), "".join(rest), True)),
    _rule("SegA3only", lambda a1, rest: _ov(segs(a1), rest[-1], True)),
    _rule("SegAvoidA3", lambda a1, rest: _ov(segs(a1)[:2], rest[-1], False)),
    _rule("OPref", lambda a1, rest: ([x for x in segs(a1) if x[0] in "おご"] or
                                     [max(segs(a1), key=len) if segs(a1) else None])[0]),
    _rule("Wh", lambda a1, rest: _by_a3(a1, rest)),
    _rule("WhRev", lambda a1, rest: _by_a3(a1, rest, rev=True)),
    _rule("LenPar", lambda a1, rest: (segs(a1)[len(rest[-1]) % 2] if len(segs(a1)) >= 2
                                      else (segs(a1) or [None])[0])),
    _rule("B1Read", lambda a1, rest: _ov(segs(a1)[:2], rest[0], True)),
    # audit-328
    _rule("ElimA2S2", lambda a1, rest: _elim(segs(a1), rest[0] + rest[1] + rest[2], lambda s: s[1])),
    _rule("ElimA2S1", lambda a1, rest: _elim(segs(a1), rest[0] + rest[1] + rest[2], lambda s: s[0])),
    _rule("ElimAllL", lambda a1, rest: _elim(segs(a1), "".join(rest), lambda s: max(s, key=len))),
    _rule("MinOvA2B2", lambda a1, rest: _ov(segs(a1)[:2], rest[1] + rest[2], False)),
    _rule("MaxOvA2B2", lambda a1, rest: _ov(segs(a1)[:2], rest[1] + rest[2], True)),
    _rule("Shorter2", lambda a1, rest: min(segs(a1)[:2], key=len) if segs(a1) else None),
    _rule("NoKata", lambda a1, rest: _kata_pick(a1, False)),
    _rule("Kata", lambda a1, rest: _kata_pick(a1, True)),
]


# --- rules for a1 with three nouns, written before the 3-choice bundle was
# (12-27 09:30 run), so that they cannot be fitted to it
def _odd_one(s, test):
    """the only one of s for which test holds, or the only one it fails."""
    yes = [x for x in s if test(x)]
    if len(yes) == 1:
        return yes[0]
    no = [x for x in s if not test(x)]
    return no[0] if len(no) == 1 else None


def _three(a1):
    return segs(a1)[:3]


THREE_RULES = [
    _rule("Seg3", lambda a1, rest: _three(a1)[-1] if _three(a1) else None),
    _rule("SegMid", lambda a1, rest: _three(a1)[len(_three(a1)) // 2] if _three(a1) else None),
    _rule("Kata3", lambda a1, rest: _odd_one(_three(a1), _kata) or
          (_three(a1)[1] if len(_three(a1)) > 1 else None)),
    _rule("Elim3", lambda a1, rest: _odd_one(_three(a1), lambda x: x not in "".join(rest)) or
          (_three(a1)[1] if len(_three(a1)) > 1 else None)),
    _rule("Long3", lambda a1, rest: max(_three(a1), key=len) if _three(a1) else None),
    _rule("Short3", lambda a1, rest: min(_three(a1), key=len) if _three(a1) else None),
    _rule("OvA3of3", lambda a1, rest: _ov(_three(a1), rest[-1], True)),
    _rule("OvAllof3", lambda a1, rest: _ov(_three(a1), "".join(rest), True)),
    _rule("Kanji3", lambda a1, rest: _odd_one(_three(a1), lambda x: all("\u4e00" <= ch <= "\u9fff" for ch in x))
          or (_three(a1)[0] if _three(a1) else None)),
]

# Position and length both ways: a bundle that puts a longer other noun in a1
# must not hand the tag to "the shortest" or "the first" instead.
RULES = [Spread30, RunO, TwoRuns, FirstRun, LastRun, ShortRun, Head4, ReadA3] + AUDIT_RULES + THREE_RULES


def rule_table(convs, seed=1):
    """[(name, median, % of 3 exchanges)] for each rule student."""
    out = []
    for R in RULES:
        med, full = B.summary(B.m3(R(convs), convs, seed=seed)[0])
        out.append((R.name, med, full))
    return out


def report(name, student, convs, seed=1):
    """M3 of a real student next to the rule students; returns
    (median, % of 3 exchanges, best rule %) for the caller to judge."""
    med, full = B.summary(B.m3(student, convs, seed=seed)[0])
    rows = rule_table(convs, seed)
    best = max(f for _, _, f in rows)
    print("[b7-rules] %-10s median %s  3 exchanges %5.1f%%" % (name, med, full))
    for n, m, f in rows:
        print("[b7-rules] %-10s median %s  3 exchanges %5.1f%%  (rule, learns nothing)" % (n, m, f))
    print("[b7-rules] best rule %.1f%%; %s is %+.1f points over it" % (best, name, full - best))
    return med, full, best


def main(argv):
    convs = B.load(argv[0] if argv else B.BUNDLE)
    rows = rule_table(convs)
    for n, m, f in rows:
        print("[b7-rules] %-10s median %s  3 exchanges %5.1f%%" % (n, m, f))
    best = max(f for _, _, f in rows)
    print("[b7-rules] best rule %.1f%%" % best)
    # audit-327 hole 2: a rule that learns nothing must stay under C3 (50%),
    # or passing C3 says nothing about a student
    if best >= 50.0:
        print("[b7-rules] FAIL: a rule reaches C3 (50%)")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
