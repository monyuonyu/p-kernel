#!/usr/bin/env python3
"""[swim-indirect] SWIM's indirect probe (PING_REQ), three nodes.

A small stand-in relay (v1 wire, no key) that drops every frame between node 1 and
node 2; node 3 reaches both. Node 1's direct probe of node 2 never succeeds, so
only a helper (node 3) can bring the ACK. Node 1 must see node 2 alive and never
SUSPECT it. In the arm "cut" node 2 is cut off from node 3 too: then node 1 must
lose it (a helper must not vouch for a node it cannot reach).
SWIM numbers nodes from 0: PKERNEL_NODE_ID=2 is "node 1" in the log.
usage: swim_indirect.py <p-kernel> <workdir> <udp port>     exit 0 = PASS
"""
import os, select, socket, subprocess, sys, time

exe, work, port = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2]), int(sys.argv[3])
FORM, WATCH = 10, 25
REG, DATA, KEEP, BCAST = 1, 2, 3, 4


def arm(name, cut_all):
    sk = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sk.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 22)
    sk.bind(("127.0.0.1", port))
    nodes, logs, addr = [], [], {}
    for i in (1, 2, 3):
        d = os.path.join(work, f"{name}{i}")
        os.makedirs(d, exist_ok=True)
        env = {k: v for k, v in os.environ.items() if not k.startswith("PKERNEL_")}
        env.update(PKERNEL_NODE_ID=str(i), PKERNEL_AUTONET="1", PKERNEL_RELAY=f"127.0.0.1:{port}", PKERNEL_GALAXY="0", PKERNEL_PFS_DIR=d)
        logs.append(os.path.join(d, "node.log"))
        f = open(logs[-1], "wb")
        nodes.append(subprocess.Popen([exe], stdin=subprocess.PIPE, stdout=f, stderr=f, cwd=d, env=env))
    t0, mark = time.time(), 0
    try:
        while time.time() - t0 < FORM + WATCH:
            formed = time.time() - t0 >= FORM
            if formed and not mark:
                mark = os.path.getsize(logs[0]) or 1
            if not select.select([sk], [], [], 0.2)[0]:
                continue
            p, frm = sk.recvfrom(2048)
            if len(p) < 12 or p[:4] != b"YLER":
                continue
            typ, src, dst = p[5], p[6], p[7]
            addr[src] = frm
            if typ == KEEP:
                sk.sendto(p, frm)
            to = [dst] if typ == DATA else [n for n in addr if n != src] if typ == BCAST else []
            for n in to:
                if n not in addr:
                    continue
                if formed and ({src, n} == {1, 2} or (cut_all and 2 in (src, n))):
                    continue
                sk.sendto(p, addr[n])
    finally:
        for n in nodes:
            n.kill()
        for n in nodes:
            n.wait()
        sk.close()
    log = open(logs[0], "rb").read()
    up = b"node 1 discovered" in log[:mark] or b"node 1 -> ALIVE" in log[:mark]
    after = log[mark:]
    return up, after.count(b"node 1 -> SUSPECT"), after.count(b"node 1 -> DEAD")


fails = 0
for name, cut_all in (("half", False), ("cut", True)):
    up, sus, dead = arm(name, cut_all)
    ok = up and (sus > 0 and dead > 0 if cut_all else sus == 0 and dead == 0)
    fails += not ok
    print(f"[swim-indirect] {'PASS' if ok else 'FAIL'} {name}: met before the cut {up}, "
          f"node 1 logged SUSPECT {sus} DEAD {dead} for node 2 (want {'both > 0' if cut_all else '0 and 0'})", flush=True)
sys.exit(1 if fails else 0)
