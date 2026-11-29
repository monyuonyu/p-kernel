#!/bin/bash
# tests/host/run_moment_evicted.sh — MU-FI (audit-246 read, the moment card):
# A's first moment of a fact that A no longer holds in its queue.
# Written BEFORE the fix: on master mu_take finds the fact's seq in mq_lprov
# (A taught it) but not in r3_fq (it was evicted by facts that arrived from
# B), so fi < 0 and it writes key 0 = "sky": the page shows a moment of a fact
# A never taught ("sky -> <sky's value now>"), and A prints first: "?".
#
# Two nodes and a relay (the way run_moment.sh starts them).
#   A (id 1) teaches rose deep. B (id 2) receives it, turns its notices off
#   (`mind used off`) and asks rose twice: the asks raise rose's salience on B
#   only (r3_fact_touch is local), and no notice is sent. B turns notices on
#   and teaches four facts of its own: on A they arrive and the fourth evicts
#   rose (salience 1, the oldest); on B rose (salience 3) stays and sea goes.
#   B asks rose again: it answers from A's fact and tells A.
#   E0 (VOID guards) A printed an EVICT, B still answers rose from node 1,
#                    B sent the notice for rose
#   E1 word   A prints [moment] first: "rose" (not "?"), within 90 s
#   E2 page   A's GET /ark/moments.json (with the pass) lists exactly one
#             moment: rose -> deep (the value A taught); no "sky" entry
# The fix (feat/mu-fi): when the fact has left the queue, mu_take reads key
# and value from A's own provenance record that the notice names (prov_head
# = the content-id of A's ARK_PROV for that fact, which holds key and val);
# if that record cannot be read the notice is dropped, never written as key 0.
# Output: "[mufi] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
# Env: MUFI_PORT (relay, default 7563; galaxy ports +300/+301), MUFI_KERNEL.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${MUFI_KERNEL:-$BOOT/p-kernel}"
if [ -z "${MUFI_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[mufi] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[mufi] FATAL: no kernel at $KERNEL"; exit 1; }
[ -x "$ROOT/relay/relay" ] || make -C "$ROOT/relay" >/dev/null || exit 1
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
PORT="${MUFI_PORT:-7563}"
GPA=$((PORT + 300)); GPB=$((PORT + 301))
WORK="$(mktemp -d /tmp/mufi.XXXXXX)"
REDS=""; RELAY=0; A=0; B=0; GREEN=0
res() { echo "[mufi] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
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
# a fact is evicted only once RETAINED (a queue of PENDING facts refuses the
# arrival), and it takes ~10 idle sleep rounds: ask `mind explain <key>` on
# the node until a new "consolidated: RETAINED" line appears
retained() {  # <fd> <log> <key> <secs>
    local n0 n=0
    n0=$(cnt "$2" 'consolidated: RETAINED')
    while [ "$n" -lt "$4" ]; do
        printf 'mind explain %s\n' "$3" >&"$1"
        sleep 3; n=$((n + 3))
        [ "$(cnt "$2" 'consolidated: RETAINED')" -gt "$n0" ] && return 0
    done
    echo "[mufi] note: $3 not RETAINED in $4 s ($2)"; return 1
}

echo "[mufi] kernel=$KERNEL logs=$WORK"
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
wait_for "$AL" 'mind_net_task up' 90 || echo "[mufi] note: A mind_net_task not seen"
wait_for "$BL" 'mind_net_task up' 90 || echo "[mufi] note: B mind_net_task not seen"
wait_for "$AL" 'galaxy\] listening on [0-9.]+:[0-9]+' 60 || echo "[mufi] note: A's galaxy is not listening"

printf 'mind teach rose deep\n' >&3
wait_for "$AL" 'teach "rose"->"deep"' 120 || echo "[mufi] note: A did not teach rose"
wait_for "$BL" 'remote teach arrived: "rose"' 120 || echo "[mufi] note: rose never reached B"
retained 3 "$AL" rose 120
retained 4 "$BL" rose 120

# B raises rose's salience on B only, telling nobody
printf 'mind used off\n' >&4
wait_for "$BL" '\[moment\] used off' 20 || echo "[mufi] note: B did not turn notices off"
printf 'mind ask rose\n' >&4; sleep 3; printf 'mind ask rose\n' >&4; sleep 3
printf 'mind used on\n' >&4
wait_for "$BL" '\[moment\] used on' 20 || echo "[mufi] note: B did not turn notices on"

# four facts of B's own: the fourth evicts rose on A (not on B)
for kv in "sea cold" "gold silver" "snow white" "leaf green"; do
    set -- $kv
    printf 'mind teach %s %s\n' "$1" "$2" >&4
    wait_for "$BL" "teach \"$1\"->\"$2\"" 120 || echo "[mufi] note: B did not teach $1"
    wait_for "$AL" "remote teach arrived: \"$1\"" 120 || echo "[mufi] note: $1 never reached A"
    [ "$1" = leaf ] || retained 4 "$BL" "$1" 120
done
sleep 2

# B asks rose: it answers from A's fact and tells A
NT0=$(cnt "$BL" 'taught by node [0-9]+')
printf 'mind ask rose\n' >&4
wait_for "$BL" '\[moment\] sent: "rose"' 60
wait_for "$AL" '\[moment\] (first|again|dropped)' 90
sleep 2
NT1=$(cnt "$BL" 'taught by node [0-9]+')
V=""
grep -aqF '[r3-fq] EVICT fact' "$AL" || V="$V A never evicted a fact;"
[ "$NT1" -gt "$NT0" ] || V="$V B's last ask was not answered from A's fact;"
grep -aqF '[moment] sent: "rose"' "$BL" || V="$V B sent no notice for rose;"
if [ -z "$V" ]; then res e0-guards PASS
else res e0-guards FAIL "VOID:$V"; fi

if [ -n "$V" ]; then res e1-word FAIL "VOID (see e0)"
elif grep -aqF '[moment] first: "rose"' "$AL"; then res e1-word PASS
else res e1-word FAIL "A: $(grep -aE '\[moment\] (first|again|dropped)' "$AL" | tr '\r\n' '  ' | head -c 200)"; fi

ATOK="$(cat "$WORK/ea/galaxy.token" 2>/dev/null)"
APORT=$(grep -aoE 'galaxy\] listening on [0-9.]+:[0-9]+' "$AL" | grep -aoE '[0-9]+$' | head -1)
if [ -n "$V" ]; then res e2-page FAIL "VOID (see e0)"
elif [ -z "$APORT" ] || [ -z "$ATOK" ]; then res e2-page FAIL "VOID: A's galaxy port or pass not found"
else
    E2=$(python3 -c '
import http.client, json, sys
port, tok = int(sys.argv[1]), sys.argv[2]
try:
    c = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
    c.request("GET", "/ark/moments.json", headers={"X-Galaxy-Token": tok})
    r = c.getresponse(); body = r.read()
except Exception as e:
    print("FAIL GET failed: %s" % e); sys.exit(0)
if r.status != 200:
    print("FAIL status %d" % r.status); sys.exit(0)
try:
    m = json.loads(body)["moments"]
except Exception:
    print("FAIL not JSON: %r" % body[:120]); sys.exit(0)
ok = len(m) == 1 and m[0].get("key") == "rose" and m[0].get("value") == "deep" and isinstance(m[0].get("at"), int) and m[0]["at"] > 10**9
print(("PASS %r" if ok else "FAIL %r (want exactly rose -> deep)") % m)
' "$APORT" "$ATOK" 2>&1)
    case "$E2" in PASS*) res e2-page PASS "${E2#PASS }" ;; *) res e2-page FAIL "${E2#FAIL }" ;; esac
fi

grep -aE '\[moment\] (sent|first|again|dropped)|EVICT fact' "$AL" "$BL" | head -12
if [ -z "$REDS" ]; then echo "[mufi] ALL PASS"; GREEN=1; exit 0; fi
echo "[mufi] RED:$REDS (logs $WORK)"; exit 1
