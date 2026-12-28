#!/usr/bin/env python3
"""recovery_numbers.py <p-kernel> <relay> [--alone]: ROADMAP 1-10, first slice.

How many living nodes hold each sealed block of a person's records, before and after
nodes die, and does a new device with ark.key alone read everything? Measured from
outside: the block files (<64 hex>, first bytes "AKS") in each node's PKERNEL_PFS_DIR.
The scenes and the lines V1..V4 are fixed in
docs/architecture/30-module/research/ark-keys-recovery.md, section 2.
--alone: the negative, five nodes whose relay is not there (every line red).
--fill <n>: only "does the new, empty node get every block?", n fleets of each of
  l1  the relay stands still until 7 s after the new node is on the net: it sees nobody yet
  r1  the new node has the dead one's number, and that one had been heard asking before
In f1 it hangs on luck whether the new node sees somebody after 3 s: a kernel that asks once
came through on a quiet machine and never (0 of 4) on a busy one. l1 is red on it every time.
--gone: the fleet is replaced. An empty node joins (l1's way), then ALL the old ones die, and a
  new device reads what the empty one took over. RECOVERY_RECORDS=<n>: records written (6);
  past 16 the blocks (4 each) no longer fit a node's 64-slot table and live on in files alone.
RECOVERY_JOIN_BIN=<p-kernel>: another build for the nodes that join (older and newer together).
RECOVERY_LIAR_BIN=<p-kernel>: machine 1 runs this one (pfs_liar.py); the owner is then machine 3.
RECOVERY_KEEP=<dir>: the consoles of a fleet whose copies did not come back.
"""
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

BIN, RELAY = sys.argv[1], sys.argv[2]
ALONE = "--alone" in sys.argv
PORT0 = int(os.environ.get("RECOVERY_PORT", "7805"))
HEX = re.compile(r"^[0-9a-f]{64}$")
RECORDS = int(os.environ.get("RECOVERY_RECORDS", "6"))
KEY = "0123456789abcdef" * 4
JOIN_BIN = os.environ.get("RECOVERY_JOIN_BIN", BIN)
LIAR_BIN = os.environ.get("RECOVERY_LIAR_BIN")
OWNER = 2 if LIAR_BIN else 0


class Node:
    def __init__(self, d, num, name, port, binary=BIN):
        self.name, self.dir = name, os.path.join(d, name)
        os.makedirs(self.dir, exist_ok=True)
        env = {k: v for k, v in os.environ.items() if not k.startswith("PKERNEL_")}
        env.update(PKERNEL_NODE_ID=str(num), PKERNEL_AUTONET="1", PKERNEL_PFS_DIR=self.dir, PKERNEL_RELAY_KEY=KEY)
        env["PKERNEL_RELAY"] = "127.0.0.1:%d" % port       # --alone: nobody listens there. Unset, the
        if ALONE:                                          # nodes of one machine meet on the loopback
            env["PKERNEL_RELAY_AUTOFALLBACK"] = "0"
        self.log, self.t0 = "", time.monotonic()
        self.p = subprocess.Popen([binary], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env)
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for b in iter(lambda: self.p.stdout.read1(65536), b""):
            self.log += b.decode("utf-8", "replace").replace("\r", "")

    def say(self, s):
        self.p.stdin.write((s + "\n").encode())
        self.p.stdin.flush()

    def wait(self, pat, secs, start=0):
        end = time.monotonic() + secs
        while time.monotonic() < end:
            m = re.search(pat, self.log[start:])
            if m:
                return m
            time.sleep(0.05)
        return None

    def ask(self, cmd, pat, secs):
        at = len(self.log)
        self.say(cmd)
        return self.wait(pat, secs, at)

    def kill(self):
        if self.p.poll() is None:
            self.p.send_signal(signal.SIGKILL)
            self.p.wait()

    def blocks(self):
        out = set()
        for f in os.listdir(self.dir):
            if HEX.match(f):
                try:
                    with open(os.path.join(self.dir, f), "rb") as h:
                        if h.read(3) == b"AKS":
                            out.add(f)
                except OSError:
                    pass
        return out


def copies(ids, nodes):
    have = [n.blocks() for n in nodes if n.p.poll() is None]
    c = sorted(sum(i in h for h in have) for i in ids)
    return (c[0], c[len(c) // 2]) if c else (0, 0)


def write(a, text):
    return a.ask("ark rec new 1 " + text, r"\[ark-rec\] new no=(\d+) ", 20)


def sums(n, count):
    out = {}
    for i in range(count):
        m = n.ask("ark rec sum %d" % i, r"\[ark-rec\] sum no=%d .*?sha256=([0-9a-f]{64})" % i, 5)
        if m:
            out[i] = m.group(1)
    return out


def index_id(a):
    m = a.ask("ark rec ls", r"sealed=([0-9a-f]{64})", 10)
    return m.group(1) if m else None


def restore(d, port, key, sid, name):
    """a new device with the key alone: (node, seconds from its start to `restore done`, or None)"""
    n = Node(d, 1, name, port)
    if not n.wait(r"P2 version DAG ready", 60):
        return n, None
    n.ask("ark key import " + key, r"\[ark-key\] import ", 20)
    end = time.monotonic() + 60
    while time.monotonic() < end:
        m = n.ask("ark rec restore " + sid, r"\[ark-rec\] restore (done|error|cannot)", 30)
        if m and m.group(1) == "done":
            return n, time.monotonic() - n.t0
        time.sleep(2)                                  # just started: it sees nobody yet
    return n, None


def fleet(d, port, last=None):
    rp = None
    if not ALONE:
        rp = subprocess.Popen([RELAY, "-p", str(port)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                              env=dict(os.environ, PKERNEL_RELAY_KEY=KEY))
        time.sleep(1)
    ns = [None if i == last else Node(d, i + 1, "n%d" % i, port, LIAR_BIN if LIAR_BIN and i == 0 else BIN) for i in range(5)]
    for n in ns:
        if n:
            n.wait(r"P2 version DAG ready", 90)
    if last is not None:                               # the others are there when it asks
        time.sleep(8)
        ns[last] = Node(d, last + 1, "n%d" % last, port)
        ns[last].wait(r"P2 version DAG ready", 90)
    time.sleep(8)
    return rp, ns


def scene(name, dead, port, out, same_number=False, late=False, gone=False):
    d = tempfile.mkdtemp(prefix="recnum.")
    rp, ns, extra = None, [], []
    try:
        rp, ns = fleet(d, port, dead[0] if same_number else None)
        a = ns[OWNER]
        for i in range(RECORDS):
            write(a, "record %d of the scene %s" % (i, name))
        a.ask("ark rec sync", r"\[ark-rec\] sync( done|:)", 60)
        time.sleep(15)
        want, sid = sums(a, RECORDS), index_id(a)
        key = open(os.path.join(a.dir, "ark.key"), "rb").read().hex()
        ids = a.blocks()
        before = copies(ids, ns)
        for i in dead:
            ns[i].kill()
        t0 = time.monotonic()
        after = copies(ids, ns)
        if late and rp:
            rp.send_signal(signal.SIGSTOP)
        mark = {n: len(n.log) for n in ns}
        extra = [Node(d, dead[k] + 1 if same_number else 6 + k, "x%d" % k, port, JOIN_BIN) for k in range(len(dead))]
        if late and rp:
            extra[0].wait(r"\[net\] transport = ", 60)
            time.sleep(7)                              # it asks 3 s after that
            rp.send_signal(signal.SIGCONT)
        back = None
        while time.monotonic() - t0 < 120:
            if copies(ids, ns + extra)[0] >= before[0] > 1:
                back = time.monotonic() - t0
                break
            time.sleep(1)
        end = copies(ids, ns + extra)
        lack = [len(ids - n.blocks()) for n in extra]
        # the kernel's number is the id - 1; what an earlier node of that number was sent is not counted
        num = dead[0] if same_number else 5
        sent = sum(len(re.findall(r"\[pfs\] sent block id=\w+  len=\d+  to node %d " % num, n.log[mark[n]:])) for n in ns if n)
        keep = os.environ.get("RECOVERY_KEEP")
        if keep and (back is None or LIAR_BIN):
            os.makedirs(keep, exist_ok=True)
            for n in ns + extra:
                with open(os.path.join(keep, name + "-" + n.name + ".log"), "w") as h:
                    h.write(n.log)
            with open(os.path.join(keep, name + "-lack.txt"), "w") as h:
                for n in extra:
                    h.write("%s lacks %s\n" % (n.name, " ".join(sorted(ids - n.blocks()))))
        if LIAR_BIN:
            said = re.findall(r"\[liar\] said (\d+)", ns[0].log)
            print("[recovery] the liar said it %s times or more" % (said[-1] if said else "0"))
        if gone:
            for n in ns:
                n.kill()
            time.sleep(20)                             # the new node has seen them go
        r, secs = restore(d, port, key, sid, "a2") if sid else (None, None)
        got = sums(r, RECORDS) if r and secs is not None else {}
        if r:
            extra.append(r)
        same = sum(1 for i in want if got.get(i) == want[i])
        out[name] = dict(blocks=len(ids), before=before, after=after, end=end, back=back, sent=sent, lack=lack, read=secs, same=same, wrote=len(want))
    finally:
        for n in ns + extra:
            n.kill()
        if rp:
            rp.kill()
        shutil.rmtree(d, ignore_errors=True)


def rpo(gap, port, out):
    d = tempfile.mkdtemp(prefix="recnum.")
    rp, ns, r = None, [], None
    try:
        rp, ns = fleet(d, port)
        a = ns[0]
        for i in range(3):
            write(a, "older record %d" % i)
        a.ask("ark rec sync", r"\[ark-rec\] sync( done|:)", 60)
        time.sleep(10)
        old = index_id(a)
        key = open(os.path.join(a.dir, "ark.key"), "rb").read().hex()
        write(a, "the last record, %d s before the power went" % gap)
        t = time.monotonic()
        new = index_id(a)
        time.sleep(max(0.0, gap - (time.monotonic() - t)))
        a.kill()
        r, secs = restore(d, port, key, new, "a2") if new else (None, None)
        n = len(sums(r, 4)) if secs is not None else 0
        if secs is None and old:                       # the newest index is lost: the one before it
            if r:
                r.kill()
            r, secs = restore(d, port, key, old, "a3")
            n = len(sums(r, 4)) if secs is not None else 0
        out["rpo%d" % gap] = 4 - n
    finally:
        for n in ns + ([r] if r else []):
            n.kill()
        if rp:
            rp.kill()
        shutil.rmtree(d, ignore_errors=True)


def many(k, gone=False):
    out = {}
    if gone:
        ts = [threading.Thread(target=scene, args=("gone", [1], PORT0, out, False, True, True))]
    else:
        ts = [threading.Thread(target=scene, args=("l1.%d" % i, [1], PORT0 + i, out, False, True)) for i in range(k)]
        ts += [threading.Thread(target=scene, args=("r1.%d" % i, [1], PORT0 + k + i, out, True)) for i in range(k)]
    for t in ts:
        t.start()
    for t in ts:
        t.join()
    for n in sorted(out):
        o = out[n]
        print("[recovery] %s before=%d end=%d back=%s; the new node lacks %d of %d, %d blocks were sent to it; a new device: %d of %d" %
              (n, o["before"][0], o["end"][0], "never" if o["back"] is None else "%.0f s" % o["back"], sum(o["lack"]), o["blocks"], o["sent"], o["same"], o["wrote"]))
    print("[recovery] back in %d of %d" % (sum(1 for o in out.values() if o["back"] is not None), len(ts)))


def main():
    if "--gone" in sys.argv:
        return many(1, True)
    if "--fill" in sys.argv:
        return many(int(sys.argv[sys.argv.index("--fill") + 1]))
    out = {}
    jobs = [("f1", [0]), ("f2", [0, 1]), ("r1", [1])]
    ts = [threading.Thread(target=scene, args=(n, dead, PORT0 + i, out, n == "r1")) for i, (n, dead) in enumerate(jobs)]
    for t in ts:
        t.start()
    for t in ts:
        t.join()
    ts = [threading.Thread(target=rpo, args=(g, PORT0 + 3 + i, out)) for i, g in enumerate((0, 1, 3))]
    for t in ts:
        t.start()
    for t in ts:
        t.join()
    sec = lambda x: "never" if x is None else "%.0f s" % x
    red = []
    for n, dead in jobs:
        o = out.get(n)
        if not o:
            print("[recovery] %s: no numbers" % n)
            red += ["V1", "V4" if n == "r1" else "V2"]
            continue
        print("[recovery] %s killed=%d sealed blocks=%d copies (fewest/median) before=%d/%d after=%d/%d at the end=%d/%d; back in %s, the new nodes lack %s; "
              "a new device read all in %s; records %d of %d" % ((n, len(dead), o["blocks"]) + o["before"] + o["after"] + o["end"] +
                                                                (sec(o["back"]), "+".join(map(str, o["lack"])), sec(o["read"]), o["same"], o["wrote"])))
        if o["wrote"] != RECORDS or o["same"] != RECORDS:
            red.append("V1")
        if o["back"] is None:
            red.append("V4" if n == "r1" else "V2")
    print("[recovery] killed 0, 1, 3 s after the last record was written: records lost %s" %
          ", ".join(str(out.get("rpo%d" % g, "?")) for g in (0, 1, 3)))
    if out.get("rpo3") != 0:
        red.append("V3")
    red = sorted(set(red))
    for v, what in (("V1", "every record reads the same on a new device"), ("V2", "the copies are back within 120 s of the new nodes"),
                    ("V3", "a record written 3 s before the end is not lost"),
                    ("V4", "the same for an empty node under the dead one's number")):
        print("[recovery] %s %s: %s" % ("FAIL" if v in red else "PASS", v, what))
    print("[recovery] RESULT %s" % (" ".join(red) if red else "none red"))


main()
