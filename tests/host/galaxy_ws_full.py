#!/usr/bin/env python3
"""[gx-ws-full] a WebSocket client that does not read (galaxy.c).

It sends PINGs with a 100-byte body and reads nothing until the node's socket and
its 4 KB out-buffer are full, then reads everything. The socket buffer must be small
for that, so the script runs itself in a network namespace of its own (unshare -n)
and lowers tcp_wmem there; the host's setting is not touched. Each frame that arrives must
be whole: a frame that does not fit is dropped, never cut (header without body).
usage: galaxy_ws_full.py <p-kernel> <workdir> <port>     exit 0 = PASS
"""
import base64, fcntl, os, select, socket, struct, subprocess, sys, time

if os.environ.get("GX_WS_NS") != "1":
    os.environ["GX_WS_NS"] = "1"
    # root needs no user namespace, and in one it could not open files of other users
    # (the CI checkout lies in a home directory of mode 750)
    os.execvp("unshare", ["unshare", "-n" if os.geteuid() == 0 else "-rn", sys.executable] + sys.argv)
with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as _s:      # lo up (IFF_UP | IFF_RUNNING)
    fcntl.ioctl(_s, 0x8914, struct.pack("16sH14x", b"lo", 0x41))
with open("/proc/sys/net/ipv4/tcp_wmem", "w") as _f:
    _f.write("4096 4096 8192")

exe, work, port = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2]), int(sys.argv[3])
env = dict(os.environ, PKERNEL_PFS_DIR=work, PKERNEL_GALAXY_PORT=str(port))
log = open(os.path.join(work, "node.log"), "wb")
node = subprocess.Popen([exe], stdin=subprocess.PIPE, stdout=log, stderr=log, cwd=work, env=env)


def frame(op, body):
    mask = b"\1\2\3\4"
    return bytes([0x80 | op, 0x80 | len(body)]) + mask + bytes(c ^ mask[i & 3] for i, c in enumerate(body))


def run():
    s, end = None, time.time() + 30
    while time.time() < end:
        try:
            s = socket.socket()
            s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 2048)
            s.connect(("127.0.0.1", port))
            break
        except OSError:
            s = None
            time.sleep(0.2)
    if s is None:
        return "the node did not open its port"
    tok = open(os.path.join(work, "galaxy.token")).read().strip()
    key = base64.b64encode(b"0123456789abcdef").decode()
    s.sendall(f"GET /ws?t={tok} HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nUpgrade: websocket\r\n"
              f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\n\r\n".encode())
    buf = b""
    while b"\r\n\r\n" not in buf:
        d = s.recv(1024)
        if not d:
            return "no 101"
        buf += d
    if b" 101 " not in buf.split(b"\r\n")[0] + b" ":
        return "no 101: %r" % buf[:80]
    buf = buf.split(b"\r\n\r\n", 1)[1]
    s.setblocking(False)
    ping, sent, stop, out = frame(9, b"p" * 100), 0, time.time() + 5, b""
    while time.time() < stop:                 # fill it: the node takes 3 KB per 50 ms
        out = out or ping * 27
        try:
            n = s.send(out)
            sent += n
            out = out[n:]
        except BlockingIOError:
            time.sleep(0.02)
    print(f"[gx-ws-full] {sent} bytes of PING sent")
    frames, pongs, last = 0, 0, time.time()
    while time.time() - last < 2:
        if select.select([s], [], [], 0.2)[0]:
            d = s.recv(65536)
            if not d:
                break
            buf += d
            last = time.time()
        while len(buf) >= 2:
            op, n, h = buf[0], buf[1], 2
            if op not in (0x81, 0x88, 0x89, 0x8A) or n & 0x80:
                return f"torn stream after {frames} whole frames: {buf[:12].hex()}"
            if n == 126:
                if len(buf) < 4:
                    break
                n, h = struct.unpack(">H", buf[2:4])[0], 4
            if len(buf) < h + n:
                break
            body, buf = buf[h:h + n], buf[h + n:]
            if (op == 0x8A and body != b"p" * 100) or (op == 0x81 and not (body[:1] == b"{" and body[-1:] == b"}")):
                return f"torn frame after {frames} whole frames: op {op:#x} body {body[:24]!r}"
            frames += 1
            pongs += op == 0x8A
        if frames > 200000:
            break
    if pongs == 0:
        return "no PONG at all"
    if pongs * len(ping) >= sent:
        return "the out-buffer never filled (nothing was tested)"
    print(f"[gx-ws-full] {frames} whole frames, {pongs} PONG for {sent // len(ping)} PING")
    return None


try:
    why = run()
finally:
    node.kill()
    node.wait()
print("[gx-ws-full] " + (f"FAIL {why}" if why else "PASS"))
sys.exit(1 if why else 0)
