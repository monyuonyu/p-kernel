#!/usr/bin/env python3
"""dproc_back.py <bootloader.bin> <disk.img> <workdir> <base port> — three bare x86 kernels with
a disk in QEMU on a hub of this process, for run_dproc_back.sh. Node 2 runs a daemon. Node 0 is
cut from both others, calls node 2 DEAD and starts the daemon itself: two copies.
  B0  the premise: node 0 started its copy while node 2's still runs
  B1  the cut heals: within 30 s only node 2's first copy is left, and all three tables name it
  B2  node 2 is killed for real and boots again: node 0 has the one copy and keeps it"""
import os, re, shutil, socket, subprocess, sys, threading, time

KERNEL, DISK, OUT, PORT = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4])
N = 3
APP = "/infer_d.elf"
os.makedirs(OUT, exist_ok=True)
cut = stop = False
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
            if j == i or (cut and 0 in (i, j)):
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


for i in range(N):
    threading.Thread(target=pump, args=(i,), daemon=True).start()
for i in range(N):
    boot(i, 1)
try:
    if until(meet, 120) is None:
        res("B0", False, "the three did not meet in 120 s")
        sys.exit(1)
    m = re.search(r"registered  slot=\d+  path=%s  tid=(\d+)" % APP, ask(2, "spawn " + APP, 5))
    if not m:
        res("B0", False, "the daemon did not start on node 2")
        sys.exit(1)
    first = int(m.group(1))
    until(lambda: table(0) == [(2, first)], 20)
    cut = True
    took = until(lambda: re.search(r"re-exec ok  new_tid=(\d+)", text(0)), 60)
    m = re.search(r"re-exec ok  new_tid=(\d+)", text(0))
    copy = int(m.group(1)) if m else 0
    two = took is not None and lives(0, copy) and lives(2, first)
    res("B0", two, "node 2 tid %d and node 0 tid %d both run, the cut is %s s old" % (first, copy, took and round(took)))
    if not two:
        sys.exit(1)
    cut = False
    t = until(lambda: not lives(0, copy) and lives(2, first) and [table(i) for i in range(N)] == [[(2, first)]] * N, 30)
    res("B1", t is not None, "after %s s; node 0's copy runs: %s, node 2's: %s, tables %s" % (
        t and round(t), lives(0, copy), lives(2, first), [table(i) for i in range(N)]))
    at = len(text(0))
    qemu[2].kill()
    qemu[2].wait()
    until(lambda: re.search(r"re-exec ok  new_tid=(\d+)", text(0)[at:]), 60)
    m = re.search(r"re-exec ok  new_tid=(\d+)", text(0)[at:])
    copy = int(m.group(1)) if m else 0
    boot(2, 2)
    back = until(meet, 90)
    time.sleep(10)                          # three rounds of heal_elf_task
    ok = copy > 0 and back is not None and lives(0, copy) and "taken back" not in text(2)
    res("B2", ok and table(0) == [(0, copy)], "node 0 tid %d runs: %s, node 2 is back: %s, tables %s" % (
        copy, copy > 0 and lives(0, copy), back is not None, [table(i) for i in range(N)]))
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
