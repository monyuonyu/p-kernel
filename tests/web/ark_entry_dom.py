#!/usr/bin/env python3
"""ark_entry_dom.py <p-kernel> <workdir> <port> — ark-entry.md 7.3 A8 and 7.2 4:
the page's own first screens, driven in headless Chromium against a real hosted
node (the real galaxy.html as built into the binary, the real /ark routes).

The order the page must walk (7.2 4): the manifesto -> consent -> the key backup ->
the heir -> the first record. Checks (fixed before the screens were written):
  A8-url     opened as /#t=<pass>: the page moved the pass to sessionStorage and
             took it out of the URL (history.replaceState)
  A8-ask     (added 2026-11-21 after the first form) the key step opens on the
             explanation: no POST /ark/key/backup and no key in the DOM until "show"
  A8-order   after consent the key screen is the only step shown; the heir and the
             record steps are not shown until "written down"; the record step not
             until the heir is set or skipped. The page's POSTs come in this order:
             /profile, /ark/key/backup, /ark/key/backup/done, /ark/heir, /ark/rec
  A8-key     the 64 hex on the key screen are ark.key on disk; a second
             POST /ark/key/backup (with the pass, from outside) is 410
  A8-clear   after "written down" the 64 hex are gone from the DOM (added after the
             screens were written, with its negative nc-keep-key)
  A8-header  every request the page made to a guarded route carried
             X-Galaxy-Token = the pass, and none was answered 401
  A8-heir    GET /ark/heir (with the pass) is the 64 hex typed on the heir step
  A8-rec     GET /ark/rec.json has one record; GET /ark/rec/<no> is the UTF-8 of what
             was typed, byte for byte (multibyte, trailing blanks, blank lines)
  A8-done    after the record the overlay is closed; a reload (no #t=, the pass from
             sessionStorage) shows neither the intro nor the entry screens
Second node (a fresh store), the "come back" path:
  A8-later   (added with A8-ask) "later" on the key step closes the entry with no
             key POST; a reload opens the key step again
  A8-resume  the key was shown, the page reloaded before "written down": the entry
             opens on the key step again, says it was shown once (#aekeygone, the
             route is 410) and does not show the key; "written down" goes on
  A8-skip    "skip" on the heir step: GET /ark/heir is null, the record still writes
Node 1 after A8 and A10: A11-row, A11-card (the moment line and its card PNG; see a11)
Prints "[ark-dom] <check> PASS|FAIL". Exit 0 only if every check ran and passed.
The browser: PK_CHROMIUM = a chrome-headless-shell / chromium binary, else
Playwright's own download (CI: `python3 -m playwright install chromium`).
"""
import base64, hashlib, json, os, re, socket, struct, subprocess, sys, time

from playwright.sync_api import sync_playwright

pk, work, port = sys.argv[1], sys.argv[2], int(sys.argv[3])
HOSTH = "127.0.0.1:%d" % port
BASE = "http://%s" % HOSTH
HEIR = "ab" * 31 + "cd"
REC_TEXT = "朝の散歩、café   \n\n二行目のあと空白  \nend\t"
RESULTS = {}


def res(name, ok, why=""):
    RESULTS[name] = bool(ok)
    print("[ark-dom] %s %s%s" % (name, "PASS" if ok else "FAIL",
                                 ("  (" + why + ")") if (why and not ok) else ""), flush=True)


def raw(method, path, body=b"", tok=None):
    h = "Host: %s\r\n" % HOSTH
    if tok:
        h += "X-Galaxy-Token: %s\r\n" % tok
    if method == "POST":
        h += "Content-Type: text/plain\r\nContent-Length: %d\r\n" % len(body)
    s = socket.create_connection(("127.0.0.1", port), timeout=30)
    data = b""
    try:
        s.sendall(("%s %s HTTP/1.1\r\n%sConnection: close\r\n\r\n" % (method, path, h)).encode() + body)
        while True:
            c = s.recv(65536)
            if not c:
                break
            data += c
    except OSError:
        pass
    finally:
        s.close()
    m = re.match(rb"HTTP/1\.[01] (\d{3})", data)
    he = data.find(b"\r\n\r\n")
    return (int(m.group(1)) if m else None), (data[he + 4:] if he >= 0 else b"")


LIVE = []                                 # nodes to kill if the script dies


class Node:
    def __init__(self, tag, moments=None):
        self.dir = os.path.join(work, tag)
        self.pfs = os.path.join(self.dir, "pfs")
        os.makedirs(self.pfs, exist_ok=True)
        if moments is not None:               # A11: the moments file before the node reads it
            with open(os.path.join(self.pfs, "moments"), "wb") as f:
                f.write(moments)
        env = dict(os.environ, PKERNEL_NODE_ID="1", PKERNEL_PFS_DIR=self.pfs,
                   PKERNEL_GALAXY_PORT=str(port))
        self.log = open(os.path.join(self.dir, "node.log"), "ab")
        self.p = subprocess.Popen([pk], stdin=subprocess.PIPE, stdout=self.log,
                                  stderr=subprocess.STDOUT, env=env)
        LIVE.append(self.p)

    def up(self):
        for _ in range(120):
            try:
                if raw("GET", "/manifesto")[0] == 200:
                    return True
            except OSError:
                pass
            time.sleep(1)
        return False

    def token(self):
        try:
            return open(os.path.join(self.pfs, "galaxy.token")).read().strip()
        except OSError:
            return ""

    def keyhex(self):
        try:
            return open(os.path.join(self.pfs, "ark.key"), "rb").read().hex()
        except OSError:
            return ""

    def stop(self):
        try:
            self.p.stdin.write(b"exit\n")
            self.p.stdin.flush()
            self.p.wait(timeout=30)
        except Exception:
            self.p.kill()
            self.p.wait()
        self.log.close()


def shown(pg, sel):
    try:
        return pg.is_visible(sel)
    except Exception:
        return False


def wait_shown(pg, sel, timeout=15):
    t_end = time.time() + timeout
    while time.time() < t_end:
        if shown(pg, sel):
            return True
        time.sleep(0.1)
    return False


def wait_post(pg, posts, path, timeout=15):
    """the status of the page's POST to path. pg.wait_for_timeout, not time.sleep: the
    sync API hands out the response events only while it is inside a call"""
    t_end = time.time() + timeout
    while time.time() < t_end:
        for p, st in posts:
            if p == path and st is not None:
                return st
        pg.wait_for_timeout(100)
    return None


STEPS = ("#aestep-key", "#aestep-heir", "#aestep-rec")


def only(pg, sel):
    """sel is shown and the other two steps are not"""
    return shown(pg, sel) and not any(shown(pg, s) for s in STEPS if s != sel)


def open_page(browser, tok, reqs, posts, sent=None):
    """sent (audit-217): the POST paths as the page SENDS them (the request event).
    posts has them only once the answer is back: a check that counts posts right
    after a click races the answer (CI 45020275743: nc-key-on-open closed the entry
    before the key POST's answer, A8-later counted 0 and stayed green)"""
    # ARK_DOM_LOCALE (A11): the browser's language, so a person can look at the card
    # in another language (the page picks its words from navigator.languages)
    ctx = browser.new_context(viewport={"width": 411, "height": 800},
                              locale=os.environ.get("ARK_DOM_LOCALE") or None)
    pg = ctx.new_page()
    pg.on("console", lambda m: print("[ark-dom] note console: %s" % m.text[:200], flush=True)
          if m.type in ("error", "warning") else None)
    if sent is not None:
        pg.on("request", lambda rq: sent.append(
            re.sub(r"^https?://[^/]+", "", rq.url).split("?")[0].split("#")[0])
            if rq.method == "POST" else None)

    def on_resp(r):
        rq = r.request
        path = re.sub(r"^https?://[^/]+", "", rq.url).split("?")[0].split("#")[0]
        reqs.append((rq.method, path, rq.headers.get("x-galaxy-token", ""), r.status))
        if rq.method == "POST":
            posts.append((path, r.status))
    pg.on("response", on_resp)
    pg.goto(BASE + "/" + ("#t=" + tok if tok else ""), wait_until="load")
    return ctx, pg


def consent(pg):
    """the first run: the pictures, skip to the consent page, agree, consent only"""
    if not wait_shown(pg, "#introskip", 20):
        return False
    pg.click("#introskip")
    if not wait_shown(pg, "#arkagree", 10):
        return False
    pg.click("#arkagree")
    if not wait_shown(pg, "#arkskip", 10):
        return False
    pg.click("#arkskip")
    return True


REC2 = "二つ目の記録 \n  字下げと行末の空白  \n"
EDIT0 = "書き直した一つ目\n\tタブ "
A10 = ["A10-btn", "A10-name", "A10-list", "A10-new", "A10-view", "A10-vis", "A10-learn", "A10-edit"]


def rec_rows(tok):
    st, b = raw("GET", "/ark/rec.json", b"", tok)
    try:
        return st, json.loads(b.decode("utf-8")).get("records", [])
    except Exception:
        return st, []


def poll(pg, fn, timeout=15):
    """fn() until truthy; pg.wait_for_timeout between tries (events keep flowing)"""
    t_end = time.time() + timeout
    v = fn()
    while not v and time.time() < t_end:
        pg.wait_for_timeout(150)
        v = fn()
    return v


def dom_rows(pg):
    return pg.eval_on_selector_all("#arlist .arrow", "es=>es.map(e=>e.dataset.no)")


def a10(pg, tok):
    """ark-entry.md 7.2 1, 3, 5: the records screen after the first run (node 1 holds
    record 0 = REC_TEXT, self / no, seq 1). Checks fixed before the screen was written:
      A10-btn   the dock has #brec once the backup is written down
      A10-name  the dock's two books do not share a name in any language (#blog is the
                star's log, #brec the person's records; Japanese called both the same)
      A10-list  #brec opens #arkrecs; #arlist has one .arrow per record (data-no)
      A10-new   #arnew + #arnewsave keep a second record byte for byte; the list has 2,
                the newest first (audit-207, added after the screen was written)
      A10-view  a row opens #arview; #arbody is the record's text as written
      A10-vis   #arvis -> public adds exactly one version: vis public, learn still no
      A10-learn #arlearn -> yes adds exactly one version: learn yes, vis still public
      A10-edit  #aredit + #areditsave add one version of the same record: the body is
                the new text byte for byte, vis and learn are kept"""
    btn = wait_shown(pg, "#brec", 15)
    res("A10-btn", btn, "no #brec on the dock")
    if not btn:
        for c in A10[1:]:
            res(c, False, "no #brec")
        return
    same = pg.evaluate("""()=>{ const keep=curLang, bad=[], t=id=>document.getElementById(id).textContent.replace(/^\\S+\\s+/,"").trim();
        for(const l of Object.keys(I18N)){ curLang=l; applyStrings(); if(t("blog")===t("brec")) bad.push(l+":"+t("brec")); }
        curLang=keep; applyStrings(); return bad; }""")
    res("A10-name", same == [], "the same name: %r" % same)
    pg.click("#brec")
    lst = wait_shown(pg, "#arkrecs", 10) and poll(pg, lambda: dom_rows(pg) == ["0"])
    res("A10-list", lst, "rows=%s" % dom_rows(pg))
    pg.fill("#arnew", REC2)
    pg.click("#arnewsave")
    # audit-207: the list is the newest first (7.15). Both orders passed before; a
    # break that dropped the .reverse() stayed green. Added after the screen was written.
    two = poll(pg, lambda: dom_rows(pg) == ["1", "0"])
    st, rr = rec_rows(tok)
    _g, b1 = raw("GET", "/ark/rec/1", b"", tok)
    res("A10-new", two and len(rr) == 2 and b1 == REC2.encode("utf-8"),
        "dom=%s rows=%d same=%s" % (dom_rows(pg), len(rr), b1 == REC2.encode("utf-8")))
    seq0 = rr[0].get("seq", -1) if rr else -1
    pg.click('#arlist .arrow[data-no="0"]')
    view = wait_shown(pg, "#arview", 10) and poll(pg, lambda: (pg.text_content("#arbody") or "") == REC_TEXT)
    res("A10-view", view, "body=%r" % (pg.text_content("#arbody") or "")[:40])

    def row0():
        _s, r = rec_rows(tok)
        return r[0] if r else {}
    if view:
        pg.select_option("#arvis", "public")
    r = poll(pg, lambda: row0().get("vis") == "public" and row0()) or row0()
    res("A10-vis", r.get("vis") == "public" and r.get("learn") == "no" and r.get("seq") == seq0 + 1,
        "row0=%s seq0=%s" % (r, seq0))
    if view:
        pg.select_option("#arlearn", "yes")
    r = poll(pg, lambda: row0().get("learn") == "yes" and row0()) or row0()
    res("A10-learn", r.get("vis") == "public" and r.get("learn") == "yes" and r.get("seq") == seq0 + 2,
        "row0=%s seq0=%s" % (r, seq0))
    if view:
        pg.fill("#aredit", EDIT0)
        pg.click("#areditsave")
    ok = poll(pg, lambda: raw("GET", "/ark/rec/0", b"", tok)[1] == EDIT0.encode("utf-8"))
    r = row0()
    res("A10-edit", bool(ok) and r.get("seq") == seq0 + 3 and r.get("vis") == "public" and r.get("learn") == "yes",
        "same=%s row0=%s seq0=%s" % (bool(ok), r, seq0))


# A11 (#50 3, 2026-12-06; fixed before the checks were first run): the records screen
# with one moment, and the card the owner would post. The moment is made by the test:
# node 1's PKERNEL_PFS_DIR/moments is written before the node starts, in the MU_FILE
# layout of r3_incontext.c (U4 magic "MOM1", U4 n, then R3_FQ_MAX=4 records of
# { U4 seq; U4 t; U1 key; U1 val; U1 has_val; U1 rsv }, little endian, 56 bytes) with
# n = 1: key MO_KEY, the value MO_VAL kept at the moment (has_val 1, M10), at MO_AT.
# The words come from the node (GET /ark/moments.json), not from this file.
#   A11-row   moments.json has exactly that moment (a key and a value word, at MO_AT);
#             #molist has exactly one .morow, its text is the page's sentence with
#             that key, that value and a date, and it has the "make a card" button
#   A11-card  the button gives a download that is a PNG of 1080 x 1080; decoded by
#             the browser: the corner is the card's background (#0b0d14), the body
#             band (y 100..940) has at least 1500 pixels of the text's light colour
#             in at least 2 lines (runs of pixel rows with such pixels), the foot band
#             (y 960..1010) has at least 200 pixels that are not background.
#             The PNG is kept (ARK_DOM_CARD = a path) so a person can look at it.
MO_KEY, MO_VAL, MO_AT = 2, 5, 1764500000
MO_FILE = (struct.pack("<II", 0x4D4F4D31, 1) + struct.pack("<IIBBBx", 1, MO_AT, MO_KEY, MO_VAL, 1)
           + b"\0" * 36)
A11 = ["A11-row", "A11-card", "A11-wrap"]
CARD_PIX = """async (b64) => {
  const im = new Image();
  await new Promise((ok, no) => { im.onload = ok; im.onerror = no; im.src = "data:image/png;base64," + b64; });
  const c = document.createElement("canvas"); c.width = im.width; c.height = im.height;
  const g = c.getContext("2d"); g.drawImage(im, 0, 0);
  const d = g.getImageData(0, 0, c.width, c.height).data, W = c.width;
  const px = (x, y) => { const i = (y * W + x) * 4; return [d[i], d[i + 1], d[i + 2]]; };
  const bg = px(4, 4);
  const isbg = p => Math.abs(p[0] - 11) + Math.abs(p[1] - 13) + Math.abs(p[2] - 20) <= 6;
  let body = 0, foot = 0, lines = 0, prev = false;      // lines: runs of rows with text
  for (let y = 100; y < 940; y++) {
    let n = 0;
    for (let x = 0; x < W; x++) { const p = px(x, y); if (p[0] > 150 && p[1] > 160 && p[2] > 180) n++; }
    body += n; if (n && !prev) lines++; prev = n > 0;
  }
  for (let y = 960; y < 1010; y++) for (let x = 0; x < W; x++) if (!isbg(px(x, y))) foot++;
  return { w: im.width, h: im.height, bg: bg, bgok: isbg(bg), body: body, lines: lines, foot: foot };
}"""


def a11(pg, tok, browser):
    st, b = raw("GET", "/ark/moments.json", b"", tok)
    try:
        ms = json.loads(b.decode("utf-8")).get("moments", [])
    except Exception:
        ms = []
    m = ms[0] if len(ms) == 1 else {}
    k, v = m.get("key", ""), m.get("value", "")
    js_ok = st == 200 and len(ms) == 1 and k != "" and v != "" and m.get("at") == MO_AT
    # the records screen is open on the list after A10-edit's version: back to the list
    if shown(pg, "#arback"):
        pg.click("#arback")
    rows = poll(pg, lambda: pg.eval_on_selector_all(
        "#molist .morow", "es=>es.map(e=>[(e.querySelector('span')||{}).textContent||'', !!e.querySelector('button')])")
        if shown(pg, "#molist") else None) or []
    want = pg.evaluate("(m)=>moText(m)", m) if m else None
    row_ok = (js_ok and len(rows) == 1 and rows[0][1] and rows[0][0] == want
              and k in rows[0][0] and v in rows[0][0])
    res("A11-row", row_ok, "json=%s %r rows=%r want=%r" % (st, ms, rows, want))
    if not (len(rows) == 1 and rows[0][1]):
        res("A11-card", False, "no card button")
        res("A11-wrap", False, "no card button")
        return
    with pg.expect_download(timeout=15000) as dl:
        pg.click("#molist .morow button")
    path = os.path.join(work, "card.png")
    dl.value.save_as(path)
    data = open(path, "rb").read()
    out = os.environ.get("ARK_DOM_CARD")
    if out:
        open(out, "wb").write(data)
    sig = data[:8] == b"\x89PNG\r\n\x1a\n" and data[12:16] == b"IHDR"
    w, h = struct.unpack(">II", data[16:24]) if sig else (0, 0)
    pix = {}
    if sig:
        ctx2 = browser.new_context()
        p2 = ctx2.new_page()
        pix = p2.evaluate(CARD_PIX, base64.b64encode(data).decode())
        ctx2.close()
    ok = (sig and (w, h) == (1080, 1080) and pix.get("w") == 1080 and pix.get("bgok")
          and pix.get("body", 0) >= 1500 and pix.get("lines", 0) >= 2 and pix.get("foot", 0) >= 200)
    print("[ark-dom] note card: %d bytes %dx%d pix=%s" % (len(data), w, h, pix), flush=True)
    res("A11-card", ok, "png=%s %dx%d pix=%s" % (sig, w, h, pix))
    a11_wrap(pg, m)


# A11-wrap (CARD-WRAP, 2026-12-07; written before the fix: the first cards, looked at
# with Read, wrapped one char at a time, "、" and "," began lines, "2025" and "device"
# were cut across lines). The card is drawn again for ja and for en (curLang set for
# the call, then put back) with fillText recorded. The sentence's lines (every fillText
# but the foot) must: lose no character (whitespace aside), not begin with a closing
# mark, not end with an opening mark, not cut a run of Latin letters or digits across
# two lines, and each fit 920 px (the card's 1080 less 2 x 80). At least 2 lines.
WRAP_JS = """([m, lang]) => {
  const saved = curLang; curLang = lang;
  const rec = [], P = CanvasRenderingContext2D.prototype, orig = P.fillText;
  P.fillText = function (t, x, y) { rec.push([String(t), this.measureText(String(t)).width, this.canvas.width]); return orig.apply(this, arguments); };
  let want = "", foot = "";
  try { want = moText(m); foot = S("mo_card_foot"); moCard(m); }
  finally { P.fillText = orig; curLang = saved; }
  return { want: want, foot: foot, rec: rec };
}"""
NOSTART = set("、。，．,.)）」』”’!?！？:;：；")
NOEND = set("(（「『“‘")


def wrap_faults(r):
    body = [x for x in r.get("rec", []) if x[0] != r.get("foot")]
    lines = [x[0] for x in body]
    bad = []
    if len(lines) < 2:
        bad.append("lines=%d" % len(lines))
    want = r.get("want", "")
    if re.sub(r"\s", "", "".join(lines)) != re.sub(r"\s", "", want):
        bad.append("lost: %r vs %r" % ("".join(lines), want))
    # where each line sits in the sentence: a line break is a cut only where the
    # sentence has no whitespace between the two lines (first form of this check
    # looked at the trimmed lines and called "on|another" a cut)
    at = 0
    for i, l in enumerate(lines):
        s = l.strip()
        while at < len(want) and want[at].isspace():
            at += 1
        if not want.startswith(s, at):
            bad.append("line %d not at %d" % (i, at))
            break
        at += len(s)
        if i > 0 and s and s[0] in NOSTART:
            bad.append("line %d begins %r" % (i, s[:6]))
        if i < len(lines) - 1 and s and s[-1] in NOEND:
            bad.append("line %d ends %r" % (i, s[-6:]))
        if i < len(lines) - 1 and at < len(want) and not want[at].isspace():
            if s and re.match(r"[A-Za-z0-9]", s[-1]) and re.match(r"[A-Za-z0-9]", want[at]):
                bad.append("cut %r|%r" % (s[-6:], want[at:at + 6]))
    for t, wd, cw in body:
        if wd > cw - 160 + 0.5:
            bad.append("wide %d %r" % (wd, t[:8]))
    return lines, bad


def a11_wrap(pg, m):
    if not m:
        res("A11-wrap", False, "no moment")
        return
    why = []
    for lang in ("ja", "en"):
        r = pg.evaluate(WRAP_JS, [m, lang])
        lines, bad = wrap_faults(r)
        print("[ark-dom] note wrap %s: %r" % (lang, lines), flush=True)
        if bad:
            why.append("%s: %s" % (lang, "; ".join(bad)))
    res("A11-wrap", not why, " / ".join(why))


# A12 (ark-handover.md 4d, the page; 2026-12-17, written before the screen): the records
# screen says who carries on the records and where the shares of the heir key are kept, and
# the choice can be changed or cancelled there (the entry step says "you can change it
# later"; until now there was no place to). Node 1, after A11 (HEIR was typed at the entry,
# nothing is deposited: one node alone):
#   A12-now     #arheir names HEIR by its first 8 hex and says the shares are not deposited
#   A12-bad     "zz" + #arheirset: an error in #arerr, GET /ark/heir still HEIR
#   A12-change  HEIR2 + #arheirset: GET /ark/heir is HEIR2, #arheir names it
#   A12-dep     a reply with a deposit (n 3, k 2, alive 1, checked) is shown as the page's
#               sentence with the three numbers and the day; stale 1 says "deposit again".
#               (the reply is put in by the test: 3 custodians need a relay; the node's own
#               numbers are run_ark_recheck.sh Q5)
#   A12-clear   #arheirclear + yes: GET /ark/heir is null, #arheir says nobody is chosen
# Node 2 (the heir was skipped):
#   A12-none    #arheir says nobody is chosen
HEIR2 = "12" * 32
A12 = ["A12-now", "A12-bad", "A12-change", "A12-dep", "A12-clear"]
DEP = {"n": 3, "k": 2, "epoch": 2, "alive": 1, "stale": 0, "checked": 1766000000}


def a12(pg, tok):
    def txt():
        return pg.text_content("#arheir") or ""

    def api():
        return raw("GET", "/ark/heir", b"", tok)[1]
    if shown(pg, "#arback"):
        pg.click("#arback")
    now = poll(pg, lambda: shown(pg, "#arheir") and HEIR[:8] in txt())
    if not now:
        for c in A12:
            res(c, False, "no heir line: %r" % (txt() if shown(pg, "#arheir") else "no #arheir"))
        return
    res("A12-now", pg.evaluate("S('hr_nodep')") in txt(), "text=%r" % txt())
    pg.fill("#arheirin", "zz")
    pg.click("#arheirset")
    err = poll(pg, lambda: (pg.text_content("#arerr") or "").strip() != "", 5)
    res("A12-bad", bool(err) and ('"heir":"%s"' % HEIR).encode() in api(), "err=%r" % err)
    pg.fill("#arheirin", HEIR2)
    pg.click("#arheirset")
    ch = poll(pg, lambda: HEIR2[:8] in txt())
    res("A12-change", bool(ch) and ('"heir":"%s"' % HEIR2).encode() in api(), "text=%r api=%r" % (txt(), api()[:90]))

    a13(pg, tok)
    a14(pg)

    def mock(route):
        if route.request.method != "GET":
            route.continue_()
            return
        route.fulfill(status=200, content_type="application/json",
                      body=json.dumps({"heir": HEIR2, "deposit": DEP}))
    pg.route("**/ark/heir", mock)
    pg.evaluate("hrLoad()")
    day = pg.evaluate("new Date(1766000000*1000).toLocaleDateString(curLang)")
    got = poll(pg, lambda: day in txt())
    want = pg.evaluate("(d)=>S('hr_dep').split('{n}').join(d.n).split('{k}').join(d.k).split('{a}').join(d.alive)", DEP)
    stale = pg.evaluate("(a)=>hrText({heir:a[0],deposit:Object.assign({},a[1],{stale:1})})", [HEIR2, DEP])
    res("A12-dep", bool(got) and want in txt() and "3" in want and "2" in want and "1" in want
        and pg.evaluate("S('hr_stale')") in stale and want not in stale,
        "text=%r want=%r stale=%r" % (txt(), want, stale))
    pg.unroute("**/ark/heir")
    pg.once("dialog", lambda d: d.accept())
    pg.click("#arheirclear")
    cl = poll(pg, lambda: txt() == pg.evaluate("S('hr_none')"))
    res("A12-clear", bool(cl) and b'"heir":null' in api(), "text=%r api=%r" % (txt(), api()[:90]))


# A13 (ark-handover.md 4e, the page; 2026-12-17, written before the screen): the person
# picks the devices that keep the shares. Node 1 inside A12, HEIR2 chosen:
#   A13-alone  the node's own GET /ark/heir/peers (it is alone): #argivet says there are
#              not enough devices, no box and no button
#   A13-list   (the reply is put in by the test) 1 3 4 7 alive and 9 pinned but not alive:
#              four boxes 1 3 4 7, NONE ticked (the person picks), the own number is said
#   A13-few    two ticked + the button: an error in #arerr, no POST
#   A13-post   1 3 4 ticked + yes: ONE POST /ark/heir/deposit, its body is "1 3 4"
#   A13-state  the request then says noanswer at 3: the page names device 3, the ticks stay
# Node 2 (nobody is chosen): A13-none  #argive is not shown
A13 = ["A13-alone", "A13-list", "A13-few", "A13-post", "A13-state"]


def a13(pg, tok):
    if not pg.evaluate("!!document.getElementById('argive')"):
        for c in A13:
            res(c, False, "no #argive")
        return

    def txt(s="#argivet"):
        return pg.text_content(s) or ""

    def boxes():
        return pg.evaluate("[...document.querySelectorAll('#argivelist input')].map(e=>[e.value,e.checked])")
    al = poll(pg, lambda: shown(pg, "#argive") and txt() == pg.evaluate("S('gv_alone')"))
    res("A13-alone", bool(al) and boxes() == [] and not shown(pg, "#argiveset"), "text=%r boxes=%r" % (txt(), boxes()))
    st = {"state": "idle", "at": 0}
    sent = []

    def peers(route):
        rows = [{"node": n, "alive": int(n != 9), "pinned": int(n in (4, 9))} for n in (1, 3, 4, 7, 9)]
        route.fulfill(status=200, content_type="application/json",
                      body=json.dumps({"me": 2, "state": st["state"], "at": st["at"], "peers": rows}))

    def give(route):
        sent.append(route.request.post_data)
        st.update(state="noanswer", at=3)
        route.fulfill(status=200, content_type="text/plain", body="ok")
    pg.route("**/ark/heir/peers", peers)
    pg.route("**/ark/heir/deposit", give)
    pg.evaluate("hrLoad()")
    poll(pg, lambda: len(boxes()) > 0)
    res("A13-list", boxes() == [["1", False], ["3", False], ["4", False], ["7", False]]
        and txt() == pg.evaluate("S('gv_t').split('{me}').join('2')") and "2" in txt(), "boxes=%r text=%r" % (boxes(), txt()))
    for v in ("1", "3"):
        if shown(pg, "#argivelist input[value='%s']" % v):
            pg.set_checked("#argivelist input[value='%s']" % v, True)
    pg.evaluate("document.getElementById('arerr').textContent=''")
    if shown(pg, "#argiveset"):
        pg.click("#argiveset")
    err = poll(pg, lambda: txt("#arerr") == pg.evaluate("S('gv_pick')"), 5)
    res("A13-few", bool(err) and not sent, "err=%r sent=%r" % (txt("#arerr"), sent))
    if shown(pg, "#argivelist input[value='4']"):
        pg.set_checked("#argivelist input[value='4']", True)
        pg.once("dialog", lambda d: d.accept())
        pg.click("#argiveset")
    poll(pg, lambda: len(sent) > 0)
    want = pg.evaluate("S('gv_noanswer').split('{d}').join('3')")
    sd = poll(pg, lambda: want in txt("#argivest"))
    res("A13-post", sent == ["1 3 4"], "sent=%r" % sent)
    res("A13-state", bool(sd) and boxes() == [["1", True], ["3", True], ["4", True], ["7", False]],
        "state=%r want=%r boxes=%r" % (txt("#argivest"), want, boxes()))
    pg.unroute("**/ark/heir/peers")
    pg.unroute("**/ark/heir/deposit")


# A14 (2026-12-23, written before the screen): the person's own names for the devices
# whose key is known. The replies are put in by the test (the live ones: run_ark_name.sh).
#   A14-label    3 is named: its line has the number AND the name; 1 has the number only;
#                a name that is HTML stays text (no element, no script)
#   A14-ask      only the pinned 3 and 4 have a name button; it opens with the name of
#                now, and what is typed goes out as ONE POST /ark/peer/name "4 <name>"
#   A14-confirm  the question before the deposit says the name next to the number
#   A14-state    "did not answer" says the name too
#   A14-heir     the heir line: the head of the key AND the name
A14 = ["A14-label", "A14-ask", "A14-confirm", "A14-state", "A14-heir"]


def a14(pg):
    html = "<img src=x onerror=window.__nm=1>"
    names = {3: "母のスマホ", 4: html}
    st = {"state": "idle", "at": 0}
    sent, said = [], []

    def peers(route):
        rows = [dict({"node": n, "alive": 1, "pinned": int(n in (3, 4))}, **({"name": names[n]} if n in names else {}))
                for n in (1, 3, 4)]
        route.fulfill(status=200, content_type="application/json",
                      body=json.dumps({"me": 2, "state": st["state"], "at": st["at"], "peers": rows}))

    def name(route):
        b = route.request.post_data
        sent.append(b)
        names[int(b.split(" ")[0])] = b.split(" ", 1)[1]
        route.fulfill(status=200, content_type="text/plain", body="ok")

    def give(route):
        st.update(state="noanswer", at=3)
        route.fulfill(status=200, content_type="text/plain", body="ok")

    def dev(n, nm=""):
        return pg.evaluate("a=>S('gv_dev').split('{d}').join(a[0]+(a[1]&&String(S('gv_nm')).split('{n}').join(a[1])))", [str(n), nm])

    def line(n):
        return pg.evaluate("n=>{const i=document.querySelector('#argivelist input[value=\"'+n+'\"]');return i?i.closest('label').textContent:''}", str(n))

    def on_dialog(d):
        said.append((d.type, d.message, d.default_value))
        d.accept("はは") if d.type == "prompt" else d.accept()
    pg.route("**/ark/heir/peers", peers)
    pg.route("**/ark/peer/name", name)
    pg.route("**/ark/heir/deposit", give)
    pg.on("dialog", on_dialog)
    pg.evaluate("hrLoad()")
    poll(pg, lambda: "母のスマホ" in line(3), 5)
    pg.wait_for_timeout(300)
    bad = pg.evaluate("document.querySelectorAll('#argivelist img').length+(window.__nm||0)")
    res("A14-label", line(1) == dev(1) and line(3) == dev(3, "母のスマホ") and line(4) == dev(4, html)
        and "3" in line(3) and bad == 0, "lines=%r elements=%r" % ([line(n) for n in (1, 3, 4)], bad))
    btn = pg.evaluate("[...document.querySelectorAll('#argivelist button')].map(b=>b.dataset.node)")
    if btn == ["3", "4"]:
        pg.click("#argivelist button[data-node='4']")
        poll(pg, lambda: "はは" in line(4), 5)
    res("A14-ask", btn == ["3", "4"] and sent == ["4 はは"] and said[:1] and said[0][0] == "prompt"
        and said[0][2] == html and line(4) == dev(4, "はは"), "buttons=%r sent=%r said=%r line=%r" % (btn, sent, said, line(4)))
    del said[:]
    for v in ("1", "3", "4"):
        if shown(pg, "#argivelist input[value='%s']" % v):
            pg.set_checked("#argivelist input[value='%s']" % v, True)
    if shown(pg, "#argiveset"):
        pg.click("#argiveset")
    poll(pg, lambda: pg.text_content("#argivest") != "", 5)
    q = said[0][1] if said else ""
    res("A14-confirm", dev(1) in q and dev(3, "母のスマホ") in q, "said=%r" % said)
    want = pg.evaluate("a=>S('gv_noanswer').split('{d}').join('3'+S('gv_nm').split('{n}').join(a))", "母のスマホ")
    res("A14-state", want == pg.text_content("#argivest") and "母のスマホ" in want, "state=%r want=%r" % (pg.text_content("#argivest"), want))
    h = pg.evaluate("a=>hrText({heir:a[0],name:a[1],deposit:null})", [HEIR2, "母のスマホ"])
    h0 = pg.evaluate("a=>hrText({heir:a,deposit:null})", HEIR2)
    res("A14-heir", HEIR2[:8] in h and "母のスマホ" in h and HEIR2[:8] in h0 and "undefined" not in h0, "%r %r" % (h, h0))
    pg.remove_listener("dialog", on_dialog)
    for u in ("**/ark/heir/peers", "**/ark/peer/name", "**/ark/heir/deposit"):
        pg.unroute(u)


GUARDED_PREFIX =("/self.json", "/profile", "/console.txt", "/log.txt", "/ark/", "/teach", "/ask", "/events")


def main():
    exe = os.environ.get("PK_CHROMIUM") or None
    with sync_playwright() as p:
        browser = p.chromium.launch(executable_path=exe) if exe else p.chromium.launch()

        # ---- node 1: the whole first run ----
        n = Node("n1", MO_FILE)
        if not n.up():
            res("A8-up", False, "galaxy did not answer")
            n.stop(); browser.close(); return
        tok = n.token()
        reqs, posts, sent = [], [], []
        ctx, pg = open_page(browser, tok, reqs, posts, sent)
        time.sleep(1.0)
        url = pg.evaluate("location.href")
        ss = pg.evaluate("sessionStorage.getItem('gxt')")
        res("A8-url", ("t=" not in url) and ss == tok, "url=%s ss=%s" % (url[-80:], (ss or "")[:8]))

        ok = consent(pg)
        key_only = ok and wait_shown(pg, "#aestep-key", 15) and only(pg, "#aestep-key")
        key_txt = ""
        if key_only:
            # A8-ask (added 2026-11-21 after the first form: the key is fetched only
            # on "show the key"): the step is open, no key POST yet, no key in the DOM
            pg.wait_for_timeout(1500)
            pre = (pg.text_content("#aekey") or "").strip()
            nb = len([1 for pth in sent if pth == "/ark/key/backup"])   # sent, not answered (audit-217)
            res("A8-ask", shown(pg, "#aekeyshow") and nb == 0 and not re.search(r"[0-9a-f]{64}", pre),
                "show=%s backup-posts=%d key=%r" % (shown(pg, "#aekeyshow"), nb, pre[:12]))
            if shown(pg, "#aekeyshow"):
                pg.click("#aekeyshow")
        else:
            res("A8-ask", False, "the key step did not open")
        if key_only:
            t_end = time.time() + 10
            while time.time() < t_end:
                key_txt = (pg.text_content("#aekey") or "").strip()
                if re.fullmatch(r"[0-9a-f]{64}", key_txt):
                    break
                time.sleep(0.1)
        o1 = key_only
        if key_only:
            pg.click("#aekeydone")
        heir_only = key_only and wait_shown(pg, "#aestep-heir", 10) and only(pg, "#aestep-heir")
        left = pg.evaluate("(document.getElementById('aekey')||{}).textContent||''") if heir_only else "?"
        res("A8-clear", heir_only and not re.search(r"[0-9a-f]{64}", left),
            "heir=%s key still in the DOM=%r" % (heir_only, left[:12]))
        if heir_only:
            pg.fill("#aeheir", HEIR)
            pg.click("#aeheirsave")
        rec_only = heir_only and wait_shown(pg, "#aestep-rec", 10) and only(pg, "#aestep-rec")
        if rec_only:
            pg.fill("#aerectext", REC_TEXT)
            pg.click("#aerecsave")
            wait_post(pg, posts, "/ark/rec")
        closed = False
        t_end = time.time() + 10
        while rec_only and time.time() < t_end:
            if not pg.evaluate("!!(document.getElementById('arkentry')&&document.getElementById('arkentry').classList.contains('open'))"):
                closed = True
                break
            time.sleep(0.1)
        seq = [pth for pth, st in posts]
        want = ["/profile", "/ark/key/backup", "/ark/key/backup/done", "/ark/heir", "/ark/rec"]
        res("A8-order", o1 and heir_only and rec_only and seq == want,
            "consent=%s key=%s heir=%s rec=%s posts=%s" % (ok, o1, heir_only, rec_only, seq))

        kfile = n.keyhex()
        again, _b = raw("POST", "/ark/key/backup", b"", tok)
        res("A8-key", key_txt != "" and key_txt == kfile and again == 410,
            "shown=%s file=%s again=%s" % (key_txt[:8], kfile[:8], again))

        guarded = [r for r in reqs if r[1].startswith(GUARDED_PREFIX)]
        bad = [r for r in guarded if r[2] != tok or r[3] == 401]
        res("A8-header", len(guarded) >= 5 and not bad,
            "guarded=%d bad=%s" % (len(guarded), [(m, pth, st) for m, pth, _t, st in bad][:6]))

        hs, hb = raw("GET", "/ark/heir", b"", tok)
        res("A8-heir", hs == 200 and ('"heir":"%s"' % HEIR).encode() in hb, "st=%s %r" % (hs, hb[:90]))

        ls, lb = raw("GET", "/ark/rec.json", b"", tok)
        nos = [int(x) for x in re.findall(rb'"no":(\d+)', lb)]
        back = b""
        if len(nos) == 1:
            _g, back = raw("GET", "/ark/rec/%d" % nos[0], b"", tok)
        want_b = REC_TEXT.encode("utf-8")
        res("A8-rec", ls == 200 and len(nos) == 1 and back == want_b,
            "list=%s nos=%s sha back=%s want=%s" % (ls, nos, hashlib.sha256(back).hexdigest()[:8],
                                                   hashlib.sha256(want_b).hexdigest()[:8]))

        pg.goto(BASE + "/", wait_until="load")
        time.sleep(2.0)
        intro_open = pg.evaluate("document.getElementById('intro').classList.contains('open')")
        ent_open = pg.evaluate("!!(document.getElementById('arkentry')&&document.getElementById('arkentry').classList.contains('open'))")
        n401 = len([r for r in reqs if r[3] == 401 and r[1] != "/favicon.ico"])  # 7.7: the browser's own
        res("A8-done", closed and not intro_open and not ent_open and n401 == 0,
            "closed=%s intro=%s entry=%s 401s=%d" % (closed, intro_open, ent_open, n401))
        a10(pg, tok)
        a11(pg, tok, browser)
        a12(pg, tok)
        ctx.close()
        n.stop()

        # ---- node 2: reload after the key was shown, then skip the heir ----
        n = Node("n2")
        if not n.up():
            res("A8-up2", False, "galaxy did not answer")
            n.stop(); browser.close(); return
        tok = n.token()
        reqs, posts, sent = [], [], []
        ctx, pg = open_page(browser, tok, reqs, posts, sent)
        ok = consent(pg)
        # A8-later (added with A8-ask): "later" closes the entry without fetching the
        # key; a reload opens the key step again
        kl = ok and wait_shown(pg, "#aestep-key", 15) and wait_shown(pg, "#aekeylater", 5)
        if kl and shown(pg, "#aekeylater"):
            pg.click("#aekeylater")
        closed_l = False
        t_end = time.time() + 10
        while kl and time.time() < t_end:
            if not pg.evaluate("document.getElementById('arkentry').classList.contains('open')"):
                closed_l = True
                break
            pg.wait_for_timeout(100)
        # count what was SENT, after the same 1.5 s A8-ask waits (audit-217: counting
        # the answers right after the close raced a key POST still in flight)
        if kl:
            pg.wait_for_timeout(1500)
        nb_l = len([1 for pth in sent if pth == "/ark/key/backup"])
        pg.goto(BASE + "/", wait_until="load")
        back_l = wait_shown(pg, "#aestep-key", 15) and wait_shown(pg, "#aekeyshow", 5)
        res("A8-later", bool(closed_l) and nb_l == 0 and back_l,
            "later=%s closed=%s backup-posts=%d again=%s" % (kl, closed_l, nb_l, back_l))
        ks = wait_shown(pg, "#aestep-key", 15)
        if ks and shown(pg, "#aekeyshow"):
            pg.click("#aekeyshow")
        kp = wait_post(pg, posts, "/ark/key/backup") if ks else None
        k1 = bool(ks) and kp == 200
        print("[ark-dom] note n2 before reload: consent=%s keystep=%s backup=%s posts=%s"
              % (ok, ks, kp, posts), flush=True)
        pg.goto(BASE + "/", wait_until="load")          # the pass is in sessionStorage now
        k2 = wait_shown(pg, "#aestep-key", 15) and only(pg, "#aestep-key")
        st_rj, _b = raw("GET", "/ark/rec.json", b"", tok)
        print("[ark-dom] note n2 after reload: entry=%r steps=%r rec.json=%s url=%s" % (
            pg.evaluate("document.getElementById('arkentry').className"),
            pg.evaluate("[...document.querySelectorAll('#arkentry .aestep')].map(e=>e.id+':'+e.className)"),
            st_rj, pg.evaluate("location.href")), flush=True)
        if k2 and wait_shown(pg, "#aekeyshow", 5):
            pg.click("#aekeyshow")
        gone = k2 and wait_shown(pg, "#aekeygone", 10)
        txt2 = (pg.text_content("#aekey") or "").strip() if k2 else ""
        intro2 = pg.evaluate("document.getElementById('intro').classList.contains('open')")
        if k2:
            pg.click("#aekeydone")
        h2 = k2 and wait_shown(pg, "#aestep-heir", 10) and only(pg, "#aestep-heir")
        res("A8-resume", k1 and k2 and gone and not re.search(r"[0-9a-f]{64}", txt2) and not intro2 and h2,
            "first=%s again=%s gone=%s keytext=%r intro=%s heir=%s" % (k1, k2, gone, txt2[:16], intro2, h2))
        if h2:
            pg.click("#aeheirskip")
        r2 = h2 and wait_shown(pg, "#aestep-rec", 10) and only(pg, "#aestep-rec")
        if r2:
            pg.fill("#aerectext", "skip the heir")
            pg.click("#aerecsave")
            wait_post(pg, posts, "/ark/rec")
        hs, hb = raw("GET", "/ark/heir", b"", tok)
        ls, lb = raw("GET", "/ark/rec.json", b"", tok)
        nheir = [pth for pth, _st in posts if pth == "/ark/heir"]
        res("A8-skip", r2 and hs == 200 and b'"heir":null' in hb and len(re.findall(rb'"no":', lb)) == 1
            and not nheir, "rec=%s heir=%r list=%r heirposts=%d" % (r2, hb[:40], lb[:60], len(nheir)))
        if wait_shown(pg, "#brec", 10):
            pg.click("#brec")
        none = wait_shown(pg, "#arrecs", 1) or poll(pg, lambda: shown(pg, "#arheir")
                                                    and (pg.text_content("#arheir") or "") == pg.evaluate("S('hr_none')"))
        res("A12-none", bool(none), "text=%r" % ((pg.text_content("#arheir") or "") if shown(pg, "#arheir") else "no #arheir"))
        res("A13-none", bool(none) and pg.evaluate("!!document.getElementById('argive')") and not shown(pg, "#argive"))
        ctx.close()
        n.stop()
        browser.close()


try:
    main()
except Exception as e:                    # a click that cannot happen is a red, not a crash
    import traceback
    ln = [f.lineno for f in traceback.extract_tb(e.__traceback__) if f.filename.endswith("ark_entry_dom.py")]
    print("[ark-dom] note exception at line %s: %s" % (ln[-1] if ln else "?", str(e).splitlines()[0][:200]), flush=True)
finally:                                  # never leave a node on the port (the next arm
    for p in LIVE:                        # would talk to it with its own pass: 401s)
        if p.poll() is None:
            p.kill()
            p.wait()
ALLC = ["A8-url", "A8-ask", "A8-order", "A8-key", "A8-clear", "A8-header", "A8-heir", "A8-rec", "A8-done",
        "A8-later", "A8-resume", "A8-skip"] + A10 + A11 + A12 + A13 + A14 + ["A12-none", "A13-none"]
for c in ALLC:                            # a check the run never reached is a red
    if c not in RESULTS:
        res(c, False, "not reached")
if all(RESULTS.get(c) for c in ALLC):
    print("[ark-dom] ALL PASS")
    sys.exit(0)
print("[ark-dom] RED: %s" % " ".join(c for c in ALLC if not RESULTS.get(c)))
sys.exit(1)
