#!/usr/bin/env python3
"""replica_live.py <bootloader.bin> <workdir> <base port> — three bare x86 kernels in QEMU, each with its own
FAT32 disk, on a hub of this process that can cut a node off. The promises of run_replica_marks.sh through the
real shell, net_task, SWIM and persist.c:
  R1  nine topics are deleted on node 0 while node 2 is cut off; joined again, all nine are gone on all, and stay so
  R2  a topic is deleted on node 0, and 3 s later published again on node 1: it is on all, and stays
  R3  node 2 saves its topics and its power goes; another topic is deleted; node 2 starts from its disk: the topic
      is gone on all, and one that nobody deleted is there
  R4  twelve topics are saved on all, deleted, and all save again; then the power of all goes: none is back
Output: "R<n> PASS|FAIL (why)"; ~4 min; exit 1 when one fails."""
import os, re, socket, sys, threading, time
from x86vm import VM, fat32

KERNEL, OUT, PORT = sys.argv[1], sys.argv[2], int(sys.argv[3])
N, fails = 3, 0
os.makedirs(OUT, exist_ok=True)
off = set()                                          # nodes that are cut off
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
            if j != i and i not in off and j not in off:
                try:
                    socks[j].sendto(f, ("127.0.0.1", PORT + 20 + j))
                except OSError:
                    pass


def boot(i, n):
    vm = VM(["-no-reboot", "-kernel", KERNEL, "-drive", "file=%s/d%d.img,format=raw,if=ide,index=0" % (OUT, i),
             "-netdev", "socket,id=n0,udp=127.0.0.1:%d,localaddr=127.0.0.1:%d" % (PORT + i, PORT + 20 + i),
             "-device", "rtl8139,netdev=n0,mac=52:54:00:00:00:%02x" % (i + 1)], "%s/n%d-%d.log" % (OUT, i, n))
    if vm.wait("p-kernel>", 60) < 0:
        print("node %d did not boot" % i)
    return vm


def run(i, line):
    return vm[i].cmd(line, "p-kernel>", 20) or ""


def topics(i):
    return set(re.findall(r"^\s+\d+\s+(\S+)\s+\S+\s+\d+", run(i, "topic list"), re.M))


def until(f, secs):
    end = time.time() + secs
    while time.time() < end:
        if f():
            return True
        time.sleep(1)
    return False


def state(i, j, st):
    return bool(re.search(r"^\s+%d\s+%s " % (j, st), run(i, "nodes"), re.M))


def met():
    return until(lambda: all(state(i, j, "ALIVE") for i in range(N) for j in range(N) if i != j), 90)


def stays(f, secs):
    """f holds at every look for so long"""
    return not until(lambda: not f(), secs)


def res(what, ok, why):
    global fails
    fails += not ok
    print("%s %s (%s)" % (what, "PASS" if ok else "FAIL", why), flush=True)


for i in range(N):
    threading.Thread(target=pump, args=(i,), daemon=True).start()
    fat32("%s/d%d.img" % (OUT, i), {"README.TXT": b"x\n"})
vm = [boot(i, 0) for i in range(N)]
A = {"t%d" % k for k in range(1, 10)}
ok = met()
for t in sorted(A) + ["r", "u", "keep"]:
    run(0, "topic pub %s one" % t)
had = until(lambda: all(A | {"r", "u", "keep"} <= topics(i) for i in range(N)), 60)
time.sleep(25)                                       # the numbers: 6 rounds at the latest, and one more round
off.add(2)
apart = until(lambda: state(0, 2, "DEAD") and state(2, 0, "DEAD"), 90)
for t in sorted(A):
    run(0, "topic del " + t)
heard = until(lambda: not A & (topics(0) | topics(1)), 15)
off.clear()
joined = met()
none = lambda: not any(A & topics(i) for i in range(N))
gone = until(none, 30)
kept = stays(none, 12)
res("R1", ok and had and apart and heard and joined and gone and kept, "met %s, all had them %s, cut %s, 1 heard it %s, joined %s, gone on all %s, stays so %s; left: %s"
    % (ok, had, apart, heard, joined, gone, kept, [sorted(A & topics(i)) for i in range(N)]))

every = lambda t: all(t in topics(i) for i in range(N))
had = every("r")
run(0, "topic del r")
time.sleep(3)
gone = not any("r" in topics(i) for i in range(N))
run(1, "topic pub r two")
time.sleep(8)                                        # what the others heard is dropped, the round brings it
back = until(lambda: every("r"), 10)
kept = stays(lambda: every("r"), 25)
res("R2", had and gone and back and kept, "all had it %s, gone on all %s, again on all %s, stays so %s: %s" % (had, gone, back, kept, ["r" in topics(i) for i in range(N)]))

run(2, "persist save")
had = every("u") and every("keep")
vm[2].close()
until(lambda: state(0, 2, "DEAD"), 60)
run(0, "topic del u")
vm[2] = boot(2, 1)
restored = 'restored "u"' in vm[2].out and 'restored "keep"' in vm[2].out
joined = met()
none = lambda: not any("u" in topics(i) for i in range(N))
gone = until(none, 40)
kept = stays(none, 25)
res("R3", had and restored and joined and gone and kept and every("keep"), "all had it %s, 2 has it from its disk %s, joined %s, gone on all %s, stays so %s, the other one is on all %s"
    % (had, restored, joined, gone, kept, every("keep")))

Q = {"q%d" % k for k in range(12)}
for q in sorted(Q):
    run(0, "topic pub %s one" % q)
had = until(lambda: all(Q <= topics(i) for i in range(N)), 30)
for i in range(N):
    run(i, "persist save")
for q in sorted(Q):
    run(0, "topic del " + q)
none = lambda: not any(Q & topics(i) for i in range(N))
gone = until(none, 15)
for i in range(N):
    run(i, "persist save")
for v in vm:
    v.close()
vm = [boot(i, 2) for i in range(N)]
restored = all('restored "keep"' in v.out for v in vm)
joined = met()
kept = stays(none, 12)
res("R4", had and gone and restored and joined and kept and every("keep"), "all had them %s, gone on all %s, all start from their disks %s, joined %s, none is back %s, the other one is on all %s; back: %s"
    % (had, gone, restored, joined, kept, every("keep"), [sorted(Q & topics(i)) for i in range(N)]))
for v in vm:
    v.close()
sys.exit(fails != 0)
