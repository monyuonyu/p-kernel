#!/bin/bash
# tests/host/run_moment_twoway.sh — MU-ECHO hole (audit-249): a node that has
# itself sent a mind/used notice must still take a peer's notice as a moment.
# The MU-ECHO fix skips a received notice that is byte-equal to our own mu_tx.
# run_moment.sh has only one sender (B) and A never sends, so A's mu_tx stays
# zero and any over-broad skip on a sender is invisible there: a kernel that
# drops EVERY notice once it has sent one (audit-249 mutant "always") passed
# run_moment.sh ALL PASS. Here both nodes teach and both tell:
#   A (id 1) teaches rose deep, B (id 2) teaches sea cold.
#   A asks sea  -> A answers from B's fact and sends a notice (A's mu_tx set)
#   B records its first moment of sea.
#   B asks rose -> B answers from A's fact and sends a notice
#   A, which has sent one already, must record its first moment of rose.
#   W0 (VOID guards) both facts crossed, both asks were answered from the
#                    peer's fact, both nodes sent a notice
#   W1 b-first   B prints [moment] first: "sea"
#   W2 a-first   A (a sender) prints [moment] first: "rose"   <- "always" red
#   W3 no-drop   neither node prints "[moment] dropped" (no own echo, no peer
#                notice dropped: every notice here names a fact its receiver taught)
#   W4 echo-seen each node traced its own notice coming back at least once
#                ("own notice echoed, ignored") = the echo path was exercised
# Output: "[metw] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
# Env: METW_PORT (relay, default 7583; galaxy ports +300/+301), METW_KERNEL.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${METW_KERNEL:-$BOOT/p-kernel}"
if [ -z "${METW_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[metw] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[metw] FATAL: no kernel at $KERNEL"; exit 1; }
[ -x "$ROOT/relay/relay" ] || make -C "$ROOT/relay" >/dev/null || exit 1
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
PORT="${METW_PORT:-7583}"
GPA=$((PORT + 300)); GPB=$((PORT + 301))
WORK="$(mktemp -d /tmp/metw.XXXXXX)"
REDS=""; RELAY=0; A=0; B=0; GREEN=0
res() { echo "[metw] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
cleanup() {
    for p in "$A" "$B" "$RELAY"; do [ "$p" != 0 ] && kill -9 "$p" 2>/dev/null; done
    exec 3>&- 4>&- 2>/dev/null; wait 2>/dev/null
    [ "$GREEN" = 1 ] && rm -rf "$WORK"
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
cnt() { grep -acE "$2" "$1" 2>/dev/null; }
retained() {  # <fd> <log> <key> <secs>   (see run_moment_evicted.sh)
    local n0 n=0
    n0=$(cnt "$2" 'consolidated: RETAINED')
    while [ "$n" -lt "$4" ]; do
        printf 'mind explain %s\n' "$3" >&"$1"
        sleep 3; n=$((n + 3))
        [ "$(cnt "$2" 'consolidated: RETAINED')" -gt "$n0" ] && return 0
    done
    echo "[metw] note: $3 not RETAINED in $4 s ($2)"; return 1
}

echo "[metw] kernel=$KERNEL logs=$WORK"
"$ROOT/relay/relay" -p "$PORT" > "$WORK/relay.log" 2>&1 & RELAY=$!
sleep 1
AL="$WORK/a.log"; BL="$WORK/b.log"
mkfifo "$WORK/a" "$WORK/b"; mkdir -p "$WORK/ea" "$WORK/eb"
env PKERNEL_GALAXY_PORT=$GPA PKERNEL_MOMENT_TRACE=1 PKERNEL_NODE_ID=1 PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$WORK/ea" PKERNEL_RELAY="127.0.0.1:$PORT" \
    "$KERNEL" < "$WORK/a" > "$AL" 2>&1 &
A=$!; exec 3<>"$WORK/a"
env PKERNEL_GALAXY_PORT=$GPB PKERNEL_MOMENT_TRACE=1 PKERNEL_NODE_ID=2 PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$WORK/eb" PKERNEL_RELAY="127.0.0.1:$PORT" \
    "$KERNEL" < "$WORK/b" > "$BL" 2>&1 &
B=$!; exec 4<>"$WORK/b"
wait_for "$AL" 'mind_net_task up' 90 || echo "[metw] note: A mind_net_task not seen"
wait_for "$BL" 'mind_net_task up' 90 || echo "[metw] note: B mind_net_task not seen"

printf 'mind teach rose deep\n' >&3
wait_for "$AL" 'teach "rose"->"deep"' 120 || echo "[metw] note: A did not teach rose"
wait_for "$BL" 'remote teach arrived: "rose"' 120 || echo "[metw] note: rose never reached B"
retained 3 "$AL" rose 120
printf 'mind teach sea cold\n' >&4
wait_for "$BL" 'teach "sea"->"cold"' 120 || echo "[metw] note: B did not teach sea"
wait_for "$AL" 'remote teach arrived: "sea"' 120 || echo "[metw] note: sea never reached A"
retained 4 "$BL" sea 120
sleep 2

# A tells first (A's mu_tx is set from here on)
NA0=$(cnt "$AL" 'taught by node [0-9]+')
printf 'mind ask sea\n' >&3
wait_for "$AL" '\[moment\] sent: "sea"' 60 || echo "[metw] note: A sent no notice for sea"
wait_for "$BL" '\[moment\] (first|again|dropped)' 90
NA1=$(cnt "$AL" 'taught by node [0-9]+')
sleep 5
# then B tells; A has sent one already
NB0=$(cnt "$BL" 'taught by node [0-9]+')
printf 'mind ask rose\n' >&4
wait_for "$BL" '\[moment\] sent: "rose"' 60 || echo "[metw] note: B sent no notice for rose"
wait_for "$AL" '\[moment\] (first|again|dropped)' 90
NB1=$(cnt "$BL" 'taught by node [0-9]+')
# let both resend rounds come back (12 resends ~5 s apart)
sleep 30

V=""
grep -aqF 'remote teach arrived: "rose"' "$BL" || V="$V rose never reached B;"
grep -aqF 'remote teach arrived: "sea"' "$AL" || V="$V sea never reached A;"
[ "$NA1" -gt "$NA0" ] || V="$V A's ask was not answered from B's fact;"
[ "$NB1" -gt "$NB0" ] || V="$V B's ask was not answered from A's fact;"
grep -aqF '[moment] sent: "sea"' "$AL" || V="$V A sent no notice;"
grep -aqF '[moment] sent: "rose"' "$BL" || V="$V B sent no notice;"
if [ -z "$V" ]; then res w0-guards PASS
else res w0-guards FAIL "VOID:$V"; fi

if [ -n "$V" ]; then res w1-b-first FAIL "VOID (see w0)"
elif grep -aqF '[moment] first: "sea"' "$BL"; then res w1-b-first PASS
else res w1-b-first FAIL "B: $(grep -aE '\[moment\] (first|again|dropped)' "$BL" | tr '\r\n' '  ' | head -c 200)"; fi

if [ -n "$V" ]; then res w2-a-first FAIL "VOID (see w0)"
elif grep -aqF '[moment] first: "rose"' "$AL"; then res w2-a-first PASS
else res w2-a-first FAIL "A (a sender) took no moment of rose: $(grep -aE '\[moment\] (first|again|dropped|trace: own)' "$AL" | sort | uniq -c | tr -s ' \r\n' ' ' | head -c 200)"; fi

ND=$(( $(cnt "$AL" '\[moment\] dropped') + $(cnt "$BL" '\[moment\] dropped') ))
if [ -n "$V" ]; then res w3-no-drop FAIL "VOID (see w0)"
elif [ "$ND" = 0 ]; then res w3-no-drop PASS
else res w3-no-drop FAIL "$ND dropped line(s): $(grep -ahE '\[moment\] dropped' "$AL" "$BL" | sort | uniq -c | tr -s ' \r\n' ' ' | head -c 160)"; fi

EA=$(cnt "$AL" 'own notice echoed'); EB=$(cnt "$BL" 'own notice echoed')
if [ -n "$V" ]; then res w4-echo-seen FAIL "VOID (see w0)"
elif [ "$EA" -ge 1 ] && [ "$EB" -ge 1 ]; then res w4-echo-seen PASS "A $EA, B $EB"
else res w4-echo-seen FAIL "own echo traced A $EA, B $EB (want >= 1 each)"; fi

grep -aE '\[moment\] (sent|first|again|dropped)' "$AL" "$BL" | head -12
if [ -z "$REDS" ]; then echo "[metw] ALL PASS"; GREEN=1; exit 0; fi
echo "[metw] RED:$REDS (logs $WORK)"; exit 1
