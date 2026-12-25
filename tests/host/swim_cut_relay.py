#!/usr/bin/env python3
"""swim_cut_relay.py -- a UDP hop in front of relay/relay that can cut the paths
between node a and the nodes b (one id, or 2,3,4) and no other (run_swim_indirect.sh).

  swim_cut_relay.py <listen port> <relay port> <id a> <id b> <control file>

Every node talks to <listen port>; each gets its own socket to the real relay,
so the relay sees one address per node. The control file is read as it changes:
  (absent or empty)  everything passes
  both               no frame from a reaches a b, none from a b reaches a
  ping               only a's SWIM PINGs to b are lost (one way)
The sender of a frame is byte 6 of the relay header (relay/relay.c); it is not
rewritten by the relay. <control file>.count holds "a>b N b>a M", the frames lost
(all b together).
"""
import os
import select
import socket
import sys

HEAD = 12 + 24                    # relay header + nonce and MAC (v2)
UDP = HEAD + 14 + 20              # Ethernet, IPv4 without options
SWIM_PORT, SWIM_PING = 7375, 0x20


def is_swim_ping(d):
    return (len(d) >= UDP + 8 + 12 and d[UDP - 11] == 17
            and int.from_bytes(d[UDP + 2:UDP + 4], "big") == SWIM_PORT
            and d[UDP + 8 + 5] == SWIM_PING)


def main():
    lport, rport, a = (int(x) for x in sys.argv[1:4])
    bs = {int(x) for x in sys.argv[4].split(",")}
    ctl = sys.argv[5]
    down = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    down.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
    down.bind(("127.0.0.1", lport))
    ups, back, node = {}, {}, {}   # address -> socket, socket -> address, address -> node id
    lost = [0, 0]                  # from a, to a
    mode, shown = "", None
    while True:
        ready, _, _ = select.select([down] + list(back), [], [], 0.2)
        try:
            with open(ctl) as f:
                mode = f.read().strip()
        except OSError:
            mode = ""
        for s in ready:
            try:
                d, peer = s.recvfrom(65536)
            except OSError:
                continue
            if s is down:
                if peer not in ups:
                    u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                    u.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
                    u.connect(("127.0.0.1", rport))
                    ups[peer], back[u] = u, peer
                if len(d) > 6 and d[6]:
                    node[peer] = d[6]
                try:
                    ups[peer].send(d)
                except OSError:
                    pass
                continue
            to = back[s]
            src, dst = d[6] if len(d) > 6 else 0, node.get(to, 0)
            out, back_in = src == a and dst in bs, src in bs and dst == a
            if (mode == "both" and (out or back_in)) or (mode == "ping" and out and is_swim_ping(d)):
                lost[0 if out else 1] += 1
                continue
            try:
                down.sendto(d, to)
            except OSError:
                pass
        if lost != shown:
            shown = list(lost)
            with open(ctl + ".tmp", "w") as f:
                f.write("a>b %d b>a %d\n" % tuple(lost))
            os.replace(ctl + ".tmp", ctl + ".count")


if __name__ == "__main__":
    main()
