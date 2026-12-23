#!/usr/bin/env python3
"""The code-review ledger: which file was read, when, and what has changed since.

docs/architecture/review-coverage.tsv holds one line per file:
    path  lines  blob  date  depth  note
blob = the git blob id of the content that was read (first 12 digits), so a later
change to the file shows by itself. depth: read = every line, tool = only a tool.

    review_coverage.py            summary per area: read / changed since / never read
    review_coverage.py --list     the files that are not up to date, one per line
    review_coverage.py --mark DATE NOTE FILE...   record files as read now
"""
import collections, os, subprocess, sys

ROOT = subprocess.check_output(["git", "rev-parse", "--show-toplevel"], text=True).strip()
TSV = os.path.join(ROOT, "docs/architecture/review-coverage.tsv")
# not code: prose, pictures, logs and fixtures are outside this ledger
SKIP = (".md", ".png", ".pdf", ".jar", ".log", ".sha256", ".tsv", ".txt")
KEEP = ("CMakeLists.txt",)


def git(*a):
    return subprocess.check_output(["git", "-C", ROOT, *a], text=True)


def is_code(p):
    return os.path.basename(p) in KEEP or not p.endswith(SKIP) and \
        os.path.basename(p) not in ("LICENSE", "README", ".gitkeep")


def tracked():
    out = {}
    for l in git("ls-files", "-s").splitlines():
        meta, p = l.split("\t")
        mode, blob, _ = meta.split()
        if mode != "120000" and is_code(p):
            out[p] = blob[:12]
    return out


def ledger():
    rows = {}
    if os.path.exists(TSV):
        for l in open(TSV, encoding="utf-8"):
            if l.strip() and l[0] != "#":
                f = l.rstrip("\n").split("\t")
                rows[f[0]] = f
    return rows


def lines(p):
    return open(os.path.join(ROOT, p), "rb").read().count(b"\n")


def area(p):
    d = p.split("/")[:-1]
    return "/".join(d[:3] if d[:2] in (["arch", "linux"], ["kernel", "mtkernel3"]) else d[:2]) or "(root)"


def main(a):
    rows, now = ledger(), tracked()
    if a[:1] == ["--mark"]:
        for p in a[3:]:
            p = os.path.relpath(os.path.abspath(p), ROOT)
            if p not in now:
                sys.exit(f"{p}: not a tracked code file")
            blob = git("hash-object", p).strip()[:12]
            rows[p] = [p, str(lines(p)), blob, a[1], "read", a[2]]
        with open(TSV, "w", encoding="utf-8") as f:
            f.write("# path\tlines\tblob\tdate\tdepth\tnote  (written by tools/review_coverage.py)\n")
            for p in sorted(rows):
                if p in now:
                    f.write("\t".join(rows[p]) + "\n")
        return
    tab = collections.defaultdict(lambda: [0, 0, 0])
    for p, blob in now.items():
        r = rows.get(p)
        k = 2 if not r or r[4] != "read" else 0 if r[2] == blob else 1
        tab[area(p)][k] += lines(p)
        if k and a == ["--list"]:
            print("changed" if k == 1 else "never", p)
    if a == ["--list"]:
        return
    tot = [sum(v[i] for v in tab.values()) for i in range(3)]
    print("| area | lines | read | changed since | never read |\n|---|---:|---:|---:|---:|")
    for k, v in sorted(tab.items(), key=lambda x: -sum(x[1])) + [("**total**", tot)]:
        print(f"| {k} | {sum(v)} | {v[0]} | {v[1]} | {v[2]} |")


main(sys.argv[1:])
