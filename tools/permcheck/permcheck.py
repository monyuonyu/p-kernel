#!/usr/bin/env python3
"""permcheck.py — ROADMAP 2-8m, the first step: the table of paths in
arch/common/perm.c (ROADMAP 2-1, `perm`) is written by hand, so it can drift
from the code it points at. Every row names a file, a line and a symbol that
must be on that line; this check reads the rows and goes red when:

  NOFILE   the file does not exist
  NOLINE   the file is shorter than the line
  MOVED    the symbol is not on that line (the code moved or changed: look
           again at the path, then fix the row; the gate it names may have
           changed too)
  UNREAD   a line of the table that looks like a row but is not one this
           check can read (a row it cannot check is not trusted)
  NOLEVEL  a level L0..L7 without a row

What it does NOT check: that the gates in a row are the ones the code obeys
there, or that the table lists every path (that is the call-graph half of
2-8m, not built yet). Line numbers make the table brittle on purpose: any edit
above a row turns it red, and a person looks again.

Usage:
  permcheck.py check [repo-root]   the gate (default: the repo this file is in)
  permcheck.py selftest            fixtures, no repo
"""
import os
import re
import sys
import tempfile

PERM_C = "arch/common/perm.c"
ROW = re.compile(r'^\s*\{\s*(\d)\s*,\s*(PW_\w+)\s*,\s*([^,]+?)\s*,\s*"([^"]+)"\s*,\s*(\d+)\s*,\s*'
                 r'"((?:[^"\\]|\\.)*)"\s*,\s*"((?:[^"\\]|\\.)*)"\s*\}\s*,\s*$')


def unescape(s):
    return s.replace('\\"', '"').replace("\\\\", "\\")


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


def check(root, out=sys.stdout):
    path = os.path.join(root, PERM_C)
    if not os.path.exists(path):
        out.write(f"[permcheck] NOFILE {PERM_C}\n[permcheck] RED 1\n")
        return 1
    tl = table_lines(open(path, encoding="utf-8").read())
    if tl is None:
        out.write("[permcheck] UNREAD no perm_paths table\n[permcheck] RED 1\n")
        return 1
    red, rows, levels = 0, 0, set()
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
        if ln < 1 or ln > len(flines):
            red += 1
            out.write(f"[permcheck] NOLINE L{lv} {f}:{ln} (the file has {len(flines)} lines)\n")
            continue
        if sym not in flines[ln - 1]:
            red += 1
            near = [i + 1 for i in range(max(0, ln - 40), min(len(flines), ln + 40)) if sym in flines[i]]
            out.write(f"[permcheck] MOVED L{lv} {f}:{ln} '{sym}' is not on that line"
                      f"{' (near: ' + ','.join(map(str, near[:5])) + ')' if near else ''}\n")
    for lv in range(8):
        if lv not in levels:
            red += 1
            out.write(f"[permcheck] NOLEVEL L{lv} has no row\n")
    out.write(f"[permcheck] {rows} row(s), levels {sorted(levels)}\n")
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
        t("P1 a table that matches is green", check(d, dn) == 0)
        mk(d, {"k/x.c": "/* a new line above */\n" + src})
        t("P2 a line added above the row is red (MOVED)", check(d, dn) == 1)
        mk(d, {"k/x.c": src.replace("gate_here", "gate_there")})
        t("P3 the symbol renamed is red", check(d, dn) == 1)
        mk(d, {"k/x.c": src})
        mk(d, {PERM_C: perm(good[:-1] + ['    { 7, PW_NET, PG_NEVER, "k/gone.c", 1, "x", "y" },'])})
        t("P4 a missing file is red (NOFILE)", check(d, dn) == 1)
        mk(d, {PERM_C: perm(good[:-1] + ['    { 7, PW_NET, PG_NEVER, "k/x.c", 99, "x", "y" },'])})
        t("P5 a line past the end is red (NOLINE)", check(d, dn) == 1)
        mk(d, {PERM_C: perm(good[:-1] + ['    { 7, PW_NET, PG_NEVER, "k/x.c:2 gate_here" },'])})
        t("P6 a row in the old form is red (UNREAD)", check(d, dn) == 1)
        mk(d, {PERM_C: perm(good[:-1])})
        t("P7 a level without a row is red (NOLEVEL)", check(d, dn) == 1)
        mk(d, {PERM_C: perm(good[:-1] + ['    { 7, PW_CON, PG_TCC, "k/x.c", 3, "\\"save\\"", "a quoted symbol" },'])})
        t("P8 an escaped quote in the symbol is read", check(d, dn) == 0)
        mk(d, {PERM_C: "int nothing;\n"})
        t("P9 no table is red", check(d, dn) == 1)
    print("[permcheck-self] ALL PASS" if fails == 0 else f"[permcheck-self] RED {fails}")
    return 0 if fails == 0 else 1


def main(argv):
    if len(argv) >= 2 and argv[1] == "selftest":
        return selftest()
    if len(argv) in (2, 3) and argv[1] == "check":
        root = argv[2] if len(argv) == 3 else os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "../.."))
        return check(root)
    sys.stderr.write(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
