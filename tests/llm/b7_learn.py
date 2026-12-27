#!/usr/bin/env python3
"""b7_learn.py - the tools of B7's first learning step (#54, #66 item 2).

Design, fixed before anything is made: docs/architecture/30-module/research/b7-learn1.md.
Self-test: b7_learn_selftest.py (written first; a fake bundle and a fake teacher).

The teacher (b7_teach.py, needs torch) writes everyday conversations in the
bundle's form (b7_conv.py, conversation-continues.md section 1):

  3 exchanges "A:<a>\\n" "B:<b>\\n"; an utterance is 1..12 characters, no ':'
  and no newline; the tag word is in a1, not in a3, and in b3. Each B line
  must also pass M3's own drop rules (b7_conv.drop_reason: repeat, copy,
  copy-earlier, tag), so the texts do not teach what M3 drops.

The tag of each conversation is drawn with a fixed seed from the noun table
b7_learn_nouns.txt, which is committed before any conversation is made. The
prompt (EXAMPLES, PREFACE) is committed too. Whoever makes the texts does not
open b7_conv3.jsonl: `gate` says how many utterances of the bundle share a
24-byte run with a training text, never which.

  b7_learn.py prompt TAG                       the prompt for one tag
  b7_learn.py select IN.jsonl OUT.jsonl        q1 q3 q4 (b3_filter.py's, in UTF-8)
  b7_learn.py separate IN.jsonl OUT.jsonl      drop conversations with a 24-byte run of the bundle (count only)
  b7_learn.py text IN.jsonl OUT.txt            the training bytes
  b7_learn.py n1 IN.jsonl OUT.jsonl SEED       negative N1: same-position swaps
  b7_learn.py n2 IN.txt OUT.txt SEED           negative N2: one bundle conversation mixed in
  b7_learn.py gate [--bundle B] TRAIN...       exit 0 = no 24-byte run shared; 1 = RED
"""
import copy as _copy
import hashlib
import json
import os
import random
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import b7_conv as C  # noqa: E402

NOUNS = os.path.join(HERE, "b7_learn_nouns.txt")
MAX_CHARS = C.MAX_CHARS
Q1_ZLIB = 0.30
Q3_RUN = 64
Q4_GRAM = 5
Q4_JACCARD = 0.8
Q4_COMMON = 200        # a 5-gram in more kept texts than this is not used to find candidates


def _c(tag, a1, b1, a2, b2, a3, b3):
    return {"tag": tag, "turns": [{"a": a1, "b": b1}, {"a": a2, "b": b2}, {"a": a3, "b": b3}]}


# Written for the prompt (12-28, by whoever writes the tools, without the bundle).
# Checked against the bundle by `gate` on this file itself before generating.
EXAMPLES = [
    _c("傘", "駅で傘を借りた", "急な雨だった？", "夕方から降った", "ぬれなかった？", "何を借りたっけ？", "傘だったよ"),
    _c("時計", "店で時計を見た", "高かった？", "安くはなかった", "買ったの？", "何の話だっけ？", "時計の話だよ"),
    _c("みかん", "箱でみかんが来た", "どこから？", "祖母の家から", "甘いといいね", "何が届いたの？", "みかんだよ"),
]
# 12-28 04:30: the teacher copied the 3 fixed examples (18 of 210 utterances,
# 5.2 % kept). The pool: the 3 above first, then 9 more written the same way
# (by the tool writer, without the bundle; everyday things, no family or ark
# record). "pool" draws N_SHOT of them by each try's own seed.
POOL = EXAMPLES + [
    _c("鍵", "鍵をなくしたかも", "どこで？", "たぶん公園で", "一緒に探そう", "何をなくしたの？", "鍵でしょ"),
    _c("帽子", "新しい帽子を買った", "何色？", "青いのにした", "似合いそう", "何を買ったって？", "帽子だってば"),
    _c("自転車", "自転車がパンクした", "いつ？", "今朝の坂道で", "修理に出す？", "何が壊れたんだっけ？", "自転車だよ"),
    _c("本", "図書館で本を借りた", "どんな話？", "猫が旅する話", "面白そうだね", "何を借りたの？", "本を一冊ね"),
    _c("弁当", "今日は弁当を作った", "早起きしたの？", "六時に起きた", "えらいね", "何を作ったって？", "弁当だよ"),
    _c("靴", "靴のひもが切れた", "歩けるの？", "なんとかね", "帰りに買おう", "どこが切れたの？", "靴のほう"),
    _c("花", "庭に花が咲いた", "何色の？", "白くて小さい", "見に行きたい", "何が咲いたって？", "花でしょ"),
    _c("手紙", "友達に手紙を書いた", "久しぶりに？", "三年ぶりかな", "返事が来るといいね", "何を書いたの？", "手紙だよ"),
    _c("電車", "電車が止まってた", "事故かな？", "雪のせいらしい", "寒いもんね", "何が止まったの？", "電車がね"),
]
N_SHOT = 3
PREFACE = "二人の短い日常の会話。Aが最初に札の言葉を言い、最後にBがその言葉で答える。\n\n"
MODES = ("fixed", "pool")


def render(c):
    return "".join("A:%s\nB:%s\n" % (e["a"], e["b"]) for e in c["turns"]).encode("utf-8")


def pool_pick(seed):
    """The indices of the N_SHOT pool examples of one try (in prompt order)."""
    return random.Random(seed).sample(range(len(POOL)), N_SHOT)


def prompt(tag, mode="fixed", seed=0):
    """fixed: the 3 EXAMPLES (the prompt of the 12-28 03:30 measurement, byte
    for byte). pool: N_SHOT of POOL drawn by seed (the try's own seed)."""
    exs = EXAMPLES if mode == "fixed" else [POOL[i] for i in pool_pick(seed)]
    parts = [PREFACE]
    for ex in exs:
        parts.append("札:%s\n" % ex["tag"])
        parts.append(render(ex).decode("utf-8"))
        parts.append("\n")
    parts.append("札:%s\nA:" % tag)
    return "".join(parts)


def prompt_id(mode):
    """The sha256 of what a mode's prompts are made of (the meta records it)."""
    if mode == "fixed":
        return hashlib.sha256(prompt("札").encode("utf-8")).hexdigest()
    h = hashlib.sha256(PREFACE.encode("utf-8"))
    for ex in POOL:
        h.update(("札:%s\n" % ex["tag"]).encode("utf-8") + render(ex) + b"\n")
    h.update(("n_shot=%d" % N_SHOT).encode())
    return h.hexdigest()


def example_copies(convs):
    """(utterances equal to a line of a POOL example, all utterances)."""
    lines = {e[w] for ex in POOL for e in ex["turns"] for w in ("a", "b")}
    us = [e[w] for c in convs for e in c["turns"] for w in ("a", "b")]
    return sum(1 for u in us if u in lines), len(us)


def _repeat(s):
    tri = {}
    for j in range(len(s) - 2):
        tri[s[j:j + 3]] = tri.get(s[j:j + 3], 0) + 1
    return any(v >= 2 for v in tri.values())


def parse(text, tag):
    """text: what the teacher wrote, from "A:" on. Returns (conversation, None)
    or (None, reason). Only the first 6 lines count."""
    lines = text.split("\n")
    if len(lines) < 6 or (len(lines) == 6 and lines[5] == ""):
        return None, "lines"
    lines = lines[:6]
    turns = []
    for k in range(3):
        pair = {}
        for j, who in enumerate(("a", "b")):
            ln = lines[2 * k + j]
            head = who.upper() + ":"
            if not ln.startswith(head):
                return None, "speaker"
            u = ln[2:]
            if not u:
                return None, "empty"
            if len(u) > MAX_CHARS:
                return None, "long"
            if ":" in u or "\r" in u or "：" in u:
                return None, "colon"
            if _repeat(u):
                return None, "repeat"
            pair[who] = u
        turns.append(pair)
    if tag not in turns[0]["a"]:
        return None, "tag-a1"
    if tag in turns[2]["a"]:
        return None, "tag-a3"
    if tag not in turns[2]["b"]:
        return None, "tag-b3"
    for k in range(3):
        why = C.drop_reason(turns[k]["b"].encode("utf-8") + b"\n", turns[k]["a"],
                            tag if k == 2 else None,
                            earlier=[turns[q]["a"] for q in range(k)], word=tag)
        if why:
            return None, "m3-" + why
    return {"tag": tag, "turns": turns}, None


def draw_tags(nouns, n, seed):
    rng = random.Random(seed)
    return [rng.choice(nouns) for _ in range(n)]


def load_nouns(path=None):
    out = []
    with open(path or NOUNS, encoding="utf-8") as f:
        for ln in f:
            ln = ln.strip()
            if ln and not ln.startswith("#"):
                out.append(ln)
    return out


def generate(teacher, nouns, n, seed):
    """teacher(prompt, seed) -> the text after the prompt's last "A:".
    Returns (kept conversations, {reason: count})."""
    kept, why = [], {}
    for i, tag in enumerate(draw_tags(nouns, n, seed)):
        s = seed * 1000000 + i
        out = teacher(prompt(tag), s)
        c, r = parse("A:" + out, tag)
        if r:
            why[r] = why.get(r, 0) + 1
        else:
            c["seed"] = s
            kept.append(c)
    return kept, why


def _atomic_json(path, obj):
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(obj, f, ensure_ascii=False, indent=1, sort_keys=True)
    os.replace(tmp, path)


def _keep_before(path, done):
    """Keep only the records of tries before done (a stop can fall between a
    written conversation and the progress file)."""
    if not os.path.exists(path):
        return
    keep = []
    with open(path, encoding="utf-8") as f:
        for ln in f:
            if ln.strip():
                try:
                    r = json.loads(ln)
                except ValueError:
                    continue  # a torn last line
                if r.get("at", -1) < done:
                    keep.append(ln if ln.endswith("\n") else ln + "\n")
    with open(path, "w", encoding="utf-8") as f:
        f.writelines(keep)


def run_convs(sample_batch, tags, out, seed, batch, seconds=0, resume=False, mode="fixed",
              raw=None, clock=None):
    """The conversations, batch by batch, appended to out (jsonl) with a progress
    file out + ".progress.json" written after each batch. Each batch's seed is
    seed * 1000000 + its first try; a pool prompt's examples come from the try's
    own number. So a run stopped (by seconds, or killed) and run again with
    resume=True makes the same file as one run without a stop.
    sample_batch(prompts, batch_seed) -> the texts after each prompt's "A:".
    raw: every output with its reason (jsonl), for the breakdown of drops."""
    import time
    clock = clock or time.time
    if mode not in MODES:
        raise ValueError("mode %r" % mode)
    pp = out + ".progress.json"
    key = {"seed": seed, "batch": batch, "mode": mode, "n": len(tags),
           "tags_sha256": hashlib.sha256("\n".join(tags).encode("utf-8")).hexdigest(),
           "prompt_sha256": prompt_id(mode)}
    pr = None
    if resume and os.path.exists(pp):
        with open(pp, encoding="utf-8") as f:
            pr = json.load(f)
        for k, v in key.items():
            if pr.get(k) != v:
                raise ValueError("resume: %s is %r in the progress file, %r now" % (k, pr.get(k), v))
        _keep_before(out, pr["done"])
        if raw:
            _keep_before(raw, pr["done"])
    else:
        pr = dict(key, done=0, kept=0, kept_bytes=0, raw_bytes=0, why={}, seconds=0.0, runs=0)
        for p in (out, raw):
            if p:
                open(p, "w").close()
        _atomic_json(pp, pr)
    pr["runs"] += 1
    t0 = clock()
    sec0 = pr["seconds"]
    with open(out, "a", encoding="utf-8") as f, (open(raw, "a", encoding="utf-8") if raw else open(os.devnull, "w")) as fr:
        while pr["done"] < len(tags):
            if seconds and clock() - t0 > seconds:
                break
            done = pr["done"]
            part = tags[done:done + batch]
            s = seed * 1000000 + done
            outs = sample_batch([prompt(t, mode, s + i) for i, t in enumerate(part)], s)
            for i, (t, o) in enumerate(zip(part, outs)):
                pr["raw_bytes"] += len(o.encode("utf-8"))
                c, r = parse("A:" + o, t)
                if raw:
                    fr.write(json.dumps({"at": done + i, "tag": t, "why": r, "out": o}, ensure_ascii=False) + "\n")
                if r:
                    pr["why"][r] = pr["why"].get(r, 0) + 1
                    continue
                c["seed"] = s
                c["at"] = done + i
                if mode == "pool":
                    c["ex"] = pool_pick(s + i)
                f.write(json.dumps(c, ensure_ascii=False) + "\n")
                pr["kept"] += 1
                pr["kept_bytes"] += len(render(c))
            f.flush()
            fr.flush()
            pr["done"] = done + len(part)
            pr["seconds"] = round(sec0 + clock() - t0, 1)
            _atomic_json(pp, pr)
    return pr


def _grams(c):
    s = "|".join(e[w] for e in c["turns"] for w in ("a", "b"))
    return {s[j:j + Q4_GRAM] for j in range(len(s) - Q4_GRAM + 1)}


def select(convs):
    """q1 zlib ratio, q3 a 64-byte run of a kept text, q4 char 5-gram Jaccard
    >= 0.8 with a kept text; checked in that order against what was kept
    before (b3_filter.py's checks, the text stays UTF-8)."""
    kept, why = [], {}
    runs = set()
    gram_of = []
    index = {}
    for c in convs:
        b = render(c)
        if len(zlib.compress(b, 9)) / float(len(b)) < Q1_ZLIB:
            why["q1"] = why.get("q1", 0) + 1
            continue
        mine = C.run_keys(b, Q3_RUN)
        if mine & runs:
            why["q3"] = why.get("q3", 0) + 1
            continue
        g = _grams(c)
        cand = set()
        for x in g:
            lst = index.get(x)
            if lst and len(lst) <= Q4_COMMON:
                cand.update(lst)
        near = False
        for j in cand:
            o = gram_of[j]
            if g and o and len(g & o) / float(len(g | o)) >= Q4_JACCARD:
                near = True
                break
        if near:
            why["q4"] = why.get("q4", 0) + 1
            continue
        runs |= mine
        for x in g:
            index.setdefault(x, []).append(len(kept))
        gram_of.append(g)
        kept.append(c)
    return kept, why


def n1(convs, seed):
    """Negative N1 (audit-333): the utterances of each position (a1 with a1,
    ... b3 with b3) are shuffled between conversations. Lines, newlines and
    size stay the same; only which context a line follows changes."""
    out = _copy.deepcopy(convs)
    n = len(out)
    rng = random.Random(seed)
    for k in range(3):
        for who in ("a", "b"):
            vals = [c["turns"][k][who] for c in out]
            order = list(range(n))
            rng.shuffle(order)
            for i, j in enumerate(order):
                out[i]["turns"][k][who] = vals[j]
    # no conversation may come out whole (it would carry its real context)
    for i in range(n):
        if n > 1 and out[i]["turns"] == convs[i]["turns"]:
            j = (i + 1) % n
            for k in range(3):
                out[i]["turns"][k]["b"], out[j]["turns"][k]["b"] = out[j]["turns"][k]["b"], out[i]["turns"][k]["b"]
    for c in out:
        c["n1"] = seed
    return out


def _starts(text):
    st = [0]
    for i in range(1, len(text)):
        if text[i - 1:i] == b"\n" and text[i:i + 2] == b"A:":
            st.append(i)
    return st


def mix_one(text, bundle, seed):
    """Negative N2: one whole conversation of the bundle, put in at the start
    of a conversation of text. Which one is not said."""
    rng = random.Random(seed)
    c = bundle[rng.randrange(len(bundle))]
    st = _starts(text)
    at = st[rng.randrange(len(st))]
    return text[:at] + render(c) + text[at:]


def separate(convs, bundle=None):
    """B3's q5 for the bundle (12-28, the teacher alone wrote 1 such line in its
    first 35 conversations): a conversation with a 24-byte run of a bundle
    utterance is dropped. Returns (kept, number dropped); which is not said.
    It only ever removes texts near the bundle (it makes the test harder)."""
    keys = set()
    for c in C.load(bundle or C.BUNDLE):
        for e in c["turns"]:
            for w in ("a", "b"):
                keys |= C.run_keys(e[w].encode("utf-8"), C.RUN)
    kept, n = [], 0
    for c in convs:
        if C.run_keys(render(c), C.RUN) & keys:
            n += 1
        else:
            kept.append(c)
    print("[b7-learn] separate: dropped %d of %d (a 24-byte run of the bundle)" % (n, len(convs)))
    return kept, n


def gate(paths, bundle=None):
    """Prints only counts. Returns 0 = no utterance of the bundle shares a
    24-byte run with the training texts, 1 = RED."""
    texts = []
    for p in paths:
        with open(p, "rb") as f:
            texts.append(f.read())
        print("[b7-learn] gate: training text %s %d bytes sha256 %s" % (
            os.path.basename(p), len(texts[-1]), hashlib.sha256(texts[-1]).hexdigest()[:16]))
    convs = C.load(bundle or C.BUNDLE)
    red, n_small = C.overlap(convs, texts)
    # an utterance under 24 bytes can never be red (12-28: 243 of the bundle's
    # 720); one equal to a whole training line is counted (counted only)
    lines = set()
    for t in texts:
        for ln in t.split(b"\n"):
            if ln[:2] in (b"A:", b"B:"):
                lines.add(ln[2:])
    n_line = sum(1 for c in convs for e in c["turns"] for w in ("a", "b") if e[w].encode("utf-8") in lines)
    print("[b7-learn] gate %s: %d utterance(s) of the bundle with a %d-byte run, %d with an %d-byte run, "
          "%d utterance(s) equal to a whole line (counted only)" % (
              "OK" if not red else "RED", len(red), C.RUN, n_small, C.SMALL_RUN, n_line))
    return 0 if not red else 1


def _load_jsonl(p):
    with open(p, encoding="utf-8") as f:
        return [json.loads(x) for x in f if x.strip()]


def _save_jsonl(p, cs):
    with open(p, "w", encoding="utf-8") as f:
        for c in cs:
            f.write(json.dumps(c, ensure_ascii=False) + "\n")


def _gatecheck(d):
    p = os.path.join(d, "prompt.txt")
    with open(p, "wb") as f:
        f.write(prompt("札").encode("utf-8") + b"\n")
        for ex in POOL:
            f.write(render(ex))
        f.write("\n".join(load_nouns()).encode("utf-8"))
    ok = gate([p, NOUNS]) == 0
    base = b"".join(render(c) for c in EXAMPLES)
    bundle = C.load(C.BUNDLE)
    n_red = 0
    for s in (1, 2, 3):
        q = os.path.join(d, "n2-%d.txt" % s)
        with open(q, "wb") as f:
            f.write(mix_one(base, bundle, s))
        n_red += gate([q]) == 1
    print("[b7-learn] gatecheck: prompt, pool and nouns %s, N2 red %d of 3" % ("OK" if ok else "RED", n_red))
    return 0 if ok and n_red == 3 else 1


def main(argv):
    if not argv:
        print(__doc__)
        return 2
    cmd, a = argv[0], argv[1:]
    if cmd == "prompt" and len(a) == 1:
        sys.stdout.write(prompt(a[0]) + "\n")
        return 0
    if cmd == "select" and len(a) == 2:
        kept, why = select(_load_jsonl(a[0]))
        _save_jsonl(a[1], kept)
        print("[b7-learn] select: kept %d, dropped %s" % (len(kept), json.dumps(why, sort_keys=True)))
        return 0
    if cmd == "separate" and len(a) == 2:
        kept, n = separate(_load_jsonl(a[0]))
        _save_jsonl(a[1], kept)
        return 0
    if cmd == "text" and len(a) == 2:
        with open(a[1], "wb") as f:
            for c in _load_jsonl(a[0]):
                f.write(render(c))
        return 0
    if cmd == "n1" and len(a) == 3:
        _save_jsonl(a[1], n1(_load_jsonl(a[0]), int(a[2])))
        return 0
    if cmd == "n2" and len(a) == 3:
        with open(a[0], "rb") as f:
            t = f.read()
        with open(a[1], "wb") as f:
            f.write(mix_one(t, C.load(C.BUNDLE), int(a[2])))
        print("[b7-learn] n2: one bundle conversation mixed in (which is not said)")
        return 0
    if cmd == "gatecheck" and not a:
        # CI: the committed prompt and noun table pass the gate against the real
        # bundle, and N2 (one real bundle conversation mixed in) is red for 3 seeds
        import shutil
        import tempfile
        d = tempfile.mkdtemp()
        try:
            return _gatecheck(d)
        finally:
            shutil.rmtree(d)  # N2's files hold a real bundle conversation
    if cmd == "gate":
        bundle = None
        if len(a) >= 2 and a[0] == "--bundle":
            bundle, a = a[1], a[2:]
        if not a:
            print(__doc__)
            return 2
        return gate(a, bundle=bundle)
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
