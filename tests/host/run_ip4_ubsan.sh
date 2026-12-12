#!/bin/bash
# tests/host/run_ip4_ubsan.sh — SWIM-IP4-UB: IP4() (arch/common/include/netstack.h)
# and SYS_IP4() (userland/x86/plibc.h) must not shift into the sign bit of an
# int. (UB)(d)<<24 promotes to int, and for d >= 128 that is undefined
# (C11 6.5.7p4); swim.c sends to IP4(255,255,255,255), and UBSan with
# -fno-sanitize-recover stopped a node at start (audit-281, /build/a281/e1b.txt).
# The macro lines are taken from the real headers (no kernel.h needed), built
# with -O1 -fsanitize=undefined -fno-sanitize-recover=all, and run on every
# d (0..255) with a, b, c from volatile values: exit 0 and every value equal
# to the unsigned reference d<<24|c<<16|b<<8|a.
# Output: "[ip4-ubsan] ALL PASS" (exit 0) or RED (1).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
CC="${CC:-cc}"
W="$(mktemp -d /tmp/ip4ubsan.XXXXXX)"
trap 'rm -rf "$W"' EXIT
python3 - "$ROOT" "$W/ip4.h" <<'EOF' || { echo "[ip4-ubsan] RED (the macros are not where they were)"; exit 1; }
import re, sys
root, out = sys.argv[1], sys.argv[2]
def grab(path, name):
    s = open(path).read()
    m = re.search(r"^#define %s\(a,b,c,d\)(?:[^\n]*\\\n)*[^\n]*$" % name, s, re.M)
    assert m, name
    return m.group(0)
open(out, "w").write("typedef unsigned char UB;\ntypedef unsigned int UW;\n"
    + grab(root + "/arch/common/include/netstack.h", "IP4") + "\n"
    + grab(root + "/userland/x86/plibc.h", "SYS_IP4") + "\n")
EOF
cat > "$W/t.c" <<'EOF'
#include <stdio.h>
#include "ip4.h"
int main(void)
{
    volatile unsigned v[4] = { 10, 0, 2, 255 };
    int bad = 0;
    for (unsigned d = 0; d < 256; d++) {
        unsigned a = v[0], b = v[1], c = v[2];
        unsigned want = (d << 24) | (c << 16) | (b << 8) | a;
        if (IP4(a, b, c, d) != want || SYS_IP4(a, b, c, d) != want) bad++;
    }
    unsigned x = v[3];
    if (IP4(x, x, x, x) != 0xFFFFFFFFu || SYS_IP4(x, x, x, x) != 0xFFFFFFFFu) bad++;
    printf("[ip4-ubsan] bad=%d\n", bad);
    return bad != 0;
}
EOF
if ! $CC -std=c11 -O1 -Wall -fsanitize=undefined -fno-sanitize-recover=all -I"$W" "$W/t.c" -o "$W/t" > "$W/build.log" 2>&1; then
    cat "$W/build.log"; echo "[ip4-ubsan] RED (build)"; exit 1
fi
"$W/t" > "$W/out.txt" 2>&1
rc=$?
cat "$W/out.txt"
if [ "$rc" -ne 0 ] || ! grep -q '^\[ip4-ubsan\] bad=0$' "$W/out.txt"; then
    echo "[ip4-ubsan] RED (rc $rc)"; exit 1
fi
echo "[ip4-ubsan] ALL PASS"
