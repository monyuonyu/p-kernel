#!/usr/bin/env python3
"""sfs_live.py <bootloader.bin> <workdir> <base port> [cases] — two (L5: three) bare x86 kernels in QEMU,
each with its own FAT32 disk (200 transfers a second when L3 or L6 runs), on a hub of this process that can drop every frame.
Which copy of a /shared file survives is judged case by case in run_sfs_ver.sh; this
is the same promise through the real shell, net_task, SWIM, IDE and fat32.
  L0  a file written on one is on the other, and the other way round
  L1  cut; node 0 edits a file once, node 1 twice; joined again and synced: both have
      node 1's copy, and node 0's is in its /shared/old
  L2  cut; node 0 deletes a file and is restarted; joined again: the file is on neither
  L3  twelve files wait on node 0 and arrive in one sync within 20 s; neither node says
      SUSPECT or DEAD meanwhile (net_task that writes the table per file takes 23 s)
  L4  node 0 deletes a file it wrote after the last whole sync, while the two are cut,
      and its table is filled until the mark is dropped; joined again: the full table
      comes over in one sync, and the file stays deleted
  L5  three nodes, run alone: 0 deletes a file, 2 hears it, both fill their tables until the
      mark is dropped; 0, cut off, writes a new file under the name; 1 comes back with the
      deleted copy and meets 2 first; then all three meet: the new file is on all
  L6  eight files of 30 KB wait on node 0 and arrive in one sync within 150 s, whole at the first
      try; neither node says SUSPECT or DEAD meanwhile (net_task that writes them brings four)
L0 always runs before L1-L4 and L6; [cases] picks the others ("L1 L4"; default L1-L4). run_sfs_live.sh judges.
Output: "L<n> PASS|FAIL (why)". 2-5 min; exit 1 when one fails."""
import os, re, socket, sys, threading, time
from x86vm import VM, fat32

KERNEL, OUT, PORT = sys.argv[1], sys.argv[2], int(sys.argv[3])
CASES = (sys.argv[4] if len(sys.argv) > 4 else "L1 L2 L3 L4").split()
fails = 0
N = 3 if CASES == ["L5"] else 2
os.makedirs(OUT, exist_ok=True)
cut = False
links = {(a, b): True for a in range(N) for b in range(N) if a != b}
socks = []
for i in range(N):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
    s.bind(("127.0.0.1", PORT + i))
    socks.append(s)


def pump(i):
    while True:
        f = socks[i].recv(4096)
        for j in range(N):
            if j != i and not cut and links[(i, j)]:
                try:
                    socks[j].sendto(f, ("127.0.0.1", PORT + 20 + j))
                except OSError:
                    pass


def boot(i, n):
    vm = VM(["-no-reboot", "-kernel", KERNEL, "-drive", "file=%s/d%d.img,format=raw,if=ide,index=0%s" % (OUT, i, ",throttling.iops-total=200" if {"L3", "L6"} & set(CASES) else ""),
             "-netdev", "socket,id=n0,udp=127.0.0.1:%d,localaddr=127.0.0.1:%d" % (PORT + i, PORT + 20 + i),
             "-device", "rtl8139,netdev=n0,mac=52:54:00:00:00:%02x" % (i + 1)], "%s/n%d-%d.log" % (OUT, i, n))
    if vm.wait("p-kernel>", 60) < 0:
        print("node %d did not boot" % i)
    return vm


def cat(i, p):
    o = vm[i].cmd("cat " + p, "p-kernel>", 15) or ""
    m = re.search(r"\b(copy-\w+)", o.split("\n", 1)[-1])
    return m.group(1) if m else None


def until(f, secs):
    end = time.time() + secs
    while time.time() < end:
        if f():
            return True
        time.sleep(1)
    return False


def sees(i, state):
    return bool(re.search(r"^\s+%d\s+%s " % (1 - i, state), vm[i].cmd("nodes", "p-kernel>", 15) or "", re.M))


def run(i, line):
    return vm[i].cmd(line, "p-kernel>", 20) or ""


def link(a, b, on):
    links[(a, b)] = links[(b, a)] = on


def state(i, j, st):
    return bool(re.search(r"^\s+%d\s+%s " % (j, st), run(i, "nodes"), re.M))


def three():
    F, gone = "/shared/plan.txt", "the oldest delete mark goes: /shared/plan.txt"
    pairs = [(i, j) for i in range(N) for j in range(N) if i != j]
    met = until(lambda: all(state(i, j, "ALIVE") for i, j in pairs), 90)
    for i in range(N):
        run(i, "mkdir /shared")
    for t in "abc":
        run(0, "write %s copy-old%s" % (F, t))
    had = until(lambda: [cat(i, F) for i in range(N)] == ["copy-oldc"] * 3, 20)
    for i in range(N):
        run(i, "sfs sync"); time.sleep(3)
    link(1, 0, False); link(1, 2, False)
    until(lambda: all(state(i, j, "DEAD") for i, j in ((0, 1), (2, 1), (1, 0), (1, 2))), 90)
    run(0, "rm " + F)
    heard = until(lambda: cat(2, F) is None, 10)
    link(0, 2, False)

    def fill(i):
        for k in range(100):
            if gone in vm[i].out:
                break
            run(i, "write /shared/t%d%d.txt y" % (i, k)); run(i, "rm /shared/t%d%d.txt" % (i, k))
    th = [threading.Thread(target=fill, args=(i,)) for i in (0, 2)]
    for t in th:
        t.start()
    for t in th:
        t.join()
    dropped = [gone in vm[i].out for i in (0, 2)]
    run(0, "write %s copy-new" % F)
    link(1, 2, True)
    back = until(lambda: state(1, 2, "ALIVE") and state(2, 1, "ALIVE"), 90)
    run(1, "sfs sync"); time.sleep(8); run(2, "sfs sync"); time.sleep(8)
    mid = [cat(i, F) for i in range(N)]
    link(0, 1, True); link(0, 2, True)
    until(lambda: all(state(i, j, "ALIVE") for i, j in pairs), 120)
    for i in range(N):
        run(i, "sfs sync"); time.sleep(6)
    ok = until(lambda: [cat(i, F) for i in range(N)] == ["copy-new"] * 3, 100)
    res("L5", met and had and heard and all(dropped) and back and ok,
        "met %s, all had it %s, 2 heard the delete %s, marks dropped %s, 1 and 2 joined %s: %s; all joined: %s"
        % (met, had, heard, dropped, back, mid, [cat(i, F) for i in range(N)]))


def res(what, ok, why):
    global fails
    fails += not ok
    print("%s %s (%s)" % (what, "PASS" if ok else "FAIL", why), flush=True)


for i in range(N):
    threading.Thread(target=pump, args=(i,), daemon=True).start()
    fat32("%s/d%d.img" % (OUT, i), {"BIG%d.TXT" % k: (b"copy-%d " % k) * 4280 for k in range(8)} if "L6" in CASES else {"README.TXT": b"x\n"})
vm = [boot(i, 0) for i in range(N)]
if N == 3:
    three()
    for v in vm:
        v.close()
    sys.exit(fails != 0)
A, B = "/shared/notes.txt", "/shared/gone.txt"
met = until(lambda: sees(0, "ALIVE") and sees(1, "ALIVE"), 60)
run(0, "mkdir /shared"); run(1, "mkdir /shared")
run(0, "write %s copy-first" % A)
run(1, "write %s copy-second" % B)
ok = until(lambda: cat(1, A) == "copy-first" and cat(0, B) == "copy-second", 20)
res("L0", met and ok, "met %s; node 1 has %s, node 0 has %s" % (met, cat(1, A), cat(0, B)))

if "L1" in CASES:
    cut = True
    apart = until(lambda: sees(0, "DEAD") and sees(1, "DEAD"), 60)
    run(0, "write %s copy-node0" % A)
    run(1, "write %s copy-x" % A); run(1, "write %s copy-node1" % A)
    run(0, "rm " + B)
    cut = False
    back = until(lambda: sees(0, "ALIVE") and sees(1, "ALIVE"), 90)
    # node 1 asks first: if what arrives won, node 0's older copy would
    run(1, "sfs sync"); time.sleep(4); run(0, "sfs sync"); time.sleep(4)
    a0, a1 = cat(0, A), cat(1, A)
    old = [x for x in re.findall(r"notes\.txt\.\S+", run(0, "ls /shared/old"))]
    kept = [cat(0, "/shared/old/" + x) for x in old]
    res("L1", apart and back and a0 == a1 == "copy-node1" and "copy-node0" in kept,
        "cut %s, joined %s; node 0 %s, node 1 %s, in old on node 0: %s" % (apart, back, a0, a1, kept))

if "L2" in CASES:
    run(0, "write %s copy-third" % B); until(lambda: cat(1, B) == "copy-third", 15)
    had = cat(1, B)
    cut = True
    until(lambda: sees(0, "DEAD") and sees(1, "DEAD"), 60)
    run(0, "rm " + B); time.sleep(2)
    vm[0].close()
    cut = False
    vm[0] = boot(0, 1)
    back = until(lambda: sees(0, "ALIVE") and sees(1, "ALIVE"), 90)
    time.sleep(6); run(1, "sfs sync"); time.sleep(3)
    b0, b1 = cat(0, B), cat(1, B)
    res("L2", back and had == "copy-third" and b0 is None and b1 is None,
        "before the cut node 1 had %s; joined %s; now node 0 %s, node 1 %s" % (had, back, b0, b1))

if "L3" in CASES:
    cut = True
    until(lambda: sees(0, "DEAD") and sees(1, "DEAD"), 60)
    for k in range(12):
        run(0, "write /shared/f%d.txt copy-%d" % (k, k))
    cut = False
    back = until(lambda: sees(0, "ALIVE") and sees(1, "ALIVE"), 90)
    at, t0 = [len(v.out) for v in vm], time.time()
    run(1, "sfs sync")
    came = lambda: len(set(re.findall(r'received "/shared/(f\d+)', vm[1].out)))
    until(lambda: came() == 12, 20)
    took = time.time() - t0
    time.sleep(8)
    bad = [x for v, a in zip(vm, at) for x in re.findall(r"[^\r\n]*(?:SUSPECT|DEAD)[^\r\n]*", v.out[a:])]
    res("L3", back and came() == 12 and not bad, "joined %s; %d of 12 in %.0f s; %s" % (back, came(), took, bad[:3] or "no SUSPECT, no DEAD"))

if "L4" in CASES:
    run(0, "sfs sync"); time.sleep(4); run(1, "sfs sync"); time.sleep(4)
    full = [len(re.findall("in sync with node", v.out)) for v in vm]
    P = "/shared/plan.txt"
    run(0, "write %s copy-plan" % P)
    pushed = until(lambda: cat(1, P) == "copy-plan", 15)
    cut = True
    until(lambda: sees(0, "DEAD") and sees(1, "DEAD"), 60)
    run(0, "rm " + P)
    for k in range(100):
        if "the oldest delete mark goes: " + P in vm[0].out:
            break
        run(0, "write /shared/t%d.txt y" % k); run(0, "rm /shared/t%d.txt" % k)
    dropped = "the oldest delete mark goes: " + P in vm[0].out
    cut = False
    back = until(lambda: sees(0, "ALIVE") and sees(1, "ALIVE"), 90)
    n = [len(v.out) for v in vm]
    run(1, "sfs sync"); whole = until(lambda: "in sync with node" in vm[1].out[n[1]:], 20)
    run(0, "sfs sync"); time.sleep(8)
    p0, p1 = cat(0, P), cat(1, P)
    res("L4", min(full) > 0 and pushed and dropped and back and whole and p0 is None and p1 is None,
        "whole syncs before %s, pushed %s, mark dropped %s, joined %s, the full table came whole %s; now node 0 %s, node 1 %s"
        % (full, pushed, dropped, back, whole, p0, p1))

if "L6" in CASES:
    cut = True
    apart = until(lambda: sees(0, "DEAD") and sees(1, "DEAD"), 60)
    for k in range(8):
        vm[0].cmd("cp /BIG%d.TXT /shared/f%d.txt" % (k, k), "p-kernel>", 90)
    cut = False
    back = until(lambda: sees(0, "ALIVE") and sees(1, "ALIVE"), 90)
    time.sleep(3)
    at, t0 = [len(v.out) for v in vm], time.time()
    run(1, "sfs sync")
    came = lambda: len(set(re.findall(r'received "/shared/(f\d+)', vm[1].out)))
    until(lambda: came() == 8 and "in sync with node" in vm[1].out[at[1]:], 150)
    took = time.time() - t0
    time.sleep(8)
    bad = [x.strip() for v, a in zip(vm, at) for x in re.findall(r"[^\r\n]*(?:SUSPECT|DEAD|incomplete)[^\r\n]*", v.out[a:])]
    res("L6", apart and back and came() == 8 and not bad, "cut %s, joined %s; %d of 8 files of 30 KB in %.0f s; %s"
        % (apart, back, came(), took, bad[:3] or "no SUSPECT, no DEAD, whole at the first try"))

for v in vm:
    v.close()
sys.exit(fails != 0)
