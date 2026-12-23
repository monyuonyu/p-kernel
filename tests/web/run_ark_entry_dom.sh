#!/bin/bash
# tests/web/run_ark_entry_dom.sh — ark-entry.md 7.3 A8 and 7.2 4: the page's first
# screens (manifesto -> consent -> key backup -> heir -> first record) in headless
# Chromium against a real hosted node. The checks are in ark_entry_dom.py.
#
# Arms (what each must show is fixed before the screens were written):
#   plain          every A8-* PASS
#   nc-no-header   galaxy.html with the X-Galaxy-Token line of the fetch wrapper
#                  cut out: A8-header FAIL (the page is 401 everywhere)
#   nc-skip-backup galaxy.html whose entry starts on the heir step (the anchor
#                  /*AE-FIRST*/"key" -> "heir"): A8-order FAIL
# Added after the screens were written (the two above redden nearly every check, so
# they do not show that one check sees one fault):
#   nc-trim        the record text is .trim()ed before it is sent: A8-rec FAIL,
#                  A8-order A8-key A8-heir PASS
#   nc-keep-key    "written down" leaves the key in the DOM: A8-clear FAIL,
#                  A8-order A8-key A8-rec PASS
#   nc-key-on-open the key is fetched as soon as the key step opens (the first
#                  form): A8-ask and A8-later FAIL, A8-key PASS
#   nc-key-soon    the same 0.3 s later (audit-217, the race of A8-later's count):
#                  A8-ask and A8-later FAIL, A8-key PASS
# The records screen (A10, ark-entry 7.2 1 3 5; fixed before the screen was written):
#   nc-new-trim    a new record from #arnew is .trim()ed: A10-new FAIL, A10-list PASS
#   nc-vis-both    changing #arvis also posts learn=yes (two at once, 7.2 5):
#                  A10-vis FAIL, A10-new PASS
# The moment line and its card (A11, #50 3, 2026-12-06; fixed before first run):
#   nc-card-blank  the card's sentence is not drawn (the loop of fillText keeps
#                  only y+=80): A11-card FAIL, A11-row PASS
#   nc-mo-none     the page drops the moments it fetched (shows "none yet"):
#                  A11-row FAIL, A10-list PASS
#   nc-wrap-char   (CARD-WRAP, 2026-12-07) the card cuts its sentence by char again
#                  (the first form): A11-wrap FAIL, A11-card A11-row PASS
# The heir on the records screen (A12, 2026-12-17; fixed before the screen was written):
#   nc-heir-blind  the page drops the deposit of the reply (always "not deposited"):
#                  A12-dep FAIL, A12-now A12-change PASS
#   nc-heir-clear  "change" posts "clear": A12-change FAIL, A12-now A12-clear PASS
# The devices that keep the shares (A13, 2026-12-17; fixed before the screen was written):
#   nc-give-all    the button sends every listed device, not the ticked ones:
#                  A13-post FAIL, A13-list A13-few PASS
#   nc-give-ticked the boxes are ticked from the start: A13-list FAIL, A13-alone PASS
# The person's names for the devices (A14, 2026-12-23; fixed before the screen was written):
#   nc-name-only   a named device loses its number: A14-label A14-ask A14-confirm
#                  A14-state FAIL (each reads the number next to the name), A13-list A14-heir
#                  PASS. Predicted A14-label alone, A14-ask PASS: wrong, measured 2026-12-23
#   nc-name-html   the line is put in as HTML: A14-label FAIL, A13-list PASS
# The plain arm's card is kept as /tmp/ark_dom_card_plain.png (a person looks at it).
# The mutations must find their anchor exactly once, else the arm is RED (a moved
# anchor must not turn into a silent green).
# Needs python3 + playwright (+ a chromium: PK_CHROMIUM, or `playwright install
# chromium`). ARK_DOM_ARMS="plain" runs only the named arms (the rest are named in
# the RED line, so a partial run is never ALL PASS).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET PKERNEL_GALAXY
PORT="${ARK_DOM_PORT:-17841}"
ARMS="${ARK_DOM_ARMS:-plain nc-no-header nc-skip-backup nc-trim nc-keep-key nc-key-on-open nc-key-soon nc-new-trim nc-vis-both nc-card-blank nc-mo-none nc-wrap-char nc-heir-blind nc-heir-clear nc-give-all nc-give-ticked nc-name-only nc-name-html}"
SRC="$ROOT/arch/common/web/galaxy.html"
WORK="$(mktemp -d /tmp/arkdom.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
REDS=""

mutate() {  # <out> <anchor> <replacement>
    python3 - "$SRC" "$1" "$2" "$3" <<'EOF'
import sys
src, out, a, b = sys.argv[1:5]
t = open(src, encoding="utf-8").read()
n = t.count(a)
if n != 1:
    print("[ark-dom] mutate: anchor %r found %d times (want 1)" % (a, n)); sys.exit(1)
open(out, "w", encoding="utf-8").write(t.replace(a, b))
EOF
}
arm() {  # <name> <galaxy.html>
    case " $ARMS " in *" $1 "*) ;; *) REDS="$REDS $1-skipped"; return 1 ;; esac
    make -C "$BOOT" clean >/dev/null 2>&1
    if ! make -C "$BOOT" GALAXY_HTML="$2" > "$WORK/$1.build" 2>&1; then
        tail -20 "$WORK/$1.build"; echo "[ark-dom] $1 build FAIL"; REDS="$REDS $1-build"; return 1
    fi
    mkdir -p "$WORK/$1"
    ARK_DOM_CARD="/tmp/ark_dom_card_$1.png" timeout 600 python3 "$HERE/ark_entry_dom.py" "$BOOT/p-kernel" "$WORK/$1" "$PORT" > "$WORK/$1.out" 2>&1
    sed "s/^\[ark-dom\] /[ark-dom] $1 /" "$WORK/$1.out"
    for f in "$WORK/$1"/*/node.log; do [ -f "$f" ] && cp "$f" "/tmp/ark_dom_$1_$(basename "$(dirname "$f")").log"; done
}
is() { grep -q "^\[ark-dom\] $2 $3" "$WORK/$1.out"; }
want() {  # <arm> <PASS|FAIL> <check>...
    local a="$1" v="$2"; shift 2
    for c in "$@"; do is "$a" "$c" "$v" || REDS="$REDS $a-$c"; done
}

ALL="A8-url A8-ask A8-later A8-order A8-key A8-clear A8-header A8-heir A8-rec A8-done A8-resume A8-skip
     A10-btn A10-name A10-list A10-new A10-view A10-vis A10-learn A10-edit A11-row A11-card A11-wrap
     A12-now A12-bad A12-change A12-dep A12-clear A12-none
     A13-alone A13-list A13-few A13-post A13-state A13-none
     A14-label A14-ask A14-confirm A14-state A14-heir"
# shellcheck disable=SC2086
if arm plain "$SRC"; then want plain PASS $ALL; fi
case " $ARMS " in *" nc-no-header "*)
    if mutate "$WORK/nohdr.html" 'h.set("X-Galaxy-Token",GX_TOKEN);' ''; then
        if arm nc-no-header "$WORK/nohdr.html"; then want nc-no-header FAIL A8-header; fi
    else REDS="$REDS nc-no-header-anchor"; fi ;;
*) REDS="$REDS nc-no-header-skipped" ;; esac
case " $ARMS " in *" nc-skip-backup "*)
    if mutate "$WORK/skip.html" '/*AE-FIRST*/"key"' '/*AE-FIRST*/"heir"'; then
        if arm nc-skip-backup "$WORK/skip.html"; then want nc-skip-backup FAIL A8-order; fi
    else REDS="$REDS nc-skip-backup-anchor"; fi ;;
*) REDS="$REDS nc-skip-backup-skipped" ;; esac
case " $ARMS " in *" nc-trim "*)
    if mutate "$WORK/trim.html" 'const t=document.getElementById("aerectext").value;' \
              'const t=document.getElementById("aerectext").value.trim();'; then
        if arm nc-trim "$WORK/trim.html"; then want nc-trim FAIL A8-rec; want nc-trim PASS A8-order A8-key A8-heir; fi
    else REDS="$REDS nc-trim-anchor"; fi ;;
*) REDS="$REDS nc-trim-skipped" ;; esac
case " $ARMS " in *" nc-keep-key "*)
    if mutate "$WORK/keep.html" 'if(r.ok){ document.getElementById("aekey").textContent=""; aeStep("heir"); arShowBtn(); }' \
              'if(r.ok){ aeStep("heir"); arShowBtn(); }'; then
        if arm nc-keep-key "$WORK/keep.html"; then want nc-keep-key FAIL A8-clear; want nc-keep-key PASS A8-order A8-key A8-rec; fi
    else REDS="$REDS nc-keep-key-anchor"; fi ;;
*) REDS="$REDS nc-keep-key-skipped" ;; esac
case " $ARMS " in *" nc-key-on-open "*)
    if mutate "$WORK/open.html" '  if(first==="key") aeKey(); else aeStep(first);' \
              '  if(first==="key"){ aeKey(); aeKeyShow(); } else aeStep(first);'; then
        if arm nc-key-on-open "$WORK/open.html"; then want nc-key-on-open FAIL A8-ask A8-later; want nc-key-on-open PASS A8-key; fi
    else REDS="$REDS nc-key-on-open-anchor"; fi ;;
*) REDS="$REDS nc-key-on-open-skipped" ;; esac
# nc-key-soon (audit-217): the key is fetched 0.3 s after the key step opens. A8-later
# clicks "later" at once, so the POST goes out after the close: counted at the close
# from the answers (before audit-217) A8-later stayed green; counted from what was
# sent, after 1.5 s, it is red. CI 45020275743 was this race by chance (nc-key-on-open)
case " $ARMS " in *" nc-key-soon "*)
    if mutate "$WORK/soon.html" '  if(first==="key") aeKey(); else aeStep(first);' \
              '  if(first==="key"){ aeKey(); setTimeout(aeKeyShow, 300); } else aeStep(first);'; then
        if arm nc-key-soon "$WORK/soon.html"; then want nc-key-soon FAIL A8-ask A8-later; want nc-key-soon PASS A8-key; fi
    else REDS="$REDS nc-key-soon-anchor"; fi ;;
*) REDS="$REDS nc-key-soon-skipped" ;; esac
case " $ARMS " in *" nc-new-trim "*)
    if mutate "$WORK/ntrim.html" 'const t=document.getElementById("arnew").value;' \
              'const t=document.getElementById("arnew").value.trim();'; then
        if arm nc-new-trim "$WORK/ntrim.html"; then want nc-new-trim FAIL A10-new; want nc-new-trim PASS A10-list; fi
    else REDS="$REDS nc-new-trim-anchor"; fi ;;
*) REDS="$REDS nc-new-trim-skipped" ;; esac
case " $ARMS " in *" nc-vis-both "*)
    if mutate "$WORK/both.html" '/*AR-VIS*/' 'await arFlag(no,"learn","yes");'; then
        if arm nc-vis-both "$WORK/both.html"; then want nc-vis-both FAIL A10-vis; want nc-vis-both PASS A10-new; fi
    else REDS="$REDS nc-vis-both-anchor"; fi ;;
*) REDS="$REDS nc-vis-both-skipped" ;; esac
case " $ARMS " in *" nc-card-blank "*)
    if mutate "$WORK/blank.html" 'for(const l of lines){ g.fillText(l,80,y); y+=80; }' \
              'for(const l of lines){ y+=80; }'; then
        if arm nc-card-blank "$WORK/blank.html"; then want nc-card-blank FAIL A11-card; want nc-card-blank PASS A11-row; fi
    else REDS="$REDS nc-card-blank-anchor"; fi ;;
*) REDS="$REDS nc-card-blank-skipped" ;; esac
case " $ARMS " in *" nc-mo-none "*)
    if mutate "$WORK/monone.html" 'if(r.ok) rows=(await r.json()).moments||[];' 'if(r.ok) rows=[];'; then
        if arm nc-mo-none "$WORK/monone.html"; then want nc-mo-none FAIL A11-row; want nc-mo-none PASS A10-list; fi
    else REDS="$REDS nc-mo-none-anchor"; fi ;;
*) REDS="$REDS nc-mo-none-skipped" ;; esac
case " $ARMS " in *" nc-wrap-char "*)
    if mutate "$WORK/wchar.html" '/*MO-WRAP*/moPieces(t)' 'Array.from(t)'; then
        if arm nc-wrap-char "$WORK/wchar.html"; then want nc-wrap-char FAIL A11-wrap; want nc-wrap-char PASS A11-card A11-row; fi
    else REDS="$REDS nc-wrap-char-anchor"; fi ;;
*) REDS="$REDS nc-wrap-char-skipped" ;; esac
case " $ARMS " in *" nc-heir-blind "*)
    if mutate "$WORK/hblind.html" '/*HR-DEP*/j.deposit' 'null'; then
        if arm nc-heir-blind "$WORK/hblind.html"; then want nc-heir-blind FAIL A12-dep; want nc-heir-blind PASS A12-now A12-change; fi
    else REDS="$REDS nc-heir-blind-anchor"; fi ;;
*) REDS="$REDS nc-heir-blind-skipped" ;; esac
case " $ARMS " in *" nc-heir-clear "*)
    if mutate "$WORK/hclear.html" 'body:/*HR-SET*/v' 'body:"clear"'; then
        if arm nc-heir-clear "$WORK/hclear.html"; then want nc-heir-clear FAIL A12-change; want nc-heir-clear PASS A12-now A12-clear; fi
    else REDS="$REDS nc-heir-clear-anchor"; fi ;;
*) REDS="$REDS nc-heir-clear-skipped" ;; esac
case " $ARMS " in *" nc-give-all "*)
    if mutate "$WORK/gall.html" 'body:/*GV-PICK*/pick.join(" ")' 'body:gvRows.map(x=>x.node).join(" ")'; then
        if arm nc-give-all "$WORK/gall.html"; then want nc-give-all FAIL A13-post; want nc-give-all PASS A13-list A13-few; fi
    else REDS="$REDS nc-give-all-anchor"; fi ;;
*) REDS="$REDS nc-give-all-skipped" ;; esac
case " $ARMS " in *" nc-give-ticked "*)
    if mutate "$WORK/gtick.html" 'c.checked=/*GV-TICK*/keep.has(x.node);' 'c.checked=true;'; then
        if arm nc-give-ticked "$WORK/gtick.html"; then want nc-give-ticked FAIL A13-list; want nc-give-ticked PASS A13-alone; fi
    else REDS="$REDS nc-give-ticked-anchor"; fi ;;
*) REDS="$REDS nc-give-ticked-skipped" ;; esac
case " $ARMS " in *" nc-name-only "*)
    if mutate "$WORK/nonly.html" '/*NM-NUM*/n+(nm?' '(nm?"":n)+(nm?'; then
        if arm nc-name-only "$WORK/nonly.html"; then want nc-name-only FAIL A14-label A14-ask A14-confirm A14-state; want nc-name-only PASS A13-list A14-heir; fi
    else REDS="$REDS nc-name-only-anchor"; fi ;;
*) REDS="$REDS nc-name-only-skipped" ;; esac
case " $ARMS " in *" nc-name-html "*)
    if mutate "$WORK/nhtml.html" 'l.append(c, /*NM-TEXT*/t);' 'l.innerHTML=t; l.prepend(c);'; then
        if arm nc-name-html "$WORK/nhtml.html"; then want nc-name-html FAIL A14-label; want nc-name-html PASS A13-list; fi
    else REDS="$REDS nc-name-html-anchor"; fi ;;
*) REDS="$REDS nc-name-html-skipped" ;; esac
make -C "$BOOT" clean >/dev/null 2>&1
echo "[ark-dom] logs: /tmp/ark_dom_<arm>_<node>.log"
if [ -z "$REDS" ]; then echo "[ark-dom] ALL PASS"; exit 0; fi
echo "[ark-dom] RED:$REDS"; exit 1
