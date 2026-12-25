#!/usr/bin/env python3
"""sfs_live.py <bootloader.bin> <workdir> <base port> — two bare x86 kernels in QEMU,
each with its own FAT32 disk of 200 transfers a second, on a hub of this process that can drop every frame.
Which copy of a /shared file survives is judged case by case in run_sfs_ver.sh; this
is the same promise through the real shell, net_task, SWIM, IDE and fat32.
  L0  a file written on one is on the other, and the other way round
  L1  cut; node 0 edits a file once, node 1 twice; joined again and synced: both have
      node 1's copy, and node 0's is in its /shared/old
  L2  cut; node 0 deletes a file and is restarted; joined again: the file is on neither
  L3  twelve files wait on node 0 and arrive in one sync within 20 s; neither node says
      SUSPECT or DEAD meanwhile (net_task that writes the table per file takes 23 s)
Output: "L<n> PASS|FAIL (why)". ~3 min."""
import os, re, socket, sys, threading, time
from x86vm import VM, fat32

KERNEL, OUT, PORT = sys.argv[1], sys.argv[2], int(sys.argv[3])
os.makedirs(OUT, exist_ok=True)
cut = False
socks = []
for i in range(2):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
    s.bind(("127.0.0.1", PORT + i))
    socks.append(s)


def pump(i):
    while True:
        f = socks[i].recv(4096)
        if not cut:
            try:
                socks[1 - i].sendto(f, ("127.0.0.1", PORT + 20 + 1 - i))
            except OSError:
                pass


def boot(i, n):
    vm = VM(["-no-reboot", "-kernel", KERNEL, "-drive", "file=%s/d%d.img,format=raw,if=ide,index=0,throttling.iops-total=200" % (OUT, i),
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


def res(what, ok, why):
    print("%s %s (%s)" % (what, "PASS" if ok else "FAIL", why), flush=True)


for i in range(2):
    threading.Thread(target=pump, args=(i,), daemon=True).start()
    fat32("%s/d%d.img" % (OUT, i), {"README.TXT": b"x\n"})
vm = [boot(0, 0), boot(1, 0)]
A, B = "/shared/notes.txt", "/shared/gone.txt"
met = until(lambda: sees(0, "ALIVE") and sees(1, "ALIVE"), 60)
run(0, "mkdir /shared"); run(1, "mkdir /shared")
run(0, "write %s copy-first" % A)
run(1, "write %s copy-second" % B)
ok = until(lambda: cat(1, A) == "copy-first" and cat(0, B) == "copy-second", 20)
res("L0", met and ok, "met %s; node 1 has %s, node 0 has %s" % (met, cat(1, A), cat(0, B)))

cut = True
apart = until(lambda: sees(0, "DEAD") and sees(1, "DEAD"), 60)
run(0, "write %s copy-node0" % A)
run(1, "write %s copy-x" % A); run(1, "write %s copy-node1" % A)
run(0, "rm " + B)
cut = False
back = until(lambda: sees(0, "ALIVE") and sees(1, "ALIVE"), 90)
run(0, "sfs sync"); time.sleep(3); run(1, "sfs sync"); time.sleep(3)
a0, a1 = cat(0, A), cat(1, A)
old = [x for x in re.findall(r"notes\.txt\.\S+", run(0, "ls /shared/old"))]
kept = [cat(0, "/shared/old/" + x) for x in old]
res("L1", apart and back and a0 == a1 == "copy-node1" and "copy-node0" in kept,
    "cut %s, joined %s; node 0 %s, node 1 %s, in old on node 0: %s" % (apart, back, a0, a1, kept))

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
for v in vm:
    v.close()
