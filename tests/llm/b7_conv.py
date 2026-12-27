#!/usr/bin/env python3
"""b7_conv.py - B7 "the conversation continues" (#54): the bundle, M1..M3, the overlap check.

Fixed before anything was measured, in
docs/architecture/30-module/research/conversation-continues.md sections 1, 2 and 4.

The bundle (tests/llm/b7_conv3.jsonl): 120 everyday Japanese conversations of
3 exchanges, one per line: {"id": n, "tag": "カレー", "turns": [{"a": .., "b": ..} x 3]}.
A speaks, B (= the student) answers; an utterance is 1..12 characters. Each
conversation names its tag word (2..4 characters) in A's first line, A asks
about it in the third without naming it (else copying a3 passes the tag check),
and B's third answer holds it. Hand-written for tests;
it goes into neither the kernel nor any training. No family talk, no ark records.

A context is the lines "A:<a>\\n" and "B:<b>\\n" in turn, ending with "B:".
A student answers with the bytes up to the first "\\n".

  M1 choose: for each of the 360 answers, the right one and 3 answers of other
     conversations at the same exchange, the 3 closest in byte length; the one
     with the highest log-likelihood per byte (answer + "\\n") is chosen. Ties
     share the credit (k tied with the right one -> 1/k). Chance is 25 %.
  M2 use the context: M1 with the gold history of another conversation
     (id + 60 mod 120, same exchange) in place of the real one, same
     candidates; M2 = M1 - M1(swapped), in points.
  M3 continue: from a fixed seed the student makes one line per exchange; its
     own answers become the history of the next. A line is dropped, first hit:
       cut     no "\\n" within 36 bytes (the line does not end)
       empty   nothing before the "\\n"
       utf8    not valid UTF-8
       repeat  a 3-character run occurs twice or more (overlaps count)
       other   (exchange 3 only, when the conversation has "other" / "other2":
               the two nouns of a1 that are not the tag) the line names one
               (audit-326: a rule that says a1's nouns kept 3 exchanges in
               78.3 %; audit-328: with two nouns, a rule picking one by its
               look kept 50.8 %, so a1 names three)
       copy    a 4-character run of the A line just before it
       copy-earlier  a 4-character run of an earlier A line, the tag word
               made one same mark in both (audit-323: else saying a1 again at
               exchange 3 passes the tag check, as the tag is always in a1)
       tag     (exchange 3 only) the tag word is missing
     and, counted over the whole bundle once every conversation is played:
       generic the same answer (the bytes up to the "\\n"; what comes after it
               is not the answer, audit-326) at the same exchange in GENERIC (5) or more of
               the conversations (audit-323: else a student that says
               "そうなんだ" everywhere keeps exchanges 1 and 2 = crosses C2);
               checked after the reasons above for the same line
     "turns" = exchanges kept from the start before the first drop (0..3).
  No model judges; everything is counted.

  overlap: any 24-byte run (8 characters) of an utterance found in a training
     text -> RED; 8-byte runs are only counted. Bytes stay UTF-8 (b3_filter.py
     maps to ASCII and drops Japanese, lines 102-103).

A student is an object with logp(ctx: bytes, cont: bytes) -> float (natural
log, summed) and gen(ctx: bytes, seed: int, maxb: int) -> bytes. The fake
students of the self-test are in b7_conv_selftest.py; a real one is added
after the audit.

  b7_conv.py check [bundle]                    exit 0 = the bundle is well formed
  b7_conv.py overlap [--bundle B] TRAIN...      exit 0 = no 24-byte run shared
"""
import hashlib
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
BUNDLE = os.path.join(HERE, "b7_conv3.jsonl")
N_CONV = 120
N_TURN = 3
MAX_CHARS = 12
LINE_MAX = 36           # bytes before the "\n" of an answer
RUN = 24                # overlap: RED
SMALL_RUN = 8           # overlap: counted only
SWAP = 60               # M2: the other conversation is id + 60 mod 120
N_DISTRACT = 3
GENERIC = 5             # M3: the same line at one exchange in >= 5 conversations


def load(path=BUNDLE):
    out = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line:
                out.append(json.loads(line))
    return out


def check_bundle(convs):
    """Return a list of problems (empty = well formed)."""
    bad = []
    if len(convs) != N_CONV:
        bad.append("%d conversations, want %d" % (len(convs), N_CONV))
    ids = [c.get("id") for c in convs]
    if ids != list(range(len(convs))):
        bad.append("ids are not 0..n-1 in order")
    seen = set()
    for c in convs:
        i, tag, t = c.get("id"), c.get("tag", ""), c.get("turns", [])
        if not (2 <= len(tag) <= 4):
            bad.append("%s: tag %r is not 2..4 characters" % (i, tag))
        if len(t) != N_TURN:
            bad.append("%s: %d exchanges" % (i, len(t)))
            continue
        for k, e in enumerate(t):
            for who in ("a", "b"):
                u = e.get(who, "")
                if not (1 <= len(u) <= MAX_CHARS):
                    bad.append("%s: %s%d %r is %d characters" % (i, who, k + 1, u, len(u)))
                if "\n" in u or "\r" in u or ":" in u:
                    bad.append("%s: %s%d has a newline or ':'" % (i, who, k + 1))
                if len(u.encode("utf-8")) > LINE_MAX:
                    bad.append("%s: %s%d is over %d bytes" % (i, who, k + 1, LINE_MAX))
        if tag not in t[0]["a"]:
            bad.append("%s: the tag is not in a1" % i)
        if tag not in t[2]["b"]:
            bad.append("%s: the tag is not in b3" % i)
        if tag in t[2]["a"]:
            # a3 asks about the tag without naming it: copying a3 would pass
            # the tag check of M3 without any memory of exchange 1
            bad.append("%s: the tag is in a3" % i)
        other = c.get("other")
        if other is None:
            # audit-327 hole 1: without other, "say a1's nouns" keeps the
            # third exchange again, and nothing else notices
            bad.append("%s: no other" % i)
        else:
            # audit-326 ⒞: a noun of a1 that is not the tag, so that a rule
            # "say a1's nouns" does not keep the third exchange
            if not (2 <= len(other) <= 6) or other not in t[0]["a"]:
                bad.append("%s: other %r is not 2..6 characters of a1" % (i, other))
            if set(other) & set(tag):
                bad.append("%s: other %r shares a character with the tag" % (i, other))
            if other in t[2]["a"]:
                bad.append("%s: other %r is in a3" % (i, other))
        other2 = c.get("other2")
        if other2 is None:
            # audit-328: with two nouns in a1, a rule that does not read picks
            # the tag half the time and C3's 50 % is a coin; a third noun
            # brings that to about a third
            bad.append("%s: no other2" % i)
        else:
            if not (2 <= len(other2) <= 6) or other2 not in t[0]["a"]:
                bad.append("%s: other2 %r is not 2..6 characters of a1" % (i, other2))
            if set(other2) & set(tag):
                bad.append("%s: other2 %r shares a character with the tag" % (i, other2))
            if other2 in t[2]["a"]:
                bad.append("%s: other2 %r is in a3" % (i, other2))
            if other is not None and (other2 in other or other in other2):
                bad.append("%s: other2 %r and other %r are one noun" % (i, other2, other))
        for k, e in enumerate(t):
            why = drop_reason(e["b"].encode("utf-8") + b"\n", e["a"], tag if k == 2 else None,
                              earlier=[t[q]["a"] for q in range(k)], word=tag,
                              other=others(c) if k == 2 else None)
            if why:
                bad.append("%s: gold b%d %r is dropped by M3 (%s)" % (i, k + 1, e["b"], why))
        key = tuple(e["a"] + "|" + e["b"] for e in t)
        if key in seen:
            bad.append("%s: the same conversation twice" % i)
        seen.add(key)
    for k in range(N_TURN):
        n = {}
        for c in convs:
            if len(c.get("turns", [])) == N_TURN:
                b = c["turns"][k]["b"]
                n[b] = n.get(b, 0) + 1
        for b, v in sorted(n.items()):
            if v >= GENERIC:
                bad.append("gold b%d %r is in %d conversations (M3 drops it as generic)" % (k + 1, b, v))
    return bad


def others(c):
    """The nouns of a1 that are not the tag (other, other2; those present)."""
    return [w for w in (c.get("other"), c.get("other2")) if w]


def render(turns, upto, answers=None):
    """Context for exchange `upto` (0-based): the history, then A's line, then "B:".
    answers: B's lines to use for the history (default: the gold ones)."""
    s = []
    for k in range(upto):
        b = answers[k] if answers is not None else turns[k]["b"]
        s.append("A:" + turns[k]["a"] + "\n" + "B:" + b + "\n")
    s.append("A:" + turns[upto]["a"] + "\n" + "B:")
    return "".join(s).encode("utf-8")


def _h(*xs):
    return hashlib.blake2b("|".join(str(x) for x in xs).encode(), digest_size=8).hexdigest()


def distractors(convs, i, k):
    """The 3 answers of other conversations at exchange k closest in byte length
    to conversation i's (ties broken by a fixed hash), distinct from the gold."""
    gold = convs[i]["turns"][k]["b"]
    gl = len(gold.encode("utf-8"))
    pool = []
    for j, c in enumerate(convs):
        b = c["turns"][k]["b"]
        if j == i or b == gold:
            continue
        pool.append((abs(len(b.encode("utf-8")) - gl), _h("d", i, k, j), b))
    pool.sort()
    out = []
    for _, _, b in pool:
        if b not in out:
            out.append(b)
        if len(out) == N_DISTRACT:
            break
    return out


def m1(student, convs, swap=False):
    """M1 in percent (with swap: the context of conversation id+60)."""
    credit, n = 0.0, 0
    for i, c in enumerate(convs):
        ctx_c = convs[(i + SWAP) % len(convs)] if swap else c
        for k in range(N_TURN):
            ctx = render(ctx_c["turns"], k)
            cands = [c["turns"][k]["b"]] + distractors(convs, i, k)
            sc = []
            for b in cands:
                cont = b.encode("utf-8") + b"\n"
                sc.append(student.logp(ctx, cont) / len(cont))
            top = max(sc)
            tied = [j for j, v in enumerate(sc) if v == top]
            if 0 in tied:
                credit += 1.0 / len(tied)
            n += 1
    return 100.0 * credit / n


def utf8_ok(b):
    try:
        b.decode("utf-8")
        return True
    except UnicodeDecodeError:
        return False


def copies_earlier(s, earlier, word):
    """A 4-character run of s in one of the earlier A lines, the tag word made
    one same mark in both: naming the tag alone (which B3 must do) is not a
    copy, but the tag with 3 of the characters next to it in a1 is (with two
    different marks, saying a1's first 5 or 6 characters kept 3 exchanges in
    62.5 / 66.7 % of the bundle: pk-scratch/b7fix/shortcut.py)."""
    s2 = s.replace(word, "\x00") if word else s
    for a in earlier:
        a2 = a.replace(word, "\x00") if word else a
        for j in range(len(s2) - 3):
            if s2[j:j + 4] in a2:
                return True
    return False


def drop_reason(line, prev_a, tag=None, copy_check=True, earlier=(), word=None, other=None):
    """line: the bytes the student made (up to LINE_MAX + 1). None = kept.
    earlier: the A lines before prev_a (checked with the tag word taken out).
    other: (exchange 3 only) the nouns of a1 that are not the tag (a list, or
    one string); naming any of them drops."""
    nl = line.find(b"\n")
    if nl < 0 or nl > LINE_MAX:
        return "cut"
    r = line[:nl]
    if not r:
        return "empty"
    if not utf8_ok(r):
        return "utf8"
    s = r.decode("utf-8")
    tri = {}
    for j in range(len(s) - 2):
        tri[s[j:j + 3]] = tri.get(s[j:j + 3], 0) + 1
    if any(v >= 2 for v in tri.values()):
        return "repeat"
    if other:
        for w in ([other] if isinstance(other, str) else other):
            if w and w in s:
                return "other"
    if copy_check:
        for j in range(len(s) - 3):
            if s[j:j + 4] in prev_a:
                return "copy"
    if earlier and copies_earlier(s, earlier, word):
        return "copy-earlier"
    if tag is not None and tag not in s:
        return "tag"
    return None


def head(line):
    """The bytes up to and with the first "\\n" (the answer); a line with no
    newline is kept whole (it is cut anyway). audit-326: a sampled student goes
    on after the newline, and counting those bytes let one filler with a
    different tail per conversation escape "generic" (T17)."""
    nl = line.find(b"\n")
    return line if nl < 0 else line[:nl + 1]


def m3(student, convs, seed=1, copy_check=True, earlier=True, generic=True, other=True):
    """Returns (turns kept per conversation, drop reasons {reason: count},
    the first drop reason per conversation or None).

    Two passes: first every conversation is played until its first drop by the
    checks of one line; then a line the student made at the same exchange in
    GENERIC or more of the conversations (all lines it made count, dropped or
    not) is dropped too ("generic"), and the turns are counted again.
    earlier / generic / other = False are the negative arms."""
    lines, local = [], []
    made = [{} for _ in range(N_TURN)]
    for i, c in enumerate(convs):
        t, answers, row, r = c["turns"], [], [], None
        for k in range(N_TURN):
            ctx = render(t, k, answers)
            line = student.gen(ctx, seed * 1000003 + i * 7 + k, LINE_MAX + 1)
            line = head(line)
            row.append(line)
            made[k][line] = made[k].get(line, 0) + 1
            r = drop_reason(line, t[k]["a"], c["tag"] if k == 2 else None, copy_check,
                            [t[q]["a"] for q in range(k)] if earlier else (), c["tag"],
                            others(c) if k == 2 and other else None)
            if r:
                break
            answers.append(line[:line.find(b"\n")].decode("utf-8"))
        lines.append(row)
        local.append(r)
    kept, why, first = [], {}, []
    for i in range(len(convs)):
        n, r = 0, None
        for k, line in enumerate(lines[i]):
            if k == len(lines[i]) - 1 and local[i]:
                r = local[i]
                break
            if generic and made[k][line] >= GENERIC:
                r = "generic"
                break
            n += 1
        if r:
            why[r] = why.get(r, 0) + 1
        kept.append(n)
        first.append(r)
    return kept, why, first


def summary(kept):
    s = sorted(kept)
    med = s[len(s) // 2] if len(s) % 2 else (s[len(s) // 2 - 1] + s[len(s) // 2]) / 2.0
    full = 100.0 * sum(1 for v in kept if v == N_TURN) / len(kept)
    return med, full


def run_keys(b, n):
    return {b[i:i + n] for i in range(len(b) - n + 1)}


def overlap(convs, train_texts):
    """Returns (list of (id, utterance) with a RUN-byte run in a training text,
    number of utterances with a SMALL_RUN-byte run)."""
    big, small = set(), set()
    for t in train_texts:
        big |= run_keys(t, RUN)
        small |= run_keys(t, SMALL_RUN)
    red, n_small = [], 0
    for c in convs:
        for e in c["turns"]:
            for who in ("a", "b"):
                u = e[who].encode("utf-8")
                if run_keys(u, RUN) & big:
                    red.append((c["id"], e[who]))
                if run_keys(u, SMALL_RUN) & small:
                    n_small += 1
    return red, n_small


def main(argv):
    if argv and argv[0] == "check":
        convs = load(argv[1] if len(argv) > 1 else BUNDLE)
        bad = check_bundle(convs)
        for b in bad[:40]:
            print("[b7-conv] bundle: " + b)
        print("[b7-conv] bundle %s: %d conversations, %d problem(s)" % (
            "OK" if not bad else "RED", len(convs), len(bad)))
        return 0 if not bad else 1
    if argv and argv[0] == "overlap":
        a, bundle = argv[1:], BUNDLE
        if len(a) >= 2 and a[0] == "--bundle":
            bundle, a = a[1], a[2:]
        if not a:
            print(__doc__)
            return 2
        texts = []
        for p in a:
            with open(p, "rb") as f:
                texts.append(f.read())
        red, n_small = overlap(load(bundle), texts)
        for i, u in red[:20]:
            print("[b7-conv] overlap: conversation %s %r has a %d-byte run of a training text" % (i, u, RUN))
        print("[b7-conv] overlap %s: %d utterance(s) with a %d-byte run, %d with an %d-byte run (counted only)" % (
            "OK" if not red else "RED", len(red), RUN, n_small, SMALL_RUN))
        return 0 if not red else 1
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
