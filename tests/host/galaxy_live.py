#!/usr/bin/env python3
"""[gx-live] what a person types reaches a real node whole, and the answers can be read
by a browser (galaxy.c).
  L1  /manifesto in the script a Chinese browser's language means; a bare zh is not mapped
  L2  a refused word with a quote in it is still JSON
  L3  POST /profile takes the three fields full of 3-byte characters (URL-encoded: 9 each)
  L4  a handle cut to 24 bytes is cut between letters, and /ws opens with a UTF-8 frame
  L5  a handle that is no UTF-8 at all does not break /ws either
  L6  clients that connect and never finish a request (one per slot) are let go
usage: galaxy_live.py <p-kernel> <workdir> <port>     exit 0 = ALL PASS
"""
import base64, http.client, json, os, socket, subprocess, sys, time
from urllib.parse import quote

exe, work, port = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2]), int(sys.argv[3])
log = open(os.path.join(work, "node.log"), "wb")
node = subprocess.Popen([exe], stdin=subprocess.PIPE, stdout=log, stderr=log, cwd=work,
                        env=dict(os.environ, PKERNEL_PFS_DIR=work, PKERNEL_GALAXY_PORT=str(port)))
tok, bad = "", []


def req(method, path, body=None, **hd):
    c = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
    # as long as a browser's own headers are
    h = {"X-Galaxy-Token": tok, "User-Agent": "Mozilla/5.0 " + "x" * 600}
    h.update({k.replace("_", "-"): v for k, v in hd.items()})
    c.request(method, path, body, h)
    r = c.getresponse()
    return r.status, r.headers, r.read()


def first_frame():
    s = socket.create_connection(("127.0.0.1", port), 10)
    key = base64.b64encode(b"0123456789abcdef").decode()
    s.sendall(f"GET /ws?t={tok} HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nUpgrade: websocket\r\n"
              f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\n\r\n".encode())
    f = s.makefile("rb")
    while f.readline() not in (b"\r\n", b""):
        pass
    h = f.read(2)
    n = h[1] if h[1] < 126 else int.from_bytes(f.read(2), "big")
    b = f.read(n)
    s.close()
    return json.loads(b.decode("utf-8"))["me"]["star"]


def res(name, ok, why):
    print("[gx-live] %s %s%s" % (name, "PASS" if ok else "FAIL", "" if ok else " (%r)" % (why,)), flush=True)
    if not ok:
        bad.append(name)


def attempt(name, f):
    try:
        ok, why = f()
    except Exception as e:
        ok, why = False, e
    res(name, ok, why)


def l1():
    lang = lambda path, **h: req("GET", path, **h)[1]["X-Manifesto-Lang"]
    got = [lang("/manifesto?lang=" + t) for t in ("zh-CN", "zh-TW", "zh-Hant-HK", "zh-Hans", "zh", "pt-BR")]
    got += [lang("/manifesto", Accept_Language=t) for t in ("zh-CN,zh;q=0.9,en;q=0.8", "zh-TW,zh;q=0.9", "zh,ja;q=0.9")]
    return got == ["zh-Hans", "zh-Hant", "zh-Hant", "zh-Hans", "en", "pt", "zh-Hans", "zh-Hant", "ja"], got


def l2():
    st, _, b = req("POST", "/ask", "k=" + quote('a"b\\'))
    return st == 403 and json.loads(b)["word"] == 'a"b\\', b


def profile(**f):
    return req("POST", "/profile", "ack=1&mid=" + mid + "".join("&%s=%s" % (k, quote(v)) for k, v in f.items()))


def l3():
    st, _, b = profile(handle="\u3042" * 8, name="\u3042" * 16, msg="\u3042" * 341)
    p = json.loads(req("GET", "/profile.json")[2])
    return st == 200 and (p.get("handle_len"), p.get("name_len"), p.get("msg_len")) == (24, 48, 1023), (st, b, p)


def l4():
    st = profile(handle="Александр Пушкин")[0]
    s = first_frame()
    return st == 200 and s == "Александр Пу", (st, s)


def l5():
    st = profile(handle=b"\xff\xe3\x81")[0]
    s = first_frame()
    return st == 200 and s and set(s) == {"\ufffd"}, (st, s)


def l6():
    held = [socket.create_connection(("127.0.0.1", port), 10) for _ in range(4)]
    held[0].sendall(b"GET / HTTP/1.1\r\nX: ")
    t = time.time()
    while time.time() - t < 40:
        try:
            if req("GET", "/manifesto")[0] == 200:
                return True, ""
        except (OSError, http.client.HTTPException):
            time.sleep(1)
    return False, "40 s with 4 silent clients: no answer"


try:
    for _ in range(150):
        try:
            mid = req("GET", "/manifesto")[1]["X-Manifesto-Id"]
            break
        except OSError:
            time.sleep(0.2)
    tok = open(os.path.join(work, "galaxy.token")).read().strip()
    for name, f in (("L1", l1), ("L2", l2), ("L3", l3), ("L4", l4), ("L5", l5), ("L6", l6)):
        attempt(name, f)
finally:
    node.kill()
    node.wait()
print("[gx-live] ALL PASS" if not bad else "[gx-live] RED: " + " ".join(bad))
sys.exit(1 if bad else 0)
