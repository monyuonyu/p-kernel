#!/bin/bash
# tests/host/run_swarm_demo_lt.sh — [demo-lt]: an accuracy the swarm demo could
# not read is not "still untrained" (inbox #62-2, 2026-12-24).
#
# samples/11_distributed/run_swarm_demo.sh checks that a fresh node has NOT
# learned yet (acts 3 and 4). get_acc prints "" when the node never answers;
# until 2026-12-24 lt() read "" as 0, so an unread accuracy passed that check.
# This runs the demo's own ge() and lt() lines, and its own act 3 and act 4
# checks with the nodes stubbed out, on read and unread accuracies.
#   run_swarm_demo_lt.sh       the demo as it is: ALL PASS, exit 0
#   run_swarm_demo_lt.sh nc    with the old lt(): must be RED, exit 1
# DEMO=<file> tests another copy of the demo.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DEMO="${DEMO:-$HERE/../../samples/11_distributed/run_swarm_demo.sh}"
W="$(mktemp -d /tmp/demolt.XXXXXX)"; trap 'rm -rf "$W"' EXIT
FAILS=0
t() {  # <what> <wanted 0|1> <got 0|1>
    if [ "$2" = "$3" ]; then echo "[demo-lt] ok   $1"; else echo "[demo-lt] RED  $1"; FAILS=$((FAILS + 1)); fi
}

grep -E '^(ge|lt)\(\)' "$DEMO" > "$W/cmp.sh"
[ "$(wc -l < "$W/cmp.sh")" = 2 ] || { echo "[demo-lt] RED  ge() and lt() are not one line each in $DEMO"; exit 1; }
if [ "${1:-}" = nc ]; then
    echo "lt() { awk -v a=\"\${1:-0}\" -v b=\"\$2\" 'BEGIN { exit !(a+0 <  b+0) }'; }" >> "$W/cmp.sh"
fi
# shellcheck disable=SC1091
. "$W/cmp.sh"
c() { "$@" && echo 1 || echo 0; }
t "lt 26.7 90 is true"          1 "$(c lt 26.7 90)"
t "lt 0 90 is true"             1 "$(c lt 0 90)"
t "lt 95 90 is false"           0 "$(c lt 95 90)"
t "lt '' 90 is false (unread)"  0 "$(c lt '' 90)"
t "ge 95 90 is true"            1 "$(c ge 95 90)"
t "ge '' 90 is false (unread)"  0 "$(c ge '' 90)"

# the demo's acts 3 and 4, the nodes stubbed: get_acc answers from ANS, one line a call
sed -n '/^say "Act 3/,/^echo$/p' "$DEMO" > "$W/acts.sh"
grep -q '^say "Act 4' "$W/acts.sh" || { echo "[demo-lt] RED  acts 3 and 4 not found in $DEMO"; exit 1; }
acts() {  # <the four accuracies acts 3 and 4 ask for, - = unread>: prints the number of FAILs
    (
        . "$W/cmp.sh"
        N=3; ACC_MIN=90; SETTLE=0; FAIL=0
        printf '%s\n' "$@" | tr -d '-' > "$W/ans"
        get_acc() { head -1 "$W/ans"; sed -i 1d "$W/ans"; }
        say() { :; }; ok() { :; }; bad() { FAIL=$((FAIL + 1)); }
        start_node() { :; }; kill_node() { :; }
        load_weights() { [ "$1" = $((N + 1)) ]; }
        . "$W/acts.sh" >/dev/null
        echo "$FAIL"
    )
}
t "acts 3-4: 26.7 100 100 26.7 has no FAIL"      0 "$(acts 26.7 100 100 26.7)"
t "act 3: the new node's accuracy unread, 1 FAIL" 1 "$(acts - 100 100 26.7)"
t "act 4: the last node's accuracy unread, 1 FAIL" 1 "$(acts 26.7 100 100 -)"
t "act 3: a node trained beforehand, 1 FAIL"      1 "$(acts 100 100 100 26.7)"

if [ "$FAILS" = 0 ]; then echo "[demo-lt] ALL PASS"; exit 0; fi
echo "[demo-lt] RED ($FAILS)"; exit 1
