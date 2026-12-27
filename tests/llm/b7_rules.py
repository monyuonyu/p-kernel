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


# Position and length both ways: a bundle that puts a longer other noun in a1
# must not hand the tag to "the shortest" or "the first" instead.
RULES = [Spread30, RunO, TwoRuns, FirstRun, LastRun, ShortRun, Head4, ReadA3]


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
