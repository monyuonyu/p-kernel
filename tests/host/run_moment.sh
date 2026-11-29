#!/bin/bash
# tests/host/run_moment.sh — the moment card, first slice (mind/used and A's
# first moment per fact). Design: docs/architecture/30-module/ark-moment-card.md
# §2-§3 (M1-M7 and the three negative controls fixed 2026-11-21, audit-207).
# Written BEFORE the implementation: on master nothing prints "[moment]", so
# every M check is red (the VOID preconditions stay green: they test the
# existing remote teach, not the new code).
#
# Two nodes and a relay. A (id 1) teaches sky blue, sun warm, fire bright;
# B (id 2) receives them, teaches grass green itself, names itself with a
# handle, then asks.
#   M1 first      B asks sky (A's fact) -> A prints [moment] first: "sky" in 60 s
#   M2 once       B asks sky twice more -> B sent 1 notice for sky, A has 1 line
#   M3 no-leak    every notice A received (PKERNEL_MOMENT_TRACE=1 prints the
#                 payload in hex) has neither B's handle nor the asked key
#   M4 own        B asks grass (its own fact) -> B sends nothing for grass
#   M5 forged     B `mind used forge` (a notice for a seq/prov A never had) ->
#                 A says "dropped: not taught here" and records nothing new
#   M6 off        B `mind used off`, asks sun -> no notice for sun;
#                 A `mind moments off`, B asks fire -> B sends, A records nothing
#   M8 persist    (audit-243) kill -9 A, restart it on the same dir alone:
#                 `mind moments` still lists sky with a unix time
#   M7 page       (11-29, second slice, fixed before the code) A's GET
#                 /ark/moments.json with the pass is 200 and lists sky -> blue
#                 with a unix time; each entry has exactly key, value, at (no
#                 node, no handle, no count); without the pass it is 401; the
#                 list and the page GET / have none of the A5 words (counting,
#                 ranking); the card sentence (mo_line, en and ja) has the
#                 slots {k} {v} {d} and no other. Checks: moment_page.py
#   M9 again      (audit-244 hole) A and B both restarted on their dirs with the
#                 relay: B asks sky (its sent mark was RAM, so it tells A again)
#                 -> A prints [moment] again: "sky" and no first: "sky" (an A
#                 whose take path forgot the file would write first again)
#   M10 value     (11-29, MO7 limit 2) the restarted A teaches sky green: the
#                 page still lists sky -> blue (the value when it answered)
#   M11 second    (audit-246 hole) the restarted B asks sun, A's second fact:
#                 the page lists sun -> warm (the value of the fact that
#                 answered, not of the head of A's queue)
#   M12 echo      (MU-ECHO, 11-30) B never prints "[moment] dropped" for its
#                 own notice coming back over its own subscription
# Interface the implementation prints (fixed here, before the code):
#   B: [moment] sent: "<key>"           once per fact that answered B's ask
#   A: [moment] rx <n> B: <hex>         every mind/used payload (trace env only)
#   A: [moment] first: "<key>"          the first moment of A's own fact
#   A: [moment] dropped: not taught here | dropped: moments off
# Negative controls (built by the implementation, make EXTRA_CFLAGS=...):
#   -DMOMENT_NC_EVERY (send on every answer)  -> M2 red
#   -DMOMENT_NC_LEAK  (B's handle in the notice) -> M3 red
#   -DMOMENT_NC_ANY   (A does not match)       -> M5 red
#   -DMOMENT_NC_COUNT (a "views" field in moments.json) -> M7 red (added with M7)
#   -DMOMENT_NC_ECHO  (B takes its own notice back) -> M12 red (added with M12)
# Output: "[moment] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
# Env: MOM_PORT (default 7543), MOM_KERNEL (binary).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${MOM_KERNEL:-$BOOT/p-kernel}"
if [ -z "${MOM_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[moment] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[moment] FATAL: no kernel at $KERNEL"; exit 1; }
[ -x "$ROOT/relay/relay" ] || make -C "$ROOT/relay" >/dev/null || exit 1
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
PORT="${MOM_PORT:-7543}"
GPA=$((PORT + 300)); GPB=$((PORT + 301))   # galaxy ports of A and B (two runs at once must not share 7800+id)
WORK="$(mktemp -d /tmp/moment.XXXXXX)"
REDS=""; RELAY=0; A=0; B=0; GREEN=0
res() { echo "[moment] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
cleanup() {
    for p in "$A" "$B" "$RELAY"; do [ "$p" != 0 ] && kill -9 "$p" 2>/dev/null; done
    exec 3>&- 4>&- 2>/dev/null; wait 2>/dev/null
    [ "$GREEN" = 1 ] && rm -rf "$WORK"/ea "$WORK"/eb   # a red run keeps its stores
}
trap cleanup EXIT
wait_for() {  # <file> <ERE> <secs>
    local n=0
    while [ "$n" -lt "$(( $3 * 2 ))" ]; do
        grep -aqE "$2" "$1" 2>/dev/null && return 0
        sleep 0.5; n=$((n + 1))
    done
    return 1
}
cnt() { grep -acE "$2" "$1" 2>/dev/null; }   # <file> <ERE>
HANDLE=mkbeta   # B's handle (M3); not a word the logs print otherwise

echo "[moment] kernel=$KERNEL logs=$WORK"
"$ROOT/relay/relay" -p "$PORT" > "$WORK/relay.log" 2>&1 & RELAY=$!
sleep 1
AL="$WORK/a.log"; BL="$WORK/b.log"
mkfifo "$WORK/a" "$WORK/b"; mkdir -p "$WORK/ea" "$WORK/eb"
env PKERNEL_GALAXY_PORT=$GPA PKERNEL_MOMENT_TRACE=1 PKERNEL_NODE_ID=1 PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$WORK/ea" PKERNEL_RELAY="127.0.0.1:$PORT" \
    "$KERNEL" < "$WORK/a" > "$AL" 2>&1 &
A=$!; exec 3<>"$WORK/a"
env PKERNEL_GALAXY_PORT=$GPB PKERNEL_NODE_ID=2 PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$WORK/eb" PKERNEL_RELAY="127.0.0.1:$PORT" \
    "$KERNEL" < "$WORK/b" > "$BL" 2>&1 &
B=$!; exec 4<>"$WORK/b"
wait_for "$AL" 'mind_net_task up' 90 || echo "[moment] note: A mind_net_task not seen"
wait_for "$BL" 'mind_net_task up' 90 || echo "[moment] note: B mind_net_task not seen"

# B's handle over its galaxy HTTP (the way samples/41_shared_mind declares one)
wait_for "$BL" 'galaxy\] listening on [0-9.]+:[0-9]+' 60 || echo "[moment] note: B's galaxy is not listening"
HSET=0
GPORT=$(grep -aoE 'galaxy\] listening on [0-9.]+:[0-9]+' "$BL" | grep -aoE '[0-9]+$' | head -1)
if [ -n "$GPORT" ] && command -v curl >/dev/null 2>&1; then
    TOK="$(cat "$WORK/eb/galaxy.token" 2>/dev/null)"
    # the manifesto id: POST /profile without it answers 409 with "manifesto_id"
    # (there is no /manifesto.json route; samples/41 never set a handle either)
    MID=$(curl -s -X POST "http://127.0.0.1:$GPORT/profile" -H "X-Galaxy-Token: $TOK" -d "ack=1&mid=0&handle=$HANDLE" 2>/dev/null \
        | grep -aoE '"manifesto_id":"[0-9a-f]+"' | head -1 | grep -aoE '[0-9a-f]{16,}')
    [ -n "$MID" ] && curl -sf -X POST "http://127.0.0.1:$GPORT/profile" -H "X-Galaxy-Token: $TOK" \
        -d "ack=1&mid=$MID&handle=$HANDLE" >/dev/null 2>&1 && HSET=1
fi
[ "$HSET" = 1 ] || echo "[moment] note: B's handle was not set (M3 is VOID)"

for kv in "sky blue" "sun warm" "fire bright"; do
    set -- $kv
    printf 'mind teach %s %s\n' "$1" "$2" >&3
    wait_for "$AL" "teach \"$1\"->\"$2\"" 120 || echo "[moment] note: A did not teach $1"
    wait_for "$BL" "remote teach arrived: \"$1\"" 120 || echo "[moment] note: $1 never reached B"
done
printf 'mind teach grass green\n' >&4
wait_for "$BL" 'teach "grass"->"green"' 120 || echo "[moment] note: B did not teach grass"

# M1: B asks sky; the precondition is that B answers from A's fact
printf 'mind ask sky\n' >&4
wait_for "$BL" 'taught by node [0-9]+' 60
VOID1=""; grep -aqE 'taught by node [0-9]+' "$BL" || VOID1="VOID: B's ask did not name A as the teacher"
wait_for "$AL" '\[moment\] first: "sky"' 60
if [ -n "$VOID1" ]; then res m1-first FAIL "$VOID1"
elif grep -aqF '[moment] first: "sky"' "$AL"; then res m1-first PASS
else res m1-first FAIL "no [moment] first: \"sky\" on A in 60 s"; fi

# M2: twice more
printf 'mind ask sky\n' >&4; sleep 3; printf 'mind ask sky\n' >&4; sleep 15
NS=$(cnt "$BL" '\[moment\] sent: "sky"'); NF=$(cnt "$AL" '\[moment\] first: "sky"')
if [ "$NS" = 1 ] && [ "$NF" = 1 ]; then res m2-once PASS
else res m2-once FAIL "B sent $NS for sky, A first lines $NF (want 1 and 1)"; fi

# M4: B's own fact
printf 'mind ask grass\n' >&4; sleep 15
NT=$(cnt "$BL" '\[moment\] sent: "grass"')
# (the precondition is that B holds grass as its own teach and answered; the
# answer's value is the weights' and may still be wrong this early)
if ! grep -aqF 'teach "grass"->"green"' "$BL" || ! grep -aqE 'ask "grass" -> ' "$BL"; then res m4-own FAIL "VOID: B did not teach or answer grass"
elif [ "$NT" = 0 ]; then res m4-own PASS
else res m4-own FAIL "B sent $NT notice(s) for its own fact"; fi

# M5: a forged notice
NF0=$(cnt "$AL" '\[moment\] first: ')
printf 'mind used forge\n' >&4
wait_for "$AL" '\[moment\] dropped: not taught here' 60
NF1=$(cnt "$AL" '\[moment\] first: ')
if grep -aqF '[moment] dropped: not taught here' "$AL" && [ "$NF1" = "$NF0" ]; then res m5-forged PASS
else res m5-forged FAIL "first lines $NF0 -> $NF1, dropped line: $(cnt "$AL" 'dropped: not taught here')"; fi

# M6: B used off (sun), then A moments off (fire)
printf 'mind used off\n' >&4; sleep 2
printf 'mind ask sun\n' >&4; sleep 15
NM=$(cnt "$BL" '\[moment\] sent: "sun"'); AM=$(cnt "$AL" '\[moment\] first: "sun"')
printf 'mind used on\n' >&4; sleep 2
printf 'mind moments off\n' >&3; sleep 2
printf 'mind ask fire\n' >&4
wait_for "$BL" '\[moment\] sent: "fire"' 30
wait_for "$AL" '\[moment\] dropped: moments off' 60
AS=$(cnt "$AL" '\[moment\] first: "fire"'); BS=$(cnt "$BL" '\[moment\] sent: "fire"')
if [ "$NM" = 0 ] && [ "$AM" = 0 ] && [ "$BS" = 1 ] && [ "$AS" = 0 ] && grep -aqF '[moment] dropped: moments off' "$AL"
then res m6-off PASS
else res m6-off FAIL "sun sent $NM first $AM; fire sent $BS first $AS"; fi

# M3: every payload A saw
HXH=$(printf '%s' "$HANDLE" | od -An -tx1 | tr -d ' \n')
NRX=$(cnt "$AL" '\[moment\] rx [0-9]+ B: ')
LEAK=""
for w in "$HANDLE" sky sun fire grass; do
    hx=$(printf '%s' "$w" | od -An -tx1 | tr -d ' \n')
    grep -aE '\[moment\] rx [0-9]+ B: ' "$AL" | grep -qi "$hx" && LEAK="$LEAK $w"
done
if [ "$HSET" != 1 ]; then res m3-no-leak FAIL "VOID: B's handle not set"
elif [ "$NRX" -lt 2 ]; then res m3-no-leak FAIL "A traced $NRX payload(s) (want >= 2: sky, forge)"
elif [ -z "$LEAK" ]; then res m3-no-leak PASS "$NRX payload(s), handle hex $HXH absent"
else res m3-no-leak FAIL "in the payload:$LEAK"; fi

# M7: A's page (A still runs; its galaxy port is in its log)
APORT=$(grep -aoE 'galaxy\] listening on [0-9.]+:[0-9]+' "$AL" | grep -aoE '[0-9]+$' | head -1)
ATOK="$(cat "$WORK/ea/galaxy.token" 2>/dev/null)"
if [ -z "$APORT" ] || [ -z "$ATOK" ]; then res m7-page FAIL "VOID: A's galaxy port or pass not found"
else
    M7OUT=$(python3 "$HERE/moment_page.py" "$APORT" "$ATOK" sky blue 2>&1)
    echo "$M7OUT" | sed 's/^/[moment]   /'
    if echo "$M7OUT" | grep -q '^ALL PASS'; then res m7-page PASS
    else res m7-page FAIL "$(echo "$M7OUT" | grep FAIL | tr '\n' ' ' | head -c 300)"; fi
fi

# M8 (audit-243): the first moment is kept in PKERNEL_PFS_DIR/moments, so it
# survives kill -9 of A (a restarted A that forgot would write "first" again).
# A alone on the same dir, no relay: `mind moments` lists sky with a time.
kill -9 "$A" 2>/dev/null; wait "$A" 2>/dev/null; A=0; exec 3>&- 2>/dev/null
A2L="$WORK/a2.log"
{ sleep 3; printf '%s\n' 'mind moments' 'exit'; } \
    | timeout 120 env PKERNEL_GALAXY_PORT=$GPA PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$WORK/ea" "$KERNEL" > "$A2L" 2>&1
if grep -aqE '\[moment\]   "sky" at unix [1-9][0-9]*' "$A2L"; then res m8-persist PASS
else res m8-persist FAIL "after kill -9, A lists: $(grep -a '\[moment\]' "$A2L" | tr '\r\n' '  ' | head -c 200)"; fi

# M9 (audit-244 hole): both restarted on their dirs, with the relay. B's sent
# mark is RAM, so B tells A about sky once more; A must say "again", not "first".
kill -9 "$B" 2>/dev/null; wait "$B" 2>/dev/null; B=0; exec 4>&- 2>/dev/null
A3L="$WORK/a3.log"; B3L="$WORK/b3.log"
mkfifo "$WORK/a3" "$WORK/b3"
env PKERNEL_GALAXY_PORT=$GPA PKERNEL_MOMENT_TRACE=1 PKERNEL_NODE_ID=1 PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$WORK/ea" PKERNEL_RELAY="127.0.0.1:$PORT" \
    "$KERNEL" < "$WORK/a3" > "$A3L" 2>&1 &
A=$!; exec 3<>"$WORK/a3"
env PKERNEL_GALAXY_PORT=$GPB PKERNEL_NODE_ID=2 PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$WORK/eb" PKERNEL_RELAY="127.0.0.1:$PORT" \
    "$KERNEL" < "$WORK/b3" > "$B3L" 2>&1 &
B=$!; exec 4<>"$WORK/b3"
wait_for "$A3L" 'mind_net_task up' 90 || echo "[moment] note: A (3rd) mind_net_task not seen"
wait_for "$B3L" 'mind_net_task up' 90 || echo "[moment] note: B (2nd) mind_net_task not seen"
sleep 5
printf 'mind ask sky\n' >&4
wait_for "$B3L" '\[moment\] sent: "sky"' 60
wait_for "$A3L" '\[moment\] (again|first): "sky"' 90
NB9=$(cnt "$B3L" '\[moment\] sent: "sky"'); NA9=$(cnt "$A3L" '\[moment\] again: "sky"'); NF9=$(cnt "$A3L" '\[moment\] first: "sky"')
if [ "$NB9" -lt 1 ]; then res m9-again FAIL "VOID: the restarted B did not tell A about sky ($(grep -aE 'ask "sky"|taught by' "$B3L" | tail -2 | tr '\r\n' '  ' | head -c 160))"
elif [ "$NF9" = 0 ] && [ "$NA9" -ge 1 ]; then res m9-again PASS "again lines $NA9"
else res m9-again FAIL "restarted A: first lines $NF9, again lines $NA9 (want 0 and >= 1)"; fi

# M10 (11-29, the MO7 limit 2): the card says "the K -> V you taught answered",
# so V is the value at the first moment. A (3rd) teaches sky green over it:
# the page must still say sky -> blue (an A that shows the value it holds now
# says "" for the old seq, or green).
printf 'mind teach sky green\n' >&3
wait_for "$A3L" 'REVISE key [0-9]+ "sky": "blue"->"green"' 60 || echo "[moment] note: A (3rd) did not revise sky to green"
ATOK3="$(cat "$WORK/ea/galaxy.token" 2>/dev/null)"
APORT3=$(grep -aoE 'galaxy\] listening on [0-9.]+:[0-9]+' "$A3L" | grep -aoE '[0-9]+$' | head -1)
if ! grep -aqE 'REVISE key [0-9]+ "sky": "blue"->"green"' "$A3L"; then res m10-value FAIL "VOID: A did not revise sky to green"
elif [ -z "$APORT3" ] || [ -z "$ATOK3" ]; then res m10-value FAIL "VOID: A (3rd) galaxy port or pass not found"
else
    M10OUT=$(python3 "$HERE/moment_page.py" "$APORT3" "$ATOK3" sky blue 2>&1)
    echo "$M10OUT" | grep FAIL | sed 's/^/[moment]   m10 /'
    if echo "$M10OUT" | grep -q '^ALL PASS'; then res m10-value PASS
    else res m10-value FAIL "$(echo "$M10OUT" | grep FAIL | tr '\n' ' ' | head -c 300)"; fi
fi

# M11 (audit-246 hole): every moment so far is sky, the first fact A taught, so
# an A that takes the value from the head of its queue (not from the fact that
# answered) passed M10. The restarted B asks sun (A's second fact): the page
# must list sun -> warm (the head of the queue is sky, now green).
printf 'mind ask sun\n' >&4
wait_for "$B3L" '\[moment\] sent: "sun"' 60
wait_for "$A3L" '\[moment\] first: "sun"' 90
if ! grep -aqF '[moment] sent: "sun"' "$B3L"; then res m11-second FAIL "VOID: the restarted B did not tell A about sun ($(grep -aE 'ask "sun"|taught by' "$B3L" | tail -2 | tr '\r\n' '  ' | head -c 160))"
elif ! grep -aqF '[moment] first: "sun"' "$A3L"; then res m11-second FAIL "VOID: A (3rd) took no first moment for sun"
else
    M11OUT=$(python3 "$HERE/moment_page.py" "$APORT3" "$ATOK3" sun warm 2>&1)
    echo "$M11OUT" | grep FAIL | sed 's/^/[moment]   m11 /'
    if echo "$M11OUT" | grep -q '^ALL PASS'; then res m11-second PASS
    else res m11-second FAIL "$(echo "$M11OUT" | grep FAIL | tr '\n' ' ' | head -c 300)"; fi
fi

# M12 (MU-ECHO, 11-30): kdds_pub also updates the sender's own subscription,
# so B took every notice it sent (and its forged one) back as if from a peer
# and printed "[moment] dropped: not taught here" 11-13 times a run. In this
# run only A teaches and only B tells, so any "dropped" line on B is B's own
# notice echoed. A still drops the forged notice (M5 watches A).
NBS=$(( $(cnt "$BL" '\[moment\] sent: ') + $(cnt "$B3L" '\[moment\] sent: ') ))
NBD=$(( $(cnt "$BL" '\[moment\] dropped') + $(cnt "$B3L" '\[moment\] dropped') ))
if [ "$NBS" -lt 1 ]; then res m12-echo FAIL "VOID: B sent no notice"
elif [ "$NBD" = 0 ]; then res m12-echo PASS "B sent $NBS, dropped lines 0"
else res m12-echo FAIL "B dropped its own notice $NBD time(s): $(grep -ahE '\[moment\] dropped' "$BL" "$B3L" | sort | uniq -c | tr -s ' \r\n' ' ' | head -c 160)"; fi

grep -aE '\[moment\]' "$AL" "$BL" | head -30
grep -aE '\[moment\] (sent|first|again|dropped)' "$A3L" "$B3L" 2>/dev/null | head -10
echo "[moment] logs: $WORK"
if [ -z "$REDS" ]; then echo "[moment] ALL PASS"; GREEN=1; exit 0; fi
echo "[moment] RED:$REDS"; exit 1
