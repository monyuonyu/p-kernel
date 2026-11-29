#!/usr/bin/env python3
"""moment_page.py <galaxy port> <pass> <key> <value> — ark-moment-card.md §3 M7
(fixed 2026-11-29 before the page was written; run by run_moment.sh on A after
B's ask). Prints "<check> PASS|FAIL <why>" lines, then ALL PASS or RED.

  m7-gate   GET /ark/moments.json without the pass is 401
  m7-json   with the pass: 200, {"moments":[...]} and one entry is
            key=<key>, value=<value>, at = a unix time (> 1e9)
  m7-shape  every entry has exactly the fields key, value, at (no node, no
            handle, no count: whole rule 10)
  m7-words  neither the list nor the page GET / has a word of the A5 list
            (ark_app.py RANK_WORDS, whole words)
  m7-card   the card sentence mo_line is in the page for en and ja, and its
            slots are exactly {k} {v} {d} (no slot for a node number)
"""
import http.client, json, re, sys

PORT, TOK, KEY, VAL = int(sys.argv[1]), sys.argv[2], sys.argv[3], sys.argv[4]
# the same list as tests/host/ark_app.py A5 (kept in step by hand)
RANK_WORDS = ["likes", "like_count", "rank", "ranking", "score", "views", "followers",
              "popular", "いいね", "順位", "人気"]
reds = []


def res(name, ok, why=""):
    print("%s %s %s" % (name, "PASS" if ok else "FAIL", why))
    if not ok:
        reds.append(name)


def get(path, tok=None):
    try:
        c = http.client.HTTPConnection("127.0.0.1", PORT, timeout=10)
        c.request("GET", path, headers={"X-Galaxy-Token": tok} if tok else {})
        r = c.getresponse()
        return r.status, r.read()
    except Exception as e:  # the node is gone or slow: a red, not a crash
        return -1, str(e).encode()


def words_in(text):
    t = text.lower()
    return [w for w in RANK_WORDS if re.search(r"(?<![a-z_])%s(?![a-z_])" % re.escape(w), t)]


s0, _b0 = get("/ark/moments.json")
res("m7-gate", s0 == 401, "status without the pass %s" % s0)

s1, b1 = get("/ark/moments.json", TOK)
js = b1.decode("utf-8", "replace")
rows = None
try:
    rows = json.loads(js).get("moments")
except Exception:
    rows = None
ok_json = s1 == 200 and isinstance(rows, list) and any(
    isinstance(x, dict) and x.get("key") == KEY and x.get("value") == VAL
    and isinstance(x.get("at"), int) and x["at"] > 10 ** 9 for x in rows)
res("m7-json", ok_json, "status %s body %r" % (s1, js[:160]))

bad = [x for x in (rows or []) if not isinstance(x, dict) or set(x) != {"key", "value", "at"}]
res("m7-shape", isinstance(rows, list) and len(rows) > 0 and not bad, "entries %s, odd %r" % (
    len(rows) if isinstance(rows, list) else None, bad[:2]))

s2, page = get("/")
pg = page.decode("utf-8", "replace")
hits = words_in(js) + ["page:" + w for w in words_in(pg)]
res("m7-words", s1 == 200 and s2 == 200 and not hits, "words=%s" % hits)

lines = re.findall(r'mo_line:"([^"]*)"', pg)
slots = [sorted(set(re.findall(r"\{[^}]*\}", l))) for l in lines]
res("m7-card", len(lines) == 2 and all(s == ["{d}", "{k}", "{v}"] for s in slots)
    and not any(re.search(r"\d", l) for l in lines),
    "mo_line %d: %r" % (len(lines), [l[:60] for l in lines]))

if reds:
    print("RED: " + " ".join(reds))
    sys.exit(1)
print("ALL PASS")
