#!/usr/bin/env python3
"""galaxy_page_dom.py — the page (arch/common/web/galaxy.html) in headless Chromium
against a stand-in node (the replies below are fixed). One line per check:
  P1-zh       zh-CN, zh-TW, ... find the Chinese texts; a bare zh does not
  P2-bytes    the consent fields hold no more bytes than the node keeps (24 / 1024)
  P3-413      only a 409 says "the text was updated"; another refusal keeps the fields
  P4-behind   a DEAD star behind the camera does not stop the drawing
  P5-inside   the wheel reaches the inside of the star and comes back out at once
  P6-open     a record that does not load shows nothing of the one before; a flag
              that was not stored goes back
  P7-close    the waiting line goes away when the WebSocket closes
  P8-loop     hiding and showing the page leaves one drawing loop, not several
  P9-pages    a list in pages ("next") is shown whole
Usage: galaxy_page_dom.py [galaxy.html]   needs playwright and a chromium (PK_CHROMIUM)
exit 0 = "[gx-page] ALL PASS"."""
import http.server, json, os, sys, threading
from playwright.sync_api import sync_playwright

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HTML = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "arch/common/web/galaxy.html")
LANGS = {"ja": "日本語", "en": "English", "zh-Hans": "简体中文", "zh-Hant": "繁體中文", "pt": "Português"}
PEERS = [dict(id=i, state=s, region=0, fresh=1000, pressure=10, threat=0, atrisk=0, device=0, rtt=0) for i, s in ((4, 1), (5, 3), (6, 2))]
profile = [413]                                  # what POST /profile answers


class H(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def out(self, code, body, ctype="application/json", **hd):
        b = body if isinstance(body, bytes) else (body if isinstance(body, str) else json.dumps(body)).encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(b)))
        for k, v in hd.items():
            self.send_header(k.replace("_", "-"), v)
        self.end_headers()
        self.wfile.write(b)

    def do_GET(self):
        p, _, q = self.path.partition("?")
        if p == "/":
            self.out(200, open(HTML, "rb").read(), "text/html; charset=utf-8")
        elif p == "/langs":
            self.out(200, LANGS)
        elif p == "/galaxy.json":
            self.out(200, dict(me=dict(id=1, region=0, dmn=0, pending=0), peers=PEERS, dropped=0))
        elif p == "/profile.json":
            self.out(200, dict(none=False, seq=1))
        elif p == "/manifesto":
            self.out(200, "words", "text/plain", X_Manifesto_Id="ab" * 32, X_Manifesto_Lang="en")
        elif p == "/ark/rec.json":
            a = int(q[5:]) if q.startswith("from=") else 0
            rows = [dict(no=n, seq=1, time=1, vis="self", learn="no", len=1) for n in range(a, min(a + 3, 7))]
            self.out(200, dict(records=rows, **({"next": a + 3} if a + 3 < 7 else {})))
        elif p == "/ark/rec/0":
            self.out(200, "text of A", "application/octet-stream")
        elif p == "/ark/rec/1":
            self.out(503, "busy", "text/plain")
        else:
            self.out(404, "no", "text/plain")

    def do_POST(self):
        self.rfile.read(int(self.headers.get("Content-Length") or 0))
        if self.path == "/profile":
            self.out(profile[0], dict(ok=False, reason="mid", manifesto_id="cd" * 32))
        else:
            self.out(503, "busy", "text/plain")


bad = []


def res(name, ok, why=""):
    print("[gx-page] %s %s%s" % (name, "PASS" if ok else "FAIL", "" if ok else " (%s)" % (why,)), flush=True)
    if not ok:
        bad.append(name)


def main():
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    with sync_playwright() as p:
        exe = os.environ.get("PK_CHROMIUM")
        br = p.chromium.launch(executable_path=exe, args=["--no-sandbox"]) if exe else p.chromium.launch(args=["--no-sandbox"])
        pg = br.new_page(viewport={"width": 900, "height": 700}, locale="en-US")
        errs = []
        pg.on("pageerror", lambda e: errs.append(str(e)))
        pg.goto("http://127.0.0.1:%d/" % srv.server_address[1], wait_until="load")
        pg.wait_for_function("Object.keys(LANGS).length>1 && snap.peers.length===3", timeout=15000)

        want = {"zh-CN": "zh-Hans", "zh-SG": "zh-Hans", "zh-Hans-CN": "zh-Hans", "zh-TW": "zh-Hant", "zh-HK": "zh-Hant",
                "zh-Hant-HK": "zh-Hant", "zh-Hans-HK": "zh-Hans", "zh-Hant": "zh-Hant", "zh": None, "pt-BR": "pt", "xx": None}
        got = pg.evaluate("l=>Object.fromEntries(l.map(t=>[t,bestLang(t)]))", list(want))
        res("P1-zh", got == want, got)

        pg.evaluate("arkOpen(); document.getElementById('arkagree').click()")
        pg.fill("#arkhandle", "Александр Пушкин")
        pg.fill("#arkmsg", "あ" * 400)
        h, m = pg.input_value("#arkhandle"), pg.input_value("#arkmsg")
        res("P2-bytes", h == "Александр Пу" and m == "あ" * 341, (h, len(m)))

        def say(code):
            profile[0] = code
            return pg.evaluate("""async()=>{ await arkSubmit(true);
                const t=document.getElementById('msg').textContent, f=document.getElementById('arkfields').classList.contains('open');
                return [t===S('updated'), t===S('profilefail'), f]; }""")
        a, b = say(413), say(409)
        res("P3-413", a == [False, True, True] and b == [True, False, False], (a, b))
        pg.evaluate("arkClose()")

        # the frames of a second, counted at the first thing draw() does
        pg.evaluate("window._n=0; { const f=ctx.clearRect.bind(ctx); ctx.clearRect=(...a)=>{ window._n++; f(...a); }; } 0")
        errs.clear()
        still = pg.evaluate("""async()=>{ const w=ms=>new Promise(r=>setTimeout(r,ms));
            focusStar({me:false,p:snap.peers[0]});
            for(let i=0;i<40;i++){ yawUser+=0.35; await w(60); }
            camD=camDTarget=CAM_INNER; for(let i=0;i<20;i++){ yawUser+=0.35; await w(60); }
            const a=window._n; await w(500); focusStar(null); return window._n-a; }""")
        res("P4-behind", still > 0 and not errs, (still, errs[:1]))

        z = pg.evaluate("""()=>{ const o=[]; camDTarget=CAMD;
            const wheel=(n,dy)=>{ for(let i=0;i<n;i++) cv.dispatchEvent(new WheelEvent("wheel",{deltaY:dy,cancelable:true})); };
            wheel(60,-100); o.push(camDTarget===CAM_INNER); camD=camDTarget; o.push(revInner()); wheel(20,100); o.push(camDTarget>0); return o; }""")
        res("P5-inside", z == [True, 1, True], z)
        pg.evaluate("camDTarget=CAMD; 0")

        o = pg.evaluate("""async()=>{ const $=id=>document.getElementById(id);
            await arOpen(0); const a=[$("aredit").value,$("areditsave").disabled,$("arvis").value];
            $("arvis").value="public"; await $("arvis").onchange(); const f=$("arvis").value;
            await arOpen(1); return [a,f,[$("aredit").value,$("arbody").textContent,$("areditsave").disabled]]; }""")
        res("P6-open", o == [["text of A", False, "self"], "self", ["", "", True]], o)

        c = pg.evaluate("""async()=>{ chatThinkingShow(); const a=!!chatThinkEl; connectWS();
            for(let i=0;i<50 && chatThinkEl;i++) await new Promise(r=>setTimeout(r,100)); return [a,!!chatThinkEl]; }""")
        res("P7-close", c == [True, False], c)

        l = pg.evaluate("""async()=>{ let hid=false; Object.defineProperty(document,"hidden",{get:()=>hid,configurable:true});
            for(let i=0;i<3;i++){ hid=true; document.dispatchEvent(new Event("visibilitychange")); hid=false; document.dispatchEvent(new Event("visibilitychange")); }
            const raf=()=>new Promise(r=>requestAnimationFrame(r)); await raf(); await raf();
            const a=window._n; for(let i=0;i<10;i++) await raf(); return window._n-a; }""")
        res("P8-loop", 9 <= l <= 11, "%s drawings in 10 frames" % l)

        n = pg.evaluate("arList().then(r=>r.map(x=>x.no))")
        res("P9-pages", n == list(range(7)), n)
        br.close()
    print("[gx-page] ALL PASS" if not bad else "[gx-page] RED: " + " ".join(bad))
    return 1 if bad else 0


sys.exit(main())
