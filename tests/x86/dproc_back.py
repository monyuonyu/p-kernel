#!/usr/bin/env python3
"""dproc_back.py <bootloader.bin> <disk.img> <workdir> <base port> [part...] — four bare x86 kernels
with a disk in QEMU on a hub of this process, for run_dproc_back.sh. Parts (all, in this order):
back   node 2 runs a daemon. Node 0 is cut from the others, calls node 2 DEAD and starts it itself.
  B0  the premise: node 0 started its copy while node 2's still runs
  B1  the cut heals: within 30 s only node 2's first copy is left, and every table names it
boot
  B2  node 2 is killed for real and boots again: node 0 has the one copy and keeps it
apart  node 3 runs it and the switch goes off: every node is alone and starts a copy of its own
  B3  the switch is on again: within 40 s only node 3's is left, and every table names it
  B4  `kill` on node 0: within 20 s it runs nowhere and no table has it
early  node 0 is cut the moment node 3 has said that it started it: only the direct word got out,
       no replica round (one every 3 s). Given more than once it is repeated until it fails.
  B5  as B1"""
import os, re, shutil, socket, subprocess, sys, threading, time

KERNEL, DISK, OUT, PORT = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4])
PARTS = sys.argv[5:] or ["back", "boot", "apart", "early"]
N = 4
APP = "/infer_d.elf"
os.makedirs(OUT, exist_ok=True)
cut = ""                                # "" whole, "0" node 0 alone, "all" every node alone
stop = False
fails = 0
socks = []
for i in range(N):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
    s.bind(("127.0.0.1", PORT + i))
    s.settimeout(0.5)
    socks.append(s)


def pump(i):
    while not stop:
        try:
            f = socks[i].recv(4096)
        except socket.timeout:
            continue
        for j in range(N):
            if j == i or cut == "all" or (cut == "0" and 0 in (i, j)):
                continue
            try:
                socks[j].sendto(f, ("127.0.0.1", PORT + 20 + j))
            except OSError:
                pass


def res(what, ok, why):
    global fails
    fails += not ok
    print("%s %s (%s)" % (what, "PASS" if ok else "FAIL", why), flush=True)


qemu = {}
log = {}


def boot(i, run):
    d = "%s/d%d.img" % (OUT, i)
    shutil.copy(DISK, d)
    log[i] = "%s/n%d.%d.log" % (OUT, i, run)
    qemu[i] = subprocess.Popen(
        [os.environ.get("QEMU", "qemu-system-x86_64"), "-m", "256", "-kernel", KERNEL, "-cpu", "qemu64",
         "-display", "none", "-no-reboot", "-serial", "stdio", "-drive", "file=%s,format=raw,if=ide,index=0" % d,
         "-netdev", "socket,id=n0,udp=127.0.0.1:%d,localaddr=127.0.0.1:%d" % (PORT + i, PORT + 20 + i),
         "-device", "rtl8139,netdev=n0,mac=52:54:00:00:00:%02x" % (i + 1)],
        stdin=subprocess.PIPE, stdout=open(log[i], "wb"), stderr=subprocess.STDOUT)


def text(i):
    with open(log[i], "rb") as f:
        return f.read().decode("utf-8", "replace").replace("\r", "")


def ask(i, cmd, wait=1.5):
    at = len(text(i))
    qemu[i].stdin.write(cmd.encode() + b"\n")
    qemu[i].stdin.flush()
    time.sleep(wait)
    return text(i)[at:]


def view(i):
    return {int(a): b for a, b in re.findall(r"^\s+(\d+)\s+([A-Z]+) ", ask(i, "nodes"), re.M)}


def table(i):
    """what node i's table says of the daemon: [(node, tid)] of the RUNNING rows"""
    return [(int(a), int(b)) for a, b in re.findall(r"^\s+\d+\s+RUNNING\s+(\d+)\s+(\d+)\s+%s" % APP, ask(i, "dproc"), re.M)]


def lives(i, tid):
    return re.search(r"^\s+%d\s+\d+\s+(RUN|READY|WAIT)" % tid, ask(i, "ps"), re.M) is not None


def until(what, secs):
    t0 = time.time()
    while time.time() - t0 < secs:
        if what():
            return time.time() - t0
        time.sleep(1)
    return None


def meet():
    return all(view(i).get(j) == "ALIVE" for i in range(N) for j in range(N) if j != i)


def spawn(i, wait, then_cut):
    global cut
    at = len(text(i))
    qemu[i].stdin.write(b"spawn " + APP.encode() + b"\n")
    qemu[i].stdin.flush()
    end = time.time() + wait
    while time.time() < end:
        m = re.search(r"registered  slot=\d+  path=%s  tid=(\d+)" % APP, text(i)[at:])
        if m:
            time.sleep(0.1)                 # the direct word is on its way to the others
            cut = then_cut
            return int(m.group(1))
        time.sleep(0.02)
    return 0


def execs(i, at=0):
    """the tids of the copies node i started since `at` in its log"""
    return [int(x) for x in re.findall(r"re-exec ok  new_tid=(\d+)", text(i)[at:])]


def running(at):
    """who runs it now: {node: tids}, of the copies started since `at` and of `first`"""
    mine = {i: execs(i, at[i]) + ([first[1]] if first[0] == i else []) for i in range(N)}
    return {i: [x for x in v if lives(i, x)] for i, v in mine.items() if v}


def only_first():
    r = running(at)
    return sum(r.values(), []) == [first[1]] and r.get(first[0]) == [first[1]] and [table(i) for i in range(N)] == [[first]] * N


def said():
    return "runs: %s, tables %s" % (running(at), [table(i) for i in range(N)])


for i in range(N):
    threading.Thread(target=pump, args=(i,), daemon=True).start()
for i in range(N):
    boot(i, 1)
first = (0, 0)
at = [0] * N


def begin(what, node, then_cut=""):
    """start the daemon on `node`, then cut; a program of an earlier part is ended first"""
    global first, at
    ask(0, "kill infer_d.elf", 1)
    if first[1] and until(lambda: not any(running(at).values()) and not any(table(i) for i in range(N)), 30) is None:
        res(what, False, "the program of the part before would not end; " + said())
        sys.exit(1)
    at = [len(text(i)) for i in range(N)]
    first = (node, spawn(node, 10, then_cut))
    if not first[1]:
        res(what, False, "the daemon did not start on node %d" % node)
        sys.exit(1)


try:
    if until(meet, 150) is None:
        res("B0", False, "the nodes did not meet in 150 s")
        sys.exit(1)
    if "back" in PARTS:
        begin("B0", 2)
        until(lambda: table(0) == [first], 20)
        cut = "0"
        took = until(lambda: execs(0, at[0]), 60)
        r = running(at)
        two = took is not None and bool(r.get(0)) and r.get(2) == [first[1]]
        res("B0", two, "node 0 is cut for %s s; runs: %s" % (took and round(took), r))
        if not two:
            sys.exit(1)
        cut = ""
        t = until(only_first, 30)
        res("B1", t is not None, "after %s s; %s" % (t and round(t), said()))
    if "boot" in PARTS:
        was = len(text(0))
        qemu[2].kill()
        qemu[2].wait()
        until(lambda: execs(0, was), 60)
        copy = (execs(0, was) or [0])[-1]
        boot(2, 2)
        back = until(meet, 90)
        time.sleep(10)                      # three rounds of heal_elf_task
        ok = copy > 0 and back is not None and lives(0, copy) and "taken back" not in text(2)
        res("B2", ok and table(0) == [(0, copy)], "node 0 tid %d runs: %s, node 2 is back: %s, tables %s" % (
            copy, copy > 0 and lives(0, copy), back is not None, [table(i) for i in range(N)]))
        first, at = (0, copy), [len(text(i)) for i in range(N)]
    if "apart" in PARTS:
        begin("B3", 3)
        until(lambda: all(table(i) == [first] for i in range(N)), 20)
        cut = "all"
        until(lambda: all(execs(i, at[i]) for i in range(3)), 60)
        r = running(at)
        cut = ""
        t = until(only_first, 40)
        n = len(sum(r.values(), []))
        res("B3", t is not None and n >= 3, "%d ran while every node was alone, after %s s %s" % (n, t and round(t), said()))
        ask(0, "kill infer_d.elf", 1)
        t = until(lambda: not any(running(at).values()) and not any(table(i) for i in range(N)), 20)
        res("B4", t is not None, "after %s s %s" % (t and round(t), said()))
    for _ in range(PARTS.count("early")):
        begin("B5", 3, "0")
        took = until(lambda: execs(0, at[0]), 60)
        r = running(at)
        cut = ""
        t = until(only_first, 40)
        res("B5", t is not None and took is not None, "ran while node 0 was cut: %s; after %s s %s" % (r, t and round(t), said()))
        if fails:
            break
finally:
    stop = True
    for q in qemu.values():
        q.kill()
    for i in range(N):
        try:
            os.remove("%s/d%d.img" % (OUT, i))
        except OSError:
            pass
sys.exit(1 if fails else 0)
