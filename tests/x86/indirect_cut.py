#!/usr/bin/env python3
"""indirect_cut.py <bootloader.bin> <workdir> <base port> — four bare x86 kernels in
QEMU on a hub of this process (one Ethernet frame per UDP datagram), for
run_indirect_cut.sh. Once all see each other, the frames between node 0 and node 1
are dropped both ways; nodes 2 and 3 still reach both.
  C0  the four see each other ALIVE, and the cut dropped frames both ways
  C1  in 40 s neither 0 nor 1 says that the other is DEAD
  C2  after the cut each says SUSPECT once at most (drpc_task's own watch of 3 s
      without a heartbeat does not take turns with SWIM), and both end ALIVE
  C3  node 1 is killed: node 0 says DEAD within 60 s
Printed, not judged: how often a helper's ACK brought the other back to ALIVE
(a line only a node that was SUSPECT or DEAD prints)."""
import os, re, socket, subprocess, sys, threading, time

KERNEL, OUT, PORT = sys.argv[1], sys.argv[2], int(sys.argv[3])
N, HOLD = 4, 40
os.makedirs(OUT, exist_ok=True)
cut = stop = False
lost = [0, 0]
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
            if j == i:
                continue
            if cut and i < 2 and j < 2:
                lost[i] += 1
                continue
            try:
                socks[j].sendto(f, ("127.0.0.1", PORT + 20 + j))
            except OSError:
                pass


def res(what, ok, why):
    global fails
    fails += not ok
    print("%s %s (%s)" % (what, "PASS" if ok else "FAIL", why), flush=True)


for i in range(N):
    threading.Thread(target=pump, args=(i,), daemon=True).start()
qemu = []
for i in range(N):
    qemu.append(subprocess.Popen(
        [os.environ.get("QEMU", "qemu-system-x86_64"), "-m", "256", "-kernel", KERNEL, "-cpu", "qemu64",
         "-display", "none", "-no-reboot", "-serial", "stdio",
         "-netdev", "socket,id=n0,udp=127.0.0.1:%d,localaddr=127.0.0.1:%d" % (PORT + i, PORT + 20 + i),
         "-device", "rtl8139,netdev=n0,mac=52:54:00:00:00:%02x" % (i + 1)],
        stdin=subprocess.PIPE, stdout=open("%s/n%d.log" % (OUT, i), "wb"), stderr=subprocess.STDOUT))


def text(i):
    with open("%s/n%d.log" % (OUT, i), "rb") as f:
        return f.read().decode("latin-1").replace("\r", "")


def view(i):
    """what node i's `nodes` says now: {peer: state}"""
    at = len(text(i))
    try:
        qemu[i].stdin.write(b"nodes\n")
        qemu[i].stdin.flush()
    except OSError:
        return {}
    time.sleep(1.5)
    return {int(a): b for a, b in re.findall(r"^\s+(\d+)\s+([A-Z]+) ", text(i)[at:], re.M)}


def about(i, at, peer):
    """what node i said of the peer since `at`, a state it took from gossip too: which
    node says SUSPECT or DEAD first differs from run to run"""
    return [l for l in text(i)[at:].split("\n") if re.search(r"\[(swim|drpc)\] (gossip: )?node %d\b" % peer, l)]


try:
    t0 = time.time()
    met = False
    while not met and time.time() - t0 < 120:
        time.sleep(1)
        vs = [view(i) for i in range(N)]
        met = all(vs[i].get(j) == "ALIVE" for i in range(N) for j in range(N) if j != i)
    if not met:
        res("C0", False, "the four did not meet in 120 s: %s" % vs)
        sys.exit(1)
    time.sleep(3)
    at = [len(text(0)), len(text(1))]
    cut = True
    time.sleep(HOLD)
    said = [about(0, at[0], 1), about(1, at[1], 0)]
    now = [view(0).get(1), view(1).get(0)]
    res("C0", lost[0] > 0 and lost[1] > 0, "met; frames dropped 0>1 %d, 1>0 %d" % tuple(lost))
    dead = [sum("DEAD" in l for l in s) for s in said]
    res("C1", dead == [0, 0] and "DEAD" not in now, "DEAD lines %s, at the end %s" % (dead, now))
    via = [sum("ALIVE (indirect probe)" in l for l in s) for s in said]
    print("note back to ALIVE through a helper %s" % via, flush=True)
    print("note of the lines, by gossip %s" % [sum("gossip:" in l for l in s) for s in said], flush=True)
    sus = [sum("suspect" in l.lower() for l in s) for s in said]
    res("C2", max(sus) <= 1 and now == ["ALIVE", "ALIVE"], "SUSPECT lines %s, at the end %s" % (sus, now))
    at0 = len(text(0))
    qemu[1].kill()
    t0 = time.time()
    while time.time() - t0 < 60 and not any("DEAD" in l for l in about(0, at0, 1)):
        time.sleep(0.5)
    res("C3", any("DEAD" in l for l in about(0, at0, 1)), "node 1 killed: %.0f s" % (time.time() - t0))
    print("note node 0 on node 1: %s" % " | ".join(about(0, at0, 1)), flush=True)
finally:
    stop = True
    for q in qemu:
        q.kill()
sys.exit(1 if fails else 0)
