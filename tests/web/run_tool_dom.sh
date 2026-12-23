#!/bin/bash
# tests/web/run_tool_dom.sh — track D, D1 (research/generative-desktop.md 4): "open the
# calculator" typed into the galaxy's chat opens a calculator (also a note and a timer).
# First the sentence table (tests/host/tool_pick_test.c, with ASan), then the page of a
# real hosted node in headless Chromium (tool_dom.py: T1-T5).
#
# Arms (what each must show was fixed before the tools were written):
#   plain          P-* and T* all PASS
#   nc-sec-fixed   TOOL_NC_SEC_FIXED, the timer's seconds are always 60: T2 FAIL only
#   nc-no-ask      TOOL_NC_NO_ASK, the tool's name alone is enough: T4 FAIL only
#   nc-no-sandbox  the frame has no sandbox attribute: T5-dom FAIL
#   nc-no-csp      the tool's page has no CSP: T5-net FAIL
#   nc-no-framesrc TOOL_NC_NO_FRAME_SRC, the page is served without frame-src: T5-nav FAIL
#   nc-raw-utf8    GX_NC_RAW_UTF8, the baby's bytes go out as they are (the form before
#                  2026-12-23): the browser drops the socket, T4 FAIL only
#   nc-speaks-too  TOOL_NC_SPEAKS_TOO, the star answers as well as the tool: T1 T2 T3 FAIL
#   nc-statement   TOOL_NC_STATEMENT, 「妹が電卓を貸してくれない」 opens one too: P-no FAIL only
#   nc-word-edge   TOOL_NC_WORD_EDGE, "mycalculator" holds a calculator: P-no FAIL only
#                  (the last two are the table alone, no build)
# In the three frame arms T1-T4 stay PASS and the other two T5 lines are printed, not judged,
# except that each layer's own line must be the red one.
# A mutation must find its anchor exactly once, else the arm is RED.
# Needs python3 + playwright (+ a chromium: PK_CHROMIUM or `playwright install chromium`).
# TOOL_DOM_ARMS="plain" runs only the named arms (the rest are named in the RED line).
# TOOL_DOM_KEEP=<dir> keeps the outputs and screenshots.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET PKERNEL_GALAXY
PORT="${TOOL_DOM_PORT:-17861}"
ARMS="${TOOL_DOM_ARMS:-plain nc-sec-fixed nc-no-ask nc-raw-utf8 nc-speaks-too nc-statement nc-word-edge nc-no-sandbox nc-no-csp nc-no-framesrc}"
SRC="$ROOT/arch/common/web/galaxy.html"
WORK="$(mktemp -d /tmp/tooldom.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
REDS=""

table() {  # <arm> <cflags>
    if ! gcc -Wall -Wextra -Werror -g -fsanitize=address,undefined -fno-sanitize-recover=all $2 \
             -I"$ROOT/arch/common/include" -o "$WORK/pick-$1" \
             "$ROOT/tests/host/tool_pick_test.c" "$ROOT/arch/common/tool_pick.c" > "$WORK/pick-$1.build" 2>&1; then
        head -3 "$WORK/pick-$1.build"; REDS="$REDS $1-pick-build"; : > "$WORK/$1.pick"; return
    fi
    timeout 60 "$WORK/pick-$1" > "$WORK/$1.pick" 2>&1
    sed "s/^\[tool-pick\] /[tool-pick] $1 /" "$WORK/$1.pick"
}
mutate() {  # <out> <anchor> <replacement>
    python3 - "$SRC" "$1" "$2" "$3" <<'EOF'
import sys
src, out, a, b = sys.argv[1:5]
t = open(src, encoding="utf-8").read()
n = t.count(a)
if n != 1:
    print("[tool-dom] mutate: anchor %r found %d times (want 1)" % (a, n)); sys.exit(1)
open(out, "w", encoding="utf-8").write(t.replace(a, b))
EOF
}
FIRST=1
arm() {  # <name> <galaxy.html> <cflags>
    # one full build; the later arms rebuild only what the page and the flags reach
    if [ "$FIRST" = 1 ]; then make -C "$BOOT" clean >/dev/null 2>&1; FIRST=0; fi
    rm -f "$BOOT/galaxy_page.h" "$BOOT/galaxy.o" "$BOOT/tool_pick.o" "$BOOT/p-kernel"
    if ! make -C "$BOOT" GALAXY_HTML="$2" EXTRA_CFLAGS="$3" > "$WORK/$1.build" 2>&1; then
        tail -20 "$WORK/$1.build"; echo "[tool-dom] $1 build FAIL"; REDS="$REDS $1-build"; return 1
    fi
    mkdir -p "$WORK/$1"
    TOOL_DOM_SHOT="${TOOL_DOM_KEEP:+$WORK/$1/shot}" timeout 600 \
        python3 "$HERE/tool_dom.py" "$BOOT/p-kernel" "$WORK/$1" "$PORT" > "$WORK/$1.out" 2>&1
    sed "s/^\[tool-dom\] /[tool-dom] $1 /" "$WORK/$1.out"
    if [ -n "${TOOL_DOM_KEEP:-}" ]; then
        mkdir -p "$TOOL_DOM_KEEP/$1"
        cp "$WORK/$1.out" "$WORK/$1"/node.log "$WORK/$1"/*.png "$TOOL_DOM_KEEP/$1/" 2>/dev/null
    fi
    return 0
}
want() {  # <arm> <PASS|FAIL> <check>...
    local a="$1" v="$2"; shift 2
    for c in "$@"; do
        case "$c" in P-*) f="$WORK/$a.pick"; t="tool-pick" ;; *) f="$WORK/$a.out"; t="tool-dom" ;; esac
        grep -q "^\[$t\] $c $v" "$f" || REDS="$REDS $a-$c"
    done
}
on() { case " $ARMS " in *" $1 "*) return 0 ;; *) REDS="$REDS $1-skipped"; return 1 ;; esac; }

if on plain; then
    table plain ""; want plain PASS P-yes P-sec P-no
    if arm plain "$SRC" ""; then want plain PASS T1 T2 T3 T4 T5-dom T5-net T5-nav; fi
fi
if on nc-sec-fixed; then
    F=-DTOOL_NC_SEC_FIXED
    table nc-sec-fixed $F; want nc-sec-fixed PASS P-yes P-no; want nc-sec-fixed FAIL P-sec
    if arm nc-sec-fixed "$SRC" $F; then
        want nc-sec-fixed FAIL T2; want nc-sec-fixed PASS T1 T3 T4 T5-dom T5-net T5-nav; fi
fi
if on nc-no-ask; then
    F=-DTOOL_NC_NO_ASK
    table nc-no-ask $F; want nc-no-ask PASS P-yes P-sec; want nc-no-ask FAIL P-no
    if arm nc-no-ask "$SRC" $F; then
        want nc-no-ask FAIL T4; want nc-no-ask PASS T1 T2 T3 T5-dom T5-net T5-nav; fi
fi
if on nc-raw-utf8; then
    if arm nc-raw-utf8 "$SRC" -DGX_NC_RAW_UTF8; then
        want nc-raw-utf8 FAIL T4; want nc-raw-utf8 PASS T1 T2 T3 T5-dom T5-net T5-nav; fi
fi
if on nc-speaks-too; then
    if arm nc-speaks-too "$SRC" -DTOOL_NC_SPEAKS_TOO; then
        want nc-speaks-too FAIL T1 T2 T3; want nc-speaks-too PASS T4; fi
fi
if on nc-statement; then
    table nc-statement -DTOOL_NC_STATEMENT; want nc-statement FAIL P-no; want nc-statement PASS P-yes P-sec
fi
if on nc-word-edge; then
    table nc-word-edge -DTOOL_NC_WORD_EDGE; want nc-word-edge FAIL P-no; want nc-word-edge PASS P-yes P-sec
fi
if on nc-no-sandbox; then
    if mutate "$WORK/nosb.html" '/*TL-SANDBOX*/f.setAttribute("sandbox","allow-scripts");' ''; then
        if arm nc-no-sandbox "$WORK/nosb.html" ""; then
            want nc-no-sandbox FAIL T5-dom; want nc-no-sandbox PASS T1 T2 T3 T4; fi
    else REDS="$REDS nc-no-sandbox-anchor"; fi
fi
if on nc-no-csp; then
    if mutate "$WORK/nocsp.html" '/*TL-CSP*/TOOL_CSP' '""'; then
        if arm nc-no-csp "$WORK/nocsp.html" ""; then
            want nc-no-csp FAIL T5-net; want nc-no-csp PASS T1 T2 T3 T4; fi
    else REDS="$REDS nc-no-csp-anchor"; fi
fi
if on nc-no-framesrc; then
    if arm nc-no-framesrc "$SRC" -DTOOL_NC_NO_FRAME_SRC; then
        want nc-no-framesrc FAIL T5-nav; want nc-no-framesrc PASS T1 T2 T3 T4; fi
fi
make -C "$BOOT" clean >/dev/null 2>&1
if [ -z "$REDS" ]; then echo "[tool-dom] ALL PASS"; exit 0; fi
echo "[tool-dom] RED:$REDS"; exit 1
