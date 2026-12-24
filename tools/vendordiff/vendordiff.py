#!/usr/bin/env python3
"""vendordiff.py — ROADMAP 0-3: every difference between the vendored
μT-Kernel 3.0 (kernel/mtkernel3/) and its upstream base must be explained.

Both trees are compared after removing C comments and blank lines and
stripping each line (the Japanese comment rewrite of VENDOR.md is not a
difference). A file's normalized difference is cut into hunks; a hunk's key is
sha256(path, the upstream lines it removes, the lines it adds)[:12]; the 2nd and
later hunk of a file with the same content also hash their number.

tests/vendor/explained-diffs.txt lists the hunks that are allowed, one per line:
    <path> <key> <reason ...>          a hunk of a file both trees have
    <path> OWN <reason ...>            a file upstream does not have (a port)
    <path> GONE <reason ...>           an upstream file the vendored tree lacks
    <dir>/ GONE <reason ...>           every upstream file under dir/ it lacks
Red (exit 1):
    UNEXPLAINED  a hunk, an own file or a missing upstream file the list does
                 not have (audit-270: a deleted kernel/tkernel/mailbox.c was
                 green while the tool only walked the vendored files)
    STALE        a listed hunk, own file, missing file or GONE dir that is
                 gone: a patch was lost (VENDOR-PATCH-LOSS, 2026-07-02: the
                 L1-L7 hardening vanished in a vendor swap and the build
                 stayed green for 41 days), or a dropped file came back

Usage:
  vendordiff.py list  <vendored-dir> <upstream-dir>        print every hunk
  vendordiff.py check <vendored-dir> <upstream-dir> <list> the gate
  vendordiff.py selftest                                   fixtures, no trees
"""
import difflib
import hashlib
import os
import sys
import tempfile

EXTS = (".c", ".h", ".S", ".s")


def strip_c_comments(text):
    """remove /* */ and // comments, leaving string and char literals alone"""
    out, i, n, in_str = [], 0, len(text), None
    while i < n:
        c = text[i]
        if in_str:
            out.append(c)
            if c == "\\" and i + 1 < n:
                out.append(text[i + 1])
                i += 2
                continue
            if c == in_str or c == "\n":       # an unclosed ' in a #error line ends here
                in_str = None
            i += 1
            continue
        if c in ('"', "'"):
            in_str = c
            out.append(c)
            i += 1
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "*":
            j = text.find("*/", i + 2)
            if j == -1:
                break
            out.append("\n" * text.count("\n", i, j + 2) or " ")
            i = j + 2
            continue
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            j = text.find("\n", i + 2)
            if j == -1:
                break
            i = j
            continue
        out.append(c)
        i += 1
    return "".join(out)


def normalize(text):
    return [l.strip() for l in strip_c_comments(text).splitlines() if l.strip()]


def read(path):
    with open(path, "rb") as f:
        return f.read().decode("utf-8", "replace")


def files(root):
    got = set()
    for d, _, names in os.walk(root):
        for nm in names:
            if nm.endswith(EXTS):
                got.add(os.path.relpath(os.path.join(d, nm), root).replace(os.sep, "/"))
    return got


def hunks(path, up_lines, my_lines):
    sm = difflib.SequenceMatcher(None, up_lines, my_lines, autojunk=False)
    out, times = [], {}
    for tag, i1, i2, j1, j2 in sm.get_opcodes():
        if tag == "equal":
            continue
        rem, add = up_lines[i1:i2], my_lines[j1:j2]
        h = hashlib.sha256()
        h.update(path.encode())
        for l in rem:
            h.update(b"\x00-" + l.encode())
        for l in add:
            h.update(b"\x00+" + l.encode())
        # the same change made twice in one file: the 2nd and later get a key of their own
        # (the first keeps its key), or the loss of one of them is hidden by the other
        key = h.hexdigest()
        times[key] = times.get(key, 0) + 1
        if times[key] > 1:
            h.update(b"\x00#%d" % times[key])
        out.append((h.hexdigest()[:12], rem, add, j1 + 1))
    return out


def diff_trees(mine, upstream):
    """[(path, key, removed, added, at)]; key OWN for a file upstream lacks,
    GONE for an upstream file the vendored tree lacks"""
    res = []
    up, me = files(upstream), files(mine)
    for p in sorted(up - me):
        res.append((p, "GONE", [], [], 0))
    for p in sorted(me):
        if p not in up:
            res.append((p, "OWN", [], [], 0))
            continue
        a, b = normalize(read(os.path.join(upstream, p))), normalize(read(os.path.join(mine, p)))
        if a != b:
            for key, rem, add, at in hunks(p, a, b):
                res.append((p, key, rem, add, at))
    return res


def load_list(path):
    allowed = {}
    with open(path, encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.split(None, 2)
            if len(parts) < 3:
                raise SystemExit(f"{path}:{n}: want '<path> <key|OWN> <reason>'")
            allowed[(parts[0], parts[1])] = parts[2]
    return allowed


def check(mine, upstream, listfile, out=sys.stdout):
    got = diff_trees(mine, upstream)
    allowed = load_list(listfile)
    seen, red = set(), 0
    gone_dirs = [d for (d, k) in allowed if k == "GONE" and d.endswith("/")]
    for p, key, rem, add, at in got:
        if key == "GONE" and (p, key) not in allowed:
            d = next((d for d in gone_dirs if p.startswith(d)), None)
            if d is not None:
                seen.add((d, key))
                continue
        seen.add((p, key))
        if (p, key) not in allowed:
            red += 1
            if key == "GONE":
                out.write(f"[vendordiff] UNEXPLAINED {p} GONE (upstream has it, the vendored tree does not)\n")
                continue
            if key == "OWN":
                out.write(f"[vendordiff] UNEXPLAINED {p} OWN (the vendored tree has it, upstream does not)\n")
                continue
            out.write(f"[vendordiff] UNEXPLAINED {p} {key} (line {at} of the normalized file: -{len(rem)} +{len(add)})\n")
            for l in rem[:3]:
                out.write(f"    - {l}\n")
            for l in add[:3]:
                out.write(f"    + {l}\n")
    for (p, key), why in sorted(allowed.items()):
        if (p, key) not in seen:
            red += 1
            out.write(f"[vendordiff] STALE {p} {key} (listed: {why}) - the change is gone or was edited\n")
    nown = sum(1 for g in got if g[1] == "OWN")
    ngone = sum(1 for g in got if g[1] == "GONE")
    nh = len(got) - nown - ngone
    out.write(f"[vendordiff] {nh} hunk(s) in {len({g[0] for g in got if g[1] not in ('OWN', 'GONE')})} file(s), "
              f"{nown} own file(s), {ngone} upstream file(s) not vendored, {len(allowed)} listed\n")
    out.write("[vendordiff] PASS\n" if red == 0 else f"[vendordiff] RED {red}\n")
    return 0 if red == 0 else 1


def selftest():
    fails = 0

    def t(name, cond):
        nonlocal fails
        print(f"[vendordiff-self] {name} {'PASS' if cond else 'FAIL'}")
        fails += 0 if cond else 1

    def mk(root, tree):
        for p, txt in tree.items():
            os.makedirs(os.path.dirname(os.path.join(root, p)), exist_ok=True)
            with open(os.path.join(root, p), "w") as f:
                f.write(txt)

    up = {"k/a.c": "/* upstream */\nint a(void)\n{\n\treturn 1;\n}\n",
          "k/b.h": "#define B 1 // one\n"}
    with tempfile.TemporaryDirectory() as d:
        U, M, L = os.path.join(d, "u"), os.path.join(d, "m"), os.path.join(d, "list.txt")
        mk(U, up)
        # S1 only the comments changed: no hunk
        mk(M, {"k/a.c": "/* 日本語のコメント */\nint a(void)\n{\n    return 1;   /* 1 を返す */\n}\n",
               "k/b.h": "#define B 1 /* いち */\n"})
        t("S1 comments and indentation are not a difference", diff_trees(M, U) == [])
        # S2 a patch, not listed: red
        mk(M, {"k/a.c": "int a(void)\n{\n\tif (x) return 0;\n\treturn 1;\n}\n"})
        g = diff_trees(M, U)
        t("S2 one hunk for one added line", len(g) == 1 and g[0][3] == ["if (x) return 0;"])
        open(L, "w").write("# empty\n")
        t("S3 an unlisted hunk is red", check(M, U, L, open(os.devnull, "w")) == 1)
        # S4 listed: green
        open(L, "w").write(f"k/a.c {g[0][1]} the guard (test)\n")
        t("S4 a listed hunk is green", check(M, U, L, open(os.devnull, "w")) == 0)
        # S5 the patch is lost (a vendor swap): the listed hunk goes stale, red
        mk(M, {"k/a.c": up["k/a.c"]})
        t("S5 a lost patch is red (STALE)", check(M, U, L, open(os.devnull, "w")) == 1)
        # S6 the patch is edited: the old key is stale and the new one unexplained
        mk(M, {"k/a.c": "int a(void)\n{\n\tif (y) return 0;\n\treturn 1;\n}\n"})
        t("S6 an edited patch is red", check(M, U, L, open(os.devnull, "w")) == 1)
        # S7 a file of our own: OWN, must be listed, and stale when it goes
        mk(M, {"k/a.c": "int a(void)\n{\n\tif (x) return 0;\n\treturn 1;\n}\n", "k/port/p.c": "int p;\n"})
        t("S7 an unlisted own file is red", check(M, U, L, open(os.devnull, "w")) == 1)
        open(L, "a").write("k/port/p.c OWN our port (test)\n")
        t("S8 a listed own file is green", check(M, U, L, open(os.devnull, "w")) == 0)
        os.remove(os.path.join(M, "k/port/p.c"))
        t("S9 a listed own file that is gone is red", check(M, U, L, open(os.devnull, "w")) == 1)
        # S10 a // inside a string is not a comment
        t("S10 // in a string stays", normalize('char *u = "http://x"; // c\n') == ['char *u = "http://x";'])
        # S11 the same lines moved to another file are another key
        t("S11 the key includes the path",
          hunks("a", ["x"], ["y"])[0][0] != hunks("b", ["x"], ["y"])[0][0])
        # S12 an upstream file the vendored tree lacks is red (audit-270:
        # deleting kernel/tkernel/mailbox.c stayed green)
        mk(U, {"k/c.c": "int c;\n", "dev/x.c": "int x;\n", "dev/y/z.h": "int z;\n"})
        open(L, "w").write(f"k/a.c {g[0][1]} the guard (test)\nk/port/p.c OWN our port (test)\n")
        mk(M, {"k/port/p.c": "int p;\n", "k/c.c": "int c;\n", "dev/x.c": "int x;\n", "dev/y/z.h": "int z;\n"})
        t("S12a the full tree is green", check(M, U, L, open(os.devnull, "w")) == 0)
        os.remove(os.path.join(M, "k/c.c"))
        t("S12 a missing upstream file is red (GONE)", check(M, U, L, open(os.devnull, "w")) == 1)
        open(L, "a").write("k/c.c GONE not used (test)\n")
        t("S13 a listed missing file is green", check(M, U, L, open(os.devnull, "w")) == 0)
        mk(M, {"k/c.c": "int c;\n"})
        t("S14 a listed missing file that came back is red (STALE)", check(M, U, L, open(os.devnull, "w")) == 1)
        os.remove(os.path.join(M, "k/c.c"))
        os.remove(os.path.join(M, "dev/x.c"))
        os.remove(os.path.join(M, "dev/y/z.h"))
        t("S15 two missing files under dev/, unlisted, are red", check(M, U, L, open(os.devnull, "w")) == 1)
        open(L, "a").write("dev/ GONE the devices are not vendored (test)\n")
        t("S16 a GONE dir/ covers every file under it", check(M, U, L, open(os.devnull, "w")) == 0)
        t("S17 a GONE dir/ does not cover a file outside it",
          (os.remove(os.path.join(U, "k/c.c")) or True) and
          (mk(U, {"k/d.c": "int d;\n"}) or True) and check(M, U, L, open(os.devnull, "w")) == 1)
        mk(M, {"k/d.c": "int d;\n", "dev/x.c": "int x;\n", "dev/y/z.h": "int z;\n"})
        open(L, "w").write(f"k/a.c {g[0][1]} the guard (test)\nk/port/p.c OWN our port (test)\n"
                           "dev/ GONE the devices are not vendored (test)\n")
        t("S18 a GONE dir/ that covers nothing is red (STALE)", check(M, U, L, open(os.devnull, "w")) == 1)
    with tempfile.TemporaryDirectory() as d:
        U, M, L = os.path.join(d, "u"), os.path.join(d, "m"), os.path.join(d, "list.txt")
        two = "int a(void)\n{\n%s\treturn 1;\n}\nint b(void)\n{\n%s\treturn 2;\n}\n"
        guard = "\tif (x) return 0;\n"
        mk(U, {"k/t.c": two % ("", "")})
        mk(M, {"k/t.c": two % (guard, guard)})
        g = diff_trees(M, U)
        t("S19 the same guard in two functions: two hunks, two keys", len(g) == 2 and g[0][1] != g[1][1])
        open(L, "w").write("".join(f"k/t.c {h[1]} the guard (test)\n" for h in g))
        t("S20 both listed: green", check(M, U, L, open(os.devnull, "w")) == 0)
        mk(M, {"k/t.c": two % (guard, "")})
        t("S21 one of the two is lost: red (STALE)", check(M, U, L, open(os.devnull, "w")) == 1)
    print("[vendordiff-self] ALL PASS" if fails == 0 else f"[vendordiff-self] RED {fails}")
    return 0 if fails == 0 else 1


def main(argv):
    if len(argv) >= 2 and argv[1] == "selftest":
        return selftest()
    if len(argv) == 4 and argv[1] == "list":
        for p, key, rem, add, at in diff_trees(argv[2], argv[3]):
            print(f"{p} {key} -{len(rem)} +{len(add)}" + ("" if key == "OWN" else f" at {at}"))
            for l in rem[:4]:
                print(f"    - {l}")
            for l in add[:4]:
                print(f"    + {l}")
        return 0
    if len(argv) == 5 and argv[1] == "check":
        return check(argv[2], argv[3], argv[4])
    sys.stderr.write(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
