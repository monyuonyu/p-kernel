#!/usr/bin/env python3
"""p0_check.py — judge P0 of ROADMAP 1-9: three machines see each other, and what one is taught, two answer.

  p0_check.py --key sun --val yellow --teacher <node id> <id>=<log> <id>=<log> <id>=<log>
  p0_check.py --alone ...      the same three machines NOT joined (the negative): nobody else may answer
  p0_check.py --selftest

A log is the console text of one node, copied whole (a phone: the copy button of the engineer page).
A phone keeps only the last 64 KB, so its log may come in parts: <id>=<first>,<second>; what both hold is read once.
<id> is the number given to the machine (PKERNEL_NODE_ID, 1..), printed by the kernel as id-1.
The lines (fixed before the first run on real machines, docs/three-machines.md):
  V0  each log is one boot of the kernel, with no crash line
  V1  a log with a shell (it holds a `nodes` table) sees both others ALIVE with rtt <= 50 ms in its last table
      BEFORE the teaching, and both ALIVE in its last table of all; at least two of the three logs hold one (a
      phone has no shell). The first draft asked for 50 ms in the last table too; the rehearsal showed that a
      node which has just learned answers late (111 ms on one busy machine), and it is at the teaching that the
      three must be one region. Changed before any run on real machines.
  V2  before the teaching, neither pupil answers the word from a fact it holds
  V3  each pupil's last answer is the taught word, share >= 75 %, learned (RETAINED), taught by the teacher
  --alone: V0, V2, and N: at least two logs hold a `nodes` table, no table shows another node ALIVE or
      SUSPECT, and no pupil holds the fact at the end. A pupil that merely guesses the word is
      printed but not red: the answer of a mind that holds nothing is a prior (1 of 64 words).
Exit 0 = ALL PASS, 1 = RED, 2 = usage."""
import re, sys

RTT_MAX = 50        # REGION_TAU_MS: past it the nodes are not one region and a teaching does not arrive
CRASH = re.compile(r"Segmentation fault|\[FAULT\]|kernel panic|Unhandled exception|SIGSEGV")


def tables(t):
    """every `nodes` table: {kernel id: (state, rtt or None)}"""
    out, cur = [], None
    for l in t.splitlines():
        if "[cluster]  ID  State" in l:
            cur = {}
            out.append(cur)
            continue
        m = re.match(r"\s+(\d+)\s+(SELF|ALIVE|SUSPECT|DEAD)\b(.*)", l)
        if cur is not None and m:
            r = re.search(r"rtt=(\d+)ms", m[3])
            cur[int(m[1])] = (m[2], int(r[1]) if r else None)
        elif cur is not None and l.strip():
            cur = None
    return out


def asks(t, key):
    """every answer to key: (offset, word, share, held, retained, taught by)"""
    out = []
    ms = list(re.finditer(r'\[mind\] ask "([^"]*)" -> "([^"]*)".*?share=([\d.]+)%', t))
    for i, m in enumerate(ms):
        if m[1] != key:
            continue
        b = t[m.end():ms[i + 1].start() if i + 1 < len(ms) else len(t)]
        by = re.search(r"taught by node (\d+)", b)
        out.append((m.start(), m[2], float(m[3]), "fact seq=" in b, "state=RETAINED" in b, int(by[1]) if by else None))
    return out


def join(parts):
    """one text from copies taken one after the other, each perhaps holding the end of the one before"""
    t = parts[0]
    for p in parts[1:]:
        k = t.rfind(p[:400]) if p else -1
        t = t[:k] + p if k >= 0 else t + "\n" + p
    return t


def judge(logs, teacher, key, val, alone):
    red, say = [], lambda ok, n, s: (print("[three-p0] %s %s: %s" % (n, "PASS" if ok else "FAIL", s)), ok or red.append(n))
    pupils = [i for i in sorted(logs) if i != teacher]
    for i in sorted(logs):
        t = logs[i]
        boots, c = len(re.findall(r"Starting T-Kernel", t)), CRASH.search(t)
        say(boots <= 1 and "[" in t and not c, "V0", "node %d: %d boot line(s)%s" % (i, boots, ", " + c[0] if c else ""))
    if not alone:
        seen = 0
        for i in sorted(logs):
            tb = tables(logs[i])
            if not tb:
                print("[three-p0] V1 note: node %d has no `nodes` table (no shell there)" % i)
                continue
            seen += 1
            # the teaching: typed, or arrived; that line lost, the first answer from the fact itself
            m = re.search(r"\[mind\] teach \"|remote teach arrived", logs[i]) or re.search(r"\[mind\]\s+fact seq=", logs[i])
            pre = tables(logs[i][:m.start()]) if m else tb
            post = tables(logs[i][m.start():]) if m else []      # none typed after it: the end was not looked at
            for when, tab, lim in ("before the teaching", pre, RTT_MAX), ("at the end", post, None):
                o = {j: (tab[-1] if tab else {}).get(j - 1, ("absent", None)) for j in logs if j != i}
                say(all(s == "ALIVE" and (lim is None or r is not None and r <= lim) for s, r in o.values()), "V1",
                    "node %d %s sees %s" % (i, when, ", ".join("%d %s rtt %s ms" % (j, s, r) for j, (s, r) in sorted(o.items()))))
        say(seen >= 2, "V1", "%d log(s) with a `nodes` table, 2 needed" % seen)
    else:
        seen = 0
        for i in sorted(logs):
            tb = tables(logs[i])
            if tb:
                seen += 1
                up = sorted({j + 1 for x in tb for j, (s, _) in x.items() if s in ("ALIVE", "SUSPECT")})
                say(not up, "N", "node %d saw %s" % (i, "%s: these were joined" % up if up else "nobody"))
        say(seen >= 2, "N", "%d log(s) with a `nodes` table, 2 needed" % seen)
    if not re.search(r'\[mind\] teach "%s"' % re.escape(key), logs[teacher]):
        say(False, "V3", "the teacher's log has no teaching of \"%s\"" % key)
    for i in pupils:
        a = asks(logs[i], key)
        first = logs[i].find("remote teach arrived")
        # the arrival line can be lost between two copies; V3 asks who taught it, so then: all but the last
        before = [x for x in a if x[0] < first] if first >= 0 else a[:-1]
        say(bool(before) and not any(x[3] for x in before), "V2",
            "node %d: %d answer(s) before the teaching arrived, %d from a held fact" % (i, len(before), sum(x[3] for x in before)))
        if not a:
            say(False, "N" if alone else "V3", "node %d was never asked" % i)
            continue
        _, w, sh, held, ret, by = a[-1]
        s = 'node %d: last answer "%s" share %.1f%%, %s, taught by %s' % (
            i, w, sh, "RETAINED" if ret else "held" if held else "no fact held", "-" if by is None else by + 1)
        if alone:
            say(len(a) >= 2 and not held and first < 0, "N", s + ("" if len(a) >= 2 else " (asked once: ask again after the teaching)"))
        else:
            say(w == val and sh >= 75 and ret and by == teacher - 1, "V3", s)
    print("[three-p0] " + ("RED: " + " ".join(sorted(set(red))) if red else "ALL PASS"))
    return 1 if red else 0


def selftest():
    def node(me, rows, body, end=None):          # rows None: no shell, no table; []: a table with nobody else
        t = "[BOOT] Starting T-Kernel (uT-Kernel 3.0 core)...\r\n"
        for k, rows in enumerate((rows, end or rows) if rows is not None else ()):
            t += body if k else ""
            t += "[cluster]  ID  State    IP              (SWIM + DRPC)\r\n            %d  SELF     10.1.0.%d\r\n" % (me - 1, me)
            t += "".join("            %d  %s  10.1.0.%d  rtt=%dms\r\n" % (j - 1, s, j, r) for j, s, r in rows) + "p-kernel> "
        return t if rows is not None else t + body
    prior = '[mind] ask "sun" -> "red"  (k=2 pred=9 share=20.0%  masked, N=40 held-out)\r\n[mind]   key not in the live queue\r\n'
    good = prior + '[mind] remote teach arrived: "sun"\r\n[mind] ask "sun" -> "yellow"  (k=2 pred=3 share=100.0%  masked, N=40 held-out)\r\n' \
        "[mind]   fact seq=1 state=RETAINED yhat=3 rounds=4/4\r\n[mind]   taught by node 0 (anonymous)\r\n"
    teach = '[mind] teach "sun" -> "yellow"\r\n'
    A = lambda j, s="ALIVE  ", r=4: (j, s, r)
    base = lambda: {1: node(1, [A(2), A(3)], teach), 2: node(2, [A(1), A(3)], good), 3: node(3, None, good)}
    lone = lambda: {1: node(1, [], teach), 2: node(2, [], prior * 2), 3: node(3, None, prior * 2)}
    def ch(d, i, a, b):
        assert a in d[i], a
        d[i] = d[i].replace(a, b)
        return d
    cases = [
        ("three joined", base(), 0, 0), ("a peer DEAD", ch(base(), 1, "ALIVE  ", "DEAD   "), 0, 1),
        ("a peer absent", {**base(), 2: node(2, [A(1)], good)}, 0, 1), ("rtt 51", ch(base(), 2, "rtt=4ms", "rtt=51ms"), 0, 1),
        ("rtt 50", ch(base(), 2, "rtt=4ms", "rtt=50ms"), 0, 0), ("one table only", {**base(), 2: node(2, None, good)}, 0, 1),
        ("another word", ch(base(), 3, '"yellow"', '"green"'), 0, 1), ("share 74.9", ch(base(), 3, "share=100.0", "share=74.9"), 0, 1),
        ("PENDING", ch(base(), 3, "RETAINED", "PENDING"), 0, 1), ("taught by the other pupil", ch(base(), 3, "taught by node 0", "taught by node 1"), 0, 1),
        ("never asked before", ch(base(), 3, prior, ""), 0, 1), ("held before", ch(base(), 3, "[mind]   key not in the live queue", "[mind]   fact seq=9 state=RETAINED"), 0, 1),
        ("a crash", ch(base(), 3, "[mind]   fact seq=1", "Segmentation fault\r\n[mind]   fact seq=1"), 0, 1),
        ("restarted", {**base(), 3: base()[3] * 2}, 0, 1), ("no teaching", ch(base(), 1, "[mind] teach", "[mind] t"), 0, 1),
        ("the arrival line lost", ch(base(), 3, "remote teach arrived", "(lost)"), 0, 0),
        ("the arrival line lost, held before", ch(ch(base(), 3, "remote teach arrived", "(lost)"), 3, "[mind]   key not in the live queue", "[mind]   fact seq=9"), 0, 1),
        ("late at the end only", {**base(), 1: node(1, [A(2), A(3)], teach, [A(2, r=111), A(3)])}, 0, 0),
        ("late before the teaching", {**base(), 1: node(1, [A(2, r=111), A(3)], teach, [A(2), A(3)])}, 0, 1),
        ("DEAD at the end only", {**base(), 1: node(1, [A(2), A(3)], teach, [A(2, "DEAD   "), A(3)])}, 0, 1),
        ("no table before the teaching", {**base(), 1: teach + base()[1].replace(teach, "")}, 0, 1),
        ("alone", lone(), 1, 0), ("alone, but joined", base(), 1, 1), ("alone, asked once", {**lone(), 3: node(3, None, prior)}, 1, 1),
        ("lone logs as joined", lone(), 0, 1),
        # audit-338: three runs that were not looked at, once called ALL PASS
        ("no table after the teaching", {**base(), 1: base()[1].split(teach)[0] + teach}, 0, 1),
        ("alone, but they saw each other and the teaching was lost",
         {1: node(1, [A(2), A(3)], teach), 2: node(2, [A(1), A(3)], prior * 2), 3: node(3, None, prior * 2)}, 1, 1),
        ("alone, nobody typed `nodes`", {1: node(1, None, teach), 2: node(2, None, prior * 2), 3: node(3, None, prior * 2)}, 1, 1),
        ("alone, one table only", {**lone(), 2: node(2, None, prior * 2)}, 1, 1),
        ("the arrival line lost in a log with tables", ch(base(), 2, "remote teach arrived", "(lost)"), 0, 0),
    ]
    bad = 0
    import contextlib, io
    whole = "".join("line %d of a long log\r\n" % i for i in range(200))
    for n, got in (("parts that overlap", join([whole[:3000], whole[1500:]])), ("the second holds the first", join([whole[:900], whole])),
                   ("three parts", join([whole[:2000], whole[1000:3000], whole[2500:]]))):
        bad += got != whole
        print("[three-p0-selftest] %s %s" % (n, "ok" if got == whole else "WRONG"))
    ok = join(["a" * 500, "b" * 500]) == "a" * 500 + "\n" + "b" * 500
    bad += not ok
    print("[three-p0-selftest] parts with a gap %s" % ("ok" if ok else "WRONG"))
    for n, d, al, want in cases:
        with contextlib.redirect_stdout(io.StringIO()) as o:
            got = judge(d, 1, "sun", "yellow", al)
        ok = got == want
        bad += not ok
        print("[three-p0-selftest] %s %s%s" % (n, "ok" if ok else "WRONG", "" if ok else "\n" + o.getvalue()))
    print("[three-p0-selftest] " + ("RED" if bad else "ALL PASS (%d)" % (len(cases) + 4)))
    return 1 if bad else 0


def main(v):
    if v == ["--selftest"]:
        return selftest()
    alone = "--alone" in v
    v = [x for x in v if x != "--alone"]
    o, logs = {"--key": None, "--val": None, "--teacher": None}, {}
    while v:
        x = v.pop(0)
        if x in o and v:
            o[x] = v.pop(0)
        elif re.match(r"\d+=.", x):
            i, p = x.split("=", 1)
            raw = [open(f, "rb").read() for f in p.split(",")]
            # PowerShell 5 writes UTF-16 with a mark; everything else here is UTF-8
            logs[int(i)] = join([r.decode("utf-16" if r[:2] in (b"\xff\xfe", b"\xfe\xff") else "utf-8", "replace") for r in raw])
        else:
            print(__doc__)
            return 2
    if None in o.values() or len(logs) != 3 or int(o["--teacher"]) not in logs:
        print(__doc__)
        return 2
    return judge(logs, int(o["--teacher"]), o["--key"], o["--val"], alone)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
