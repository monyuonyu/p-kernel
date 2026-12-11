#!/usr/bin/env python3
"""permcheck.py — ROADMAP 2-8m, the first step: the table of paths in
arch/common/perm.c (ROADMAP 2-1, `perm`) is written by hand, so it can drift
from the code it points at. Every row names a file, a line and a symbol that
must be on that line; this check reads the rows and goes red when:

  NOFILE   the file does not exist
  NOSYM    the symbol is nowhere in the file (renamed or removed: look again
           at the path and its gates, then fix the row)
  UNREAD   a line of the table that looks like a row but is not one this
           check can read (a row it cannot check is not trusted)
  NOLEVEL  a level L0..L7 without a row

A row whose symbol is in the file but not on its line is DRIFT: a warning,
not red (usermain.c and r3_incontext.c are edited by almost every change; a
gate that reddened on every edit above a row would block unrelated work).
`fix` rewrites a drifted line when the symbol occurs once in the file
(with more, it once picked a comment: it leaves those to a person).

A symbol that occurs elsewhere in the same file (swarm_stop_is_stopped in
r3_incontext.c) used to be not red when the one at the row was removed: only
DRIFT said so (audit-275: 23 of 29 rows could go that way). So `fix` also
writes how many times each row's symbol occurs in its file to
tools/permcheck/symcounts.txt, and check is red when a count went DOWN:

  LESS     the symbol occurs fewer times than when the counts were written
           (a use went away: is the gate at the row still there? If the
           removal is right, `fix` writes the new count; the count going
           down shows in the diff of symcounts.txt)

A count that went up (MORE) or a row with no count yet (NOCOUNT) is a
warning. Lines moving keep the count, so edits above a row stay green.
But deleting symcounts.txt made every row NOCOUNT and LESS silent
(audit-276), so:

  NOCOUNTS the counts file is missing, or half the rows or more have no
           count (one new row without a count is still a warning)
What it does NOT check: that the gates in a row are the ones the code obeys
there, or that the table lists every path (that is the call-graph half of
2-8m, not built yet).

Usage:
  permcheck.py check [repo-root]   the gate (default: the repo this file is in)
  permcheck.py fix   [repo-root]   rewrite drifted line numbers in perm.c
  permcheck.py selftest            fixtures, no repo
"""
import os
import re
import sys
import tempfile

PERM_C = "arch/common/perm.c"
COUNTS = "tools/permcheck/symcounts.txt"
ROW = re.compile(r'^\s*\{\s*(\d)\s*,\s*(PW_\w+)\s*,\s*([^,]+?)\s*,\s*"([^"]+)"\s*,\s*(\d+)\s*,\s*'
                 r'"((?:[^"\\]|\\.)*)"\s*,\s*"((?:[^"\\]|\\.)*)"\s*\}\s*,\s*$')


def unescape(s):
    return s.replace('\\"', '"').replace("\\\\", "\\")


def has_sym(line, sym):
    """an identifier-like symbol must stand alone (gate_here_v2 is not
    gate_here); any other symbol ("save" with its quotes, /proc/meminfo) is
    matched as text"""
    if re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", sym):
        return re.search(r"(?<![A-Za-z0-9_])" + re.escape(sym) + r"(?![A-Za-z0-9_])", line) is not None
    return sym in line


def table_lines(text):
    """the lines between 'perm_paths[] = {' and the closing '};'"""
    lines = text.split("\n")
    start = next((i for i, l in enumerate(lines) if "perm_paths[] = {" in l), None)
    if start is None:
        return None
    out = []
    for i in range(start + 1, len(lines)):
        if lines[i].strip() == "};":
            return out
        out.append((i + 1, lines[i]))
    return None


def read_counts(root):
    """{(file, symbol): count} from COUNTS (tab-separated; missing = {})"""
    p = os.path.join(root, COUNTS)
    got = {}
    if os.path.exists(p):
        for l in open(p, encoding="utf-8"):
            f = l.rstrip("\n").split("\t")
            if len(f) == 3 and f[2].isdigit():
                got[(f[0], f[1])] = int(f[2])
    return got


def check(root, out=sys.stdout, fix=False):
    path = os.path.join(root, PERM_C)
    if not os.path.exists(path):
        out.write(f"[permcheck] NOFILE {PERM_C}\n[permcheck] RED 1\n")
        return 1
    tl = table_lines(open(path, encoding="utf-8").read())
    if tl is None:
        out.write("[permcheck] UNREAD no perm_paths table\n[permcheck] RED 1\n")
        return 1
    red, rows, levels, drift, fixes, nocount = 0, 0, set(), 0, {}, 0
    counts, seen = read_counts(root), {}
    have_counts = os.path.exists(os.path.join(root, COUNTS))
    for at, l in tl:
        s = l.strip()
        if not s or s.startswith("/*") or s.startswith("//"):
            continue
        m = ROW.match(l)
        if not m:
            red += 1
            out.write(f"[permcheck] UNREAD {PERM_C}:{at}: {s[:80]}\n")
            continue
        rows += 1
        lv, f, ln, sym = int(m.group(1)), m.group(4), int(m.group(5)), unescape(m.group(6))
        levels.add(lv)
        fp = os.path.join(root, f)
        if not os.path.exists(fp):
            red += 1
            out.write(f"[permcheck] NOFILE L{lv} {f} (row at {PERM_C}:{at})\n")
            continue
        flines = open(fp, encoding="utf-8", errors="replace").read().split("\n")
        hits = [i + 1 for i, x in enumerate(flines) if has_sym(x, sym)]
        if not hits:
            red += 1
            out.write(f"[permcheck] NOSYM L{lv} {f}: '{sym}' is not in the file (row at {PERM_C}:{at})\n")
            continue
        seen[(f, sym)] = len(hits)
        was = counts.get((f, sym))
        if was is None:
            nocount += 1
            out.write(f"[permcheck] NOCOUNT L{lv} {f} '{sym}' occurs {len(hits)} time(s), no count yet (a warning; `fix` writes it)\n")
        elif len(hits) < was and not fix:
            red += 1
            out.write(f"[permcheck] LESS L{lv} {f}:{ln} '{sym}' occurs {len(hits)} time(s), was {was}: "
                      f"a use went away (is the gate at the row still there? if the removal is right, `fix`)\n")
        elif len(hits) > was:
            out.write(f"[permcheck] MORE L{lv} {f} '{sym}' occurs {len(hits)} time(s), was {was} (a warning; `fix` writes it)\n")
        if ln not in hits:
            drift += 1
            if len(hits) == 1:
                fixes[at] = (ln, hits[0])
                out.write(f"[permcheck] DRIFT L{lv} {f}:{ln} '{sym}' is on line {hits[0]} now (a warning; `fix` rewrites it)\n")
            else:
                out.write(f"[permcheck] DRIFT L{lv} {f}:{ln} '{sym}' is on lines {','.join(map(str, hits[:6]))} "
                          f"(a warning; more than one, so `fix` leaves it: pick the line by hand or a longer symbol)\n")
    for lv in range(8):
        if lv not in levels:
            red += 1
            out.write(f"[permcheck] NOLEVEL L{lv} has no row\n")
    # PERMCHECK-COUNTS (audit-276): without the counts every row is NOCOUNT,
    # so deleting the file must not turn LESS into a warning. One new row
    # without a count stays a warning; no file, or half the rows, is red.
    if not fix and not have_counts:
        red += 1
        out.write(f"[permcheck] NOCOUNTS {COUNTS} is missing (LESS cannot be checked; `fix` writes it)\n")
    elif not fix and rows and nocount * 2 >= rows:
        red += 1
        out.write(f"[permcheck] NOCOUNTS {nocount} of {rows} rows have no count (half or more; `fix` writes them)\n")
    if fix:
        cp = os.path.join(root, COUNTS)
        os.makedirs(os.path.dirname(cp), exist_ok=True)
        with open(cp, "w", encoding="utf-8") as fo:
            fo.write("".join(f"{k[0]}\t{k[1]}\t{n}\n" for k, n in sorted(seen.items())))
        out.write(f"[permcheck] wrote {len(seen)} count(s) to {COUNTS}\n")
    if fix and fixes:
        lines = open(path, encoding="utf-8").read().split("\n")
        for at, (old, new) in fixes.items():
            lines[at - 1] = re.sub(r'(",\s*)' + str(old) + r'(\s*,\s*")', r'\g<1>' + str(new) + r'\g<2>', lines[at - 1], count=1)
        open(path, "w", encoding="utf-8").write("\n".join(lines))
        out.write(f"[permcheck] fixed {len(fixes)} line number(s) in {PERM_C}\n")
    out.write(f"[permcheck] {rows} row(s), levels {sorted(levels)}, {drift} drifted\n")
    out.write("[permcheck] PASS\n" if red == 0 else f"[permcheck] RED {red}\n")
    return 0 if red == 0 else 1


def selftest():
    fails = 0

    def t(name, cond):
        nonlocal fails
        print(f"[permcheck-self] {name} {'PASS' if cond else 'FAIL'}")
        fails += 0 if cond else 1

    def mk(root, files):
        for p, txt in files.items():
            os.makedirs(os.path.dirname(os.path.join(root, p)), exist_ok=True)
            with open(os.path.join(root, p), "w") as f:
                f.write(txt)

    def perm(rows):
        return "static const PERM_PATH perm_paths[] = {\n    /* L0 */\n" + "\n".join(rows) + "\n};\n"

    src = "int a;\nvoid gate_here(void)\nchar *s = \"save\";\n"
    good = [f'    {{ {lv}, PW_SELF, PG_STOP | PG_NET, "k/x.c", 2, "gate_here", "what {lv}" }},' for lv in range(8)]
    dn = open(os.devnull, "w")
    with tempfile.TemporaryDirectory() as d:
        mk(d, {"k/x.c": src, PERM_C: perm(good)})
        check(d, dn, fix=True)               # the counts (PERMCHECK-COUNTS: none is red)
        t("P1 a table that matches is green", check(d, dn) == 0)
        mk(d, {"k/x.c": "/* a new line above */\n" + src})
        t("P2 a line added above the row is a warning, not red (DRIFT)", check(d, dn) == 0)
        check(d, dn, fix=True)
        t("P2b fix rewrites the line, then no drift", "k/x.c\", 3," in open(os.path.join(d, PERM_C)).read())
        mk(d, {"k/x.c": "/* gate_here is named in a comment */\n/* a new line */\n" + src, PERM_C: perm(good)})
        check(d, dn, fix=True)
        t("P2c fix leaves a symbol that occurs twice (it picked a comment once)",
          "k/x.c\", 2," in open(os.path.join(d, PERM_C)).read())
        mk(d, {"k/x.c": src, PERM_C: perm(good)})
        check(d, dn, fix=True)               # P3.. run with the counts of the clean table
        mk(d, {"k/x.c": src.replace("gate_here", "gate_there")})
        t("P3 the symbol renamed is red (NOSYM)", check(d, dn) == 1)
        mk(d, {"k/x.c": src.replace("gate_here", "gate_here_v2")})
        t("P3b a longer name that contains the symbol is red too", check(d, dn) == 1)
        mk(d, {"k/x.c": src})
        mk(d, {PERM_C: perm(good[:-1] + ['    { 7, PW_NET, PG_NEVER, "k/gone.c", 1, "x", "y" },'])})
        t("P4 a missing file is red (NOFILE)", check(d, dn) == 1)
        mk(d, {PERM_C: perm(good[:-1] + ['    { 7, PW_NET, PG_NEVER, "k/x.c", 99, "gate_here", "y" },'])})
        t("P5 a line past the end with the symbol elsewhere is a warning", check(d, dn) == 0)
        mk(d, {PERM_C: perm(good[:-1] + ['    { 7, PW_NET, PG_NEVER, "k/x.c:2 gate_here" },'])})
        t("P6 a row in the old form is red (UNREAD)", check(d, dn) == 1)
        mk(d, {PERM_C: perm(good[:-1])})
        t("P7 a level without a row is red (NOLEVEL)", check(d, dn) == 1)
        mk(d, {PERM_C: perm(good[:-1] + ['    { 7, PW_CON, PG_TCC, "k/x.c", 3, "\\"save\\"", "a quoted symbol" },'])})
        t("P8 an escaped quote in the symbol is read", check(d, dn) == 0)
        mk(d, {PERM_C: "int nothing;\n"})
        t("P9 no table is red", check(d, dn) == 1)
    # PERMCHECK-NEAR (audit-275): the gate at the row removed while the same
    # name stays elsewhere in the file (its definition) was DRIFT and green
    two = "int gate_here(void) { return 0; }\nvoid f(void)\n{ if (gate_here()) return; }\n"
    rows3 = [f'    {{ {lv}, PW_SELF, PG_STOP, "k/x.c", 3, "gate_here", "what {lv}" }},' for lv in range(8)]
    with tempfile.TemporaryDirectory() as d:
        mk(d, {"k/x.c": two, PERM_C: perm(rows3)})
        t("P10 no counts file is red (NOCOUNTS; a warning before PERMCHECK-COUNTS)", check(d, dn) == 1)
        check(d, dn, fix=True)
        t("P10b fix writes the count", "k/x.c\tgate_here\t2" in open(os.path.join(d, COUNTS)).read())
        mk(d, {"k/x.c": two.replace("{ if (gate_here()) return; }", "{ return; }")})
        t("P11 the gate removed, the definition left: red (LESS)", check(d, dn) == 1)
        mk(d, {"k/x.c": "/* one */\n/* two */\n" + two})
        t("P12 lines added above: the count holds, green", check(d, dn) == 0)
        mk(d, {"k/x.c": two + "void g(void) { (void)gate_here(); }\n"})
        t("P13 one more use is a warning, not red (MORE)", check(d, dn) == 0)
        mk(d, {"k/x.c": two.replace("{ if (gate_here()) return; }", "{ return; }")})
        check(d, dn, fix=True)
        t("P14 fix after a removal writes the lower count, then green", check(d, dn) == 0)
    # PERMCHECK-COUNTS (audit-276): with symcounts.txt deleted every row was
    # NOCOUNT, a warning, so the gate could go with the file and stay green
    with tempfile.TemporaryDirectory() as d:
        mk(d, {"k/x.c": two, PERM_C: perm(rows3)})
        check(d, dn, fix=True)
        os.remove(os.path.join(d, COUNTS))
        mk(d, {"k/x.c": two.replace("{ if (gate_here()) return; }", "{ return; }")})
        t("P15 the counts file deleted and the gate removed: red", check(d, dn) == 1)
        mk(d, {"k/x.c": two})
        t("P15b the counts file deleted, nothing else: red (NOCOUNTS)", check(d, dn) == 1)
        check(d, dn, fix=True)
        mk(d, {"k/y.c": two, PERM_C: perm(rows3 + ['    { 7, PW_NET, PG_STOP, "k/y.c", 3, "gate_here", "a new row" },'])})
        t("P16 one new row without a count (the file there): a warning", check(d, dn) == 0)
        mk(d, {PERM_C: perm(rows3[:4] + [r.replace('"k/x.c"', '"k/y.c"') for r in rows3[4:]])})
        t("P17 half the rows or more without a count: red", check(d, dn) == 1)
    print("[permcheck-self] ALL PASS" if fails == 0 else f"[permcheck-self] RED {fails}")
    return 0 if fails == 0 else 1


def main(argv):
    if len(argv) >= 2 and argv[1] == "selftest":
        return selftest()
    if len(argv) in (2, 3) and argv[1] in ("check", "fix"):
        root = argv[2] if len(argv) == 3 else os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "../.."))
        return check(root, fix=(argv[1] == "fix"))
    sys.stderr.write(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
