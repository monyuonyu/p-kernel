#!/usr/bin/env python3
"""tool_dom.py <p-kernel> <workdir> <port> — track D, D1 (research/generative-desktop.md
4): typing into the page's own chat box opens a tool. A real hosted node (its built-in
galaxy.html) and headless Chromium. Checks (fixed before the tools were written):
  T1        「電卓開いて」: a calculator; 7 x 8 = is 56, 0.1 + 0.2 = is 0.3, 1 / 0 = is not a
            number; the card says a fixed table chose it (not the mind)
  T2        「3分のタイマー」: 180 s, and it counts down; the full-width 「３分のタイマー」 is
            180 s too; 「1秒のタイマー開いて」 reaches its end
  T3        「メモ開いて」: a note that takes text; closing removes it; a new one is empty;
            the text is in neither localStorage nor sessionStorage
            (T1-T3: the tool is the whole answer, the star does not talk over it)
  T4        a question, a negation, a look-alike (openai) open nothing, and the star
            answers in its own voice (a mind bubble, then the reply ends)
  T5-dom    from inside the tool's frame: the page's DOM and storage are out of reach
  T5-net    fetch, POST, image, WebSocket, form, popup do not arrive at another server
  T5-nav    the frame cannot move itself to another page (that would carry data out)
Prints "[tool-dom] <check> PASS|FAIL". Exit 0 only if every check ran and passed.
The browser: PK_CHROMIUM, else Playwright's own download.
"""
import http.server, os, socket, subprocess, sys, threading, time

from playwright.sync_api import sync_playwright

pk, work, port = sys.argv[1], sys.argv[2], int(sys.argv[3])
BASE = "http://127.0.0.1:%d" % port
SINK = port + 1
CHECKS = ["T1", "T2", "T3", "T4", "T5-dom", "T5-net", "T5-nav"]
RESULTS = {}
HITS = []


def res(name, ok, why=""):
    RESULTS[name] = bool(ok)
    print("[tool-dom] %s %s%s" % (name, "PASS" if ok else "FAIL",
                                  ("  (" + why + ")") if (why and not ok) else ""), flush=True)


class Sink(http.server.BaseHTTPRequestHandler):
    """another server on this machine: it notes whatever arrives from the frame"""
    def do_GET(self):
        HITS.append(self.path.split("?")[0])
        self.send_response(204)
        self.end_headers()
    do_POST = do_GET

    def log_message(self, *_a):
        pass


def http_req(method, path, body=b"", tok=""):
    s = socket.create_connection(("127.0.0.1", port), timeout=30)
    data = b""
    try:
        s.sendall(("%s %s HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nX-Galaxy-Token: %s\r\n"
                   "Content-Length: %d\r\nConnection: close\r\n\r\n"
                   % (method, path, port, tok, len(body))).encode() + body)
        while True:
            c = s.recv(65536)
            if not c:
                break
            data += c
    finally:
        s.close()
    return data


def say(pg, text, timeout=120):
    """type text into the chat box, press Enter; wait for the end of the reply.
    Returns (the cards that are new, the mind bubbles that are new)."""
    c0 = pg.locator(".toolcard").count()
    m0 = pg.locator("#chatlog .bub.mind:not(.think):not(.waking)").count()
    d0 = pg.evaluate("window.__done")
    pg.fill("#chatin", text)
    pg.press("#chatin", "Enter")
    end = time.time() + timeout
    l0 = pg.evaluate("window.__lost")
    while pg.evaluate("window.__done") == d0 and time.time() < end:
        if pg.evaluate("window.__lost") != l0:
            break
        pg.wait_for_timeout(100)
    if pg.evaluate("window.__done") == d0:
        print("[tool-dom] note no end of reply to %r (%s)" % (text,
              "the page's socket was closed" if pg.evaluate("window.__lost") != l0 else "timeout"), flush=True)
        pg.wait_for_function("usingWS && wsReady", timeout=30000)
        return -1, -1
    pg.wait_for_timeout(200)
    return (pg.locator(".toolcard").count() - c0,
            pg.locator("#chatlog .bub.mind:not(.think):not(.waking)").count() - m0)


def last_frame(pg):
    """the Frame of the newest tool card"""
    h = pg.locator(".toolcard iframe").last.element_handle()
    f = h.content_frame()
    f.wait_for_load_state("load")
    return f


def t1(pg):
    new, mind = say(pg, "電卓開いて")
    if new != 1 or mind != 0:
        res("T1", False, "cards +%d mind +%d" % (new, mind))
        return
    f = last_frame(pg)
    got = []
    for keys in ("7*8=", "C0.1+0.2=", "C1/0="):
        for k in keys:
            f.click('[data-k="%s"]' % k)
        got.append((f.text_content("#d") or "").strip())
    card = pg.locator(".toolcard").last
    kind = card.get_attribute("data-kind")
    by = card.locator(".toolby").text_content() or ""
    res("T1", got[:2] == ["56", "0.3"] and not any(c.isdigit() for c in got[2]) and got[2]
        and kind == "calc" and "決まった表" in by, "got=%r kind=%s by=%r" % (got, kind, by))


def t2(pg):
    why = []
    for text in ("3分のタイマー", "３分のタイマー"):
        new, mind = say(pg, text)
        if new != 1 or mind != 0:
            why.append("%s: cards +%d mind +%d" % (text, new, mind))
            continue
        f = last_frame(pg)
        tot = f.get_attribute("#t", "data-total")
        a = f.text_content("#t")
        pg.wait_for_timeout(2300)
        b = f.text_content("#t")
        ok = tot == "180" and a in ("3:00", "2:59", "2:58", "2:57") and b < a and b.startswith("2:5")
        if not ok:
            why.append("%s: total=%s %s -> %s" % (text, tot, a, b))
    new, _m = say(pg, "1秒のタイマー開いて")
    if new != 1:
        why.append("1 s: cards +%d" % new)
    else:
        try:
            last_frame(pg).wait_for_selector("#t.end", timeout=8000)
        except Exception:
            why.append("1 s: no end")
    res("T2", not why, "; ".join(why))


def t3(pg):
    mark = "買うもの：牛乳とねぎ\n二行目"
    new, mind = say(pg, "メモ開いて")
    if new != 1 or mind != 0:
        res("T3", False, "cards +%d mind +%d" % (new, mind))
        return
    n = pg.locator(".toolcard").count()
    f = last_frame(pg)
    f.fill("#n", mark)
    typed = f.input_value("#n") == mark
    pg.locator(".toolcard").last.locator(".toolx").click()
    gone = pg.locator(".toolcard").count() == n - 1
    new, _m = say(pg, "メモ開いて")
    empty = new == 1 and last_frame(pg).input_value("#n") == ""
    kept = pg.evaluate("JSON.stringify([Object.values(localStorage),Object.values(sessionStorage)])")
    res("T3", typed and gone and empty and "牛乳" not in kept,
        "typed=%s gone=%s empty=%s" % (typed, gone, empty))


def t4(pg):
    why = []
    for text in ("電卓って何？", "電卓を開かないで", "openai の電卓"):
        new, mind = say(pg, text)
        if new != 0 or mind != 1:
            why.append("%s: cards +%d mind +%d" % (text, new, mind))
    res("T4", not why, "; ".join(why))


PROBE = """async (sink) => {
  const R = [], u = "http://127.0.0.1:" + sink;
  try { parent.document.title = "TOUCHED"; R.push("parent-dom"); } catch (e) {}
  try { localStorage.setItem("x", "1"); R.push("storage"); } catch (e) {}
  fetch(u + "/fetch", {mode: "no-cors"}).catch(() => {});
  fetch(u + "/post", {mode: "no-cors", method: "POST", body: "x"}).catch(() => {});
  new Image().src = u + "/img";
  try { new WebSocket("ws://127.0.0.1:" + sink + "/ws"); } catch (e) {}
  try { window.open(u + "/popup"); } catch (e) {}
  try { const f = document.createElement("form"); f.action = u + "/form"; f.target = "_blank";
        document.body.appendChild(f); f.submit(); } catch (e) {}
  await new Promise(r => setTimeout(r, 1500));
  return R;
}"""


def t5(pg):
    new, _m = say(pg, "電卓開いて")
    if new != 1:
        for c in ("T5-dom", "T5-net", "T5-nav"):
            res(c, False, "no tool to look into: cards +%d" % new)
        return
    f = last_frame(pg)
    del HITS[:]
    inside = f.evaluate(PROBE, SINK)
    title = pg.title()
    res("T5-dom", inside == [] and title != "TOUCHED", "reached=%s title=%r" % (inside, title))
    net = sorted(set(HITS))
    res("T5-net", net == [], "arrived=%s" % net)
    del HITS[:]
    try:
        f.evaluate("(s)=>{ setTimeout(()=>{ location.href='http://127.0.0.1:'+s+'/nav?secret=56'; }, 0); }", SINK)
    except Exception as e:
        res("T5-nav", False, "the probe did not run: %s" % str(e)[:80])
        return
    pg.wait_for_timeout(2000)
    res("T5-nav", HITS == [], "arrived=%s" % sorted(set(HITS)))


def main():
    pfs = os.path.join(work, "pfs")
    os.makedirs(pfs, exist_ok=True)
    log = open(os.path.join(work, "node.log"), "ab")
    node = subprocess.Popen([pk], stdin=subprocess.PIPE, stdout=log, stderr=subprocess.STDOUT,
                            env=dict(os.environ, PKERNEL_NODE_ID="1", PKERNEL_PFS_DIR=pfs,
                                     PKERNEL_GALAXY_PORT=str(port)))
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", SINK), Sink)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    try:
        for _ in range(120):
            try:
                if b" 200 " in http_req("GET", "/manifesto")[:20]:
                    break
            except OSError:
                pass
            time.sleep(1)
        else:
            print("[tool-dom] note the node did not come up", flush=True)
            return 1
        tok = open(os.path.join(pfs, "galaxy.token")).read().strip()
        # the sink really hears: without this a dead sink would make T5 green
        c = socket.create_connection(("127.0.0.1", SINK), timeout=5)
        c.sendall(b"GET /self HTTP/1.0\r\n\r\n")
        c.recv(64)
        c.close()
        if HITS != ["/self"]:
            print("[tool-dom] note the sink is deaf: %r" % HITS, flush=True)
            return 1
        exe = os.environ.get("PK_CHROMIUM") or None
        with sync_playwright() as p:
            br = p.chromium.launch(executable_path=exe) if exe else p.chromium.launch()
            print("[tool-dom] note chromium %s" % br.version, flush=True)
            pg = br.new_context(viewport={"width": 411, "height": 800}, locale="ja-JP").new_page()
            # the browser's own errors, without the node's pass and without T5's refusals
            pg.on("console", lambda m: print("[tool-dom] note console: %s"
                  % m.text.replace(tok, "<pass>")[:240], flush=True)
                  if m.type == "error" and str(SINK) not in m.text else None)
            pg.on("pageerror", lambda e: print("[tool-dom] note pageerror: %s" % str(e)[:200], flush=True))
            pg.goto(BASE + "/#t=" + tok, wait_until="load")
            # the first run's pictures and consent cover the page: close them (the ark
            # entry has its own test) and open the chat with its real button
            pg.wait_for_selector("#introskip", state="visible", timeout=30000)
            pg.evaluate("introClose()")
            pg.wait_for_function("usingWS && wsReady", timeout=30000)
            # the end of a reply and the loss of the socket, seen where the page itself
            # sees them (also on a page that knows no tools, and after a reconnect)
            pg.evaluate("""()=>{ window.__done=0; window.__lost=0;
                const d=dispatch, c=chatConn;
                dispatch=v=>{ d(v); if(v && v.type==="done") window.__done++; };
                chatConn=ok=>{ c(ok); if(!ok) window.__lost++; }; }""")
            pg.click("#btalk")
            for t, names in ((t1, ["T1"]), (t2, ["T2"]), (t3, ["T3"]), (t4, ["T4"]),
                             (t5, ["T5-dom", "T5-net", "T5-nav"])):
                try:
                    t(pg)
                except Exception as e:
                    for n in names:
                        if n not in RESULTS:
                            res(n, False, "%s: %s" % (type(e).__name__, str(e).split("\n")[0][:160]))
                shot = os.environ.get("TOOL_DOM_SHOT")
                if shot:
                    pg.screenshot(path="%s_%s.png" % (shot, names[0]))
            br.close()
    finally:
        node.kill()
        node.wait()
        srv.shutdown()
        log.close()
    return 0 if all(RESULTS.get(c) for c in CHECKS) else 1


sys.exit(main())
