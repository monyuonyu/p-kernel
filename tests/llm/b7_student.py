#!/usr/bin/env python3
"""b7_student.py - a student of student.c in the shape b7_conv.py asks for
(B7, #54): an object with logp(ctx, cont) and gen(ctx, seed, maxb), talking to
b7_student.c over a pipe. No learning, and nothing here measures the real
bundle: that waits for the audit (research/conversation-continues.md §3 5).

  Proc(argv)                 any server that speaks the protocol of b7_student.c
  build(out_dir, nc=None)    compiles b7_student.c (nc-shift: -DB7W_NC_SHIFT,
                             nc-load: -DB7W_NC_NOLOAD)
  Student(tier, seed, blob=None, exe=None)   a Proc on the built server

  b7_student.py selftest [nc-shift|nc-load]   exit 0 = ALL PASS (nc-shift: only W3
      red; W2 still holds, as row t depends only on bytes 0..t. nc-load: only W6 red)

The self-test only uses a fake server and made-up short conversations:
  W1 the wrapper round-trips bytes (newline, 0x00, UTF-8) through a fake
     server whose answers are known; a server error raises
  W2 chain rule: logp(c, a+b) = logp(c, a) + logp(c+a, b) (|d| < 1e-3)
  W3 one byte: the 256 values of exp(logp(c, [v])) add up to 1 (|d| < 1e-4)
  W4 gen: the same seed gives the same bytes, 5 seeds give 2 or more
     different ones, never more than maxb
  W5 the window: a context and continuation over 256 bytes is an error, not cut
  W6 a saved blob loads back: loaded over a server of seed 2, it scores the
     same logp as the seed-1 server that saved it, and a fresh seed-2 server
     does not
  W7 b7_conv's M1 and M3 run on 3 made-up conversations with a fresh S, the
     same numbers twice, M1 within 0..100
  W8 a tier other than exactly S, M or L (X, m, SS, empty) is refused, not
     taken for M
"""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
SRC = os.path.join(HERE, "b7_student.c")
STUDENT_C = os.path.join(ROOT, "arch", "common", "llm", "student.c")
CFLAGS = ["-std=c11", "-O1", "-Wall", "-Wextra", "-ffp-contract=off", "-Werror=vla"]


class ServerError(Exception):
    pass


def _hex(b):
    return b.hex() if b else "-"


class Proc:
    def __init__(self, argv):
        self.p = subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE)

    def _ask(self, line):
        self.p.stdin.write((line + "\n").encode("ascii"))
        self.p.stdin.flush()
        r = self.p.stdout.readline().decode("ascii").rstrip("\n")
        if not r or r[0] == "E":
            raise ServerError(r or "the server ended")
        return r

    def logp(self, ctx, cont):
        r = self._ask("L %s %s" % (_hex(ctx), _hex(cont)))
        return float(r.split()[1])

    def gen(self, ctx, seed, maxb):
        r = self._ask("G %s %d %d" % (_hex(ctx), seed & ((1 << 63) - 1), maxb))
        h = r.split()[1]
        return b"" if h == "-" else bytes.fromhex(h)

    def save(self, path):
        return int(self._ask("S %s" % path).split()[1])

    def close(self):
        try:
            self.p.stdin.write(b"Q\n")
            self.p.stdin.close()
        except (BrokenPipeError, ValueError):
            pass
        self.p.wait()


NC_FLAGS = {"nc-shift": "-DB7W_NC_SHIFT", "nc-load": "-DB7W_NC_NOLOAD"}
NC_REDS = {"nc-shift": ["W3"], "nc-load": ["W6"]}


def build(out_dir, nc=None):
    exe = os.path.join(out_dir, "b7_student_" + nc if nc else "b7_student")
    cmd = [os.environ.get("CC", "cc")] + CFLAGS + ([NC_FLAGS[nc]] if nc else []) + \
        [SRC, STUDENT_C, "-lm", "-o", exe]
    subprocess.check_call(cmd)
    return exe


def Student(tier, seed, blob=None, exe=None):
    argv = [exe, tier, str(seed)] + ([blob] if blob else [])
    return Proc(argv)


FAKE = r'''
import sys
for line in sys.stdin:
    w = line.split()
    if not w or w[0] == "Q":
        break
    if w[0] == "L":
        c = b"" if w[1] == "-" else bytes.fromhex(w[1])
        k = b"" if w[2] == "-" else bytes.fromhex(w[2])
        print("L %d" % (-(len(c) * 1000 + len(k))) if c != b"bad" else "E bad")
    elif w[0] == "G":
        c = bytes.fromhex(w[1])
        print("G " + (c[::-1] + b"\n").hex()[:2 * int(w[3])])
    sys.stdout.flush()
'''

CONVS = [
    {"id": 0, "tag": "りんご", "other": "バナナ", "other2": "レモン",
     "turns": [{"a": "バナナ、レモン、りんご", "b": "甘そうだね"}, {"a": "赤いのを剥く", "b": "半分ずつね"},
               {"a": "赤いのは何？", "b": "りんごだね"}]},
    {"id": 1, "tag": "電車", "other": "バス", "other2": "徒歩",
     "turns": [{"a": "電車が止まりバスと徒歩", "b": "大変だったね"}, {"a": "線路に木が倒れた", "b": "仕方ないね"},
               {"a": "止まったのは？", "b": "電車だったね"}]},
    {"id": 2, "tag": "風鈴", "other": "朝顔", "other2": "すだれ",
     "turns": [{"a": "風鈴と朝顔とすだれ", "b": "夏らしいね"}, {"a": "チリンと鳴る", "b": "涼しいね"},
               {"a": "鳴るのは何？", "b": "風鈴だよね"}]},
]


def selftest(mode):
    sys.path.insert(0, HERE)
    import b7_conv as B
    res = {}

    def say(t, ok, msg):
        res[t] = ok
        print("[b7-student] %s %s %s" % (t, "PASS" if ok else "FAIL", msg))

    with tempfile.TemporaryDirectory() as d:
        fake = os.path.join(d, "fake.py")
        with open(fake, "w") as f:
            f.write(FAKE)
        fp = Proc([sys.executable, "-I", fake])
        weird = "a\n\x00、ー".encode("utf-8")
        v1 = fp.logp(weird, b"\n\x00")
        g1 = fp.gen(weird, 7, 5)
        try:
            fp.logp(b"bad", b"x")
            raised = False
        except ServerError:
            raised = True
        fp.close()
        say("W1", v1 == -(len(weird) * 1000 + 2) and g1 == (weird[::-1] + b"\n")[:5] and raised,
            "fake server: logp %s, gen %r, an error raises %s" % (v1, g1, raised))

        exe = build(d, nc=(mode if mode in NC_FLAGS else None))
        s = Student("S", 1, exe=exe)
        c = "A:暑いね\nB:".encode("utf-8")
        a, b = "そう".encode("utf-8"), "だね\n".encode("utf-8")
        whole = s.logp(c, a + b)
        parts = s.logp(c, a) + s.logp(c + a, b)
        say("W2", abs(whole - parts) < 1e-3, "chain rule: %.6f vs %.6f" % (whole, parts))

        import math
        tot = sum(math.exp(s.logp(c, bytes([v]))) for v in range(256))
        say("W3", abs(tot - 1.0) < 1e-4, "one byte: the 256 probabilities add up to %.7f" % tot)

        gs = [s.gen(c, seed, 37) for seed in (1, 2, 3, 4, 5)]
        same = s.gen(c, 3, 37) == gs[2]
        say("W4", same and len(set(gs)) >= 2 and all(len(x) <= 37 for x in gs),
            "gen: same seed same bytes %s, %d different of 5, longest %d" % (
                same, len(set(gs)), max(len(x) for x in gs)))

        try:
            s.logp(b"x" * 250, b"y" * 7)
            over = False
        except ServerError:
            over = True
        fit = s.logp(b"x" * 250, b"y" * 6) < 0
        say("W5", over and fit, "257 bytes refused %s, 256 bytes scored %s" % (over, fit))

        blob = os.path.join(d, "s1.blob")
        nb = s.save(blob)
        # loaded over a server of ANOTHER seed: with the saver's seed an
        # untrained model scores the same even when nothing is loaded
        s2 = Student("S", 2, blob=blob, exe=exe)
        s3 = Student("S", 2, exe=exe)
        x1, x2, x3 = s.logp(c, a + b), s2.logp(c, a + b), s3.logp(c, a + b)
        s2.close()
        s3.close()
        say("W6", nb > 0 and x1 == x2 and x1 != x3,
            "blob %d bytes: saved %.6f, loaded %.6f, seed 2 %.6f" % (nb, x1, x2, x3))

        refused = []
        for t in ("X", "m", "SS", ""):
            sx = Student(t, 1, exe=exe)
            try:
                sx.logp(c, a)
                refused.append(False)
            except (ServerError, BrokenPipeError):
                refused.append(True)
            sx.close()
        say("W8", all(refused), "a tier other than S, M, L refused: %s" % refused)

        bad = B.check_bundle(CONVS)
        n1 = (B.m1(s, CONVS), B.m3(s, CONVS, seed=1))
        n2 = (B.m1(s, CONVS), B.m3(s, CONVS, seed=1))
        s.close()
        # the made-up conversations are 3, not 120: only the shape problems count
        shape = [p for p in bad if "conversations, want" not in p and "conversations (M3" not in p]
        say("W7", n1 == n2 and 0.0 <= n1[0] <= 100.0 and not shape,
            "made-up conversations: M1 %.1f%%, M3 kept %s %s, the same twice %s, shape problems %d" % (
                n1[0], n1[1][0], n1[1][1], n1 == n2, len(shape)))

    reds = [t for t, ok in sorted(res.items()) if not ok]
    if mode in NC_REDS:
        if reds == NC_REDS[mode]:
            print("[b7-student] NC RED as expected: %s" % " ".join(reds))
            return 0
        print("[b7-student] NC wrong reds: %s" % reds)
        return 1
    print("[b7-student] %s" % ("ALL PASS" if not reds else "RED: " + " ".join(reds)))
    return 0 if not reds else 1


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "selftest":
        sys.exit(selftest(sys.argv[2] if len(sys.argv) > 2 else "plain"))
    print(__doc__)
    sys.exit(2)
