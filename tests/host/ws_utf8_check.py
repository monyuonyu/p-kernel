#!/usr/bin/env python3
"""ws_utf8_check.py <galaxy.c> <workdir> [cflags...]: ws_strn(), the function that puts
the baby's bytes into a JSON string for the page, cut out of galaxy.c as it is and
held against Python's strict UTF-8 (tests/host/run_ws_utf8.sh, audit-307).

  U1  every case gives valid UTF-8 and valid JSON; a valid text reads back the same,
      a broken one keeps every whole character of it (~225,000 cases: all 1- and 2-byte
      strings, the 3- and 4-byte heads, random bytes, texts cut at any byte)
A payload longer than the stage (2048) is not asked about: the page's frame would
lose its end too, and the chat sends a few bytes at a time."""
import json, random, re, subprocess, sys

src = open(sys.argv[1], encoding="utf-8").read()
w = sys.argv[2]
a = src.index("#define WS_STAGE_MAX")
b = src.index("/* frame the staged payload")
u = src.index("static INT gx_utf8_len(")            # the character's length, defined above it
u = src[u:src.index("\n}\n", u) + 3]
open(w + "/utf.c", "w", encoding="utf-8").write("""#include <stdio.h>
#include <string.h>
typedef int INT; typedef unsigned int UW;
""" + u + src[a:b] + """
int main(void) {
    static char b[70000]; unsigned char h[4]; (void)ws_dec;
    while (fread(h, 1, 4, stdin) == 4) {
        INT n = h[0] | h[1] << 8 | h[2] << 16; char *p = b + sizeof b - n;   /* a read past n is out of b */
        if ((INT)fread(p, 1, n, stdin) != n) return 2;
        ws_reset(); if (ws_strn(p, n, 0) != n) return 3;
        h[0] = gx_ws_stagen & 255; h[1] = gx_ws_stagen >> 8; h[2] = h[3] = 0;
        fwrite(h, 1, 4, stdout); fwrite(gx_ws_stage, 1, gx_ws_stagen, stdout);
    }
    return 0;
}
""")
subprocess.run(["gcc", "-g", "-O1", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                *sys.argv[3:], "-o", w + "/utf", w + "/utf.c"], check=True)


def run(cs):
    inp = b"".join(len(c).to_bytes(4, "little") + c for c in cs)
    out = subprocess.run([w + "/utf"], input=inp, stdout=subprocess.PIPE, check=True).stdout
    r, k = [], 0
    for _ in cs:
        n = int.from_bytes(out[k:k + 4], "little")
        r.append(out[k + 4:k + 4 + n])
        k += 4 + n
    return r


cases = [bytes([x]) for x in range(256)]
cases += [bytes([x, y]) for x in range(128, 256) for y in range(256)]
cases += [bytes([x, y, 0x80]) for x in range(0xE0, 0x100) for y in range(256)]
cases += [bytes([x, y, 0x80, 0xBF]) for x in range(0xF0, 0x100) for y in range(256)]
R = random.Random(307)
JA = "こんにちは。電卓を開いて😀「はい」\\\"\n\tÅé한국어"
for _ in range(60000):
    n = R.randrange(1, 90)
    cases.append(bytes(R.randrange(256) for _ in range(n)))
    t = "".join(R.choice(JA) for _ in range(n)).encode()
    cases.append(t)
    cases.append(t[R.randrange(len(t)):][:R.randrange(1, 200)])

bad = 0
for c, o in zip(cases, run(cases)):
    try:
        got = json.loads('"' + o.decode("utf-8") + '"')
    except ValueError as e:
        bad += 1
        if bad <= 3:
            print("[ws-utf8] note", c[:20].hex(), e)
        continue
    try:
        t = c.decode("utf-8")
    except UnicodeDecodeError:
        t = c.decode("utf-8", "replace").replace("\ufffd", "")
        got = got.replace("\ufffd", "")
    if got != re.sub(r"[\x00-\x08\x0b\x0c\x0e-\x1f]", " ", t):
        bad += 1
        if bad <= 3:
            print("[ws-utf8] note", c[:20].hex(), "reads back", repr(got[:30]))
print("[ws-utf8] U1 %s (%d cases, %d wrong)" % ("FAIL" if bad else "PASS", len(cases), bad))
sys.exit(1 if bad else 0)
