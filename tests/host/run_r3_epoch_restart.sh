#!/bin/bash
# tests/host/run_r3_epoch_restart.sh — a restarted node's new weights are still
# folded by its peers (Path W, the fleet-DMN merge). Written 2026-11-29 BEFORE
# any fix. MEASURED (audit container, 2026-11-29): on master E2 is red (B's
# epoch 20 -> 0 across the kill), E3 is GREEN — B's life-2 epoch climbs past
# the old one anyway (one fact took it 0 -> 24; the epoch also rises outside
# the sleep rounds), so A refuses only B's first life-2 epochs: the harm is a
# DELAY of the fold, not a lost node. E3 is kept as a control, not a claim.
# A throwaway one-line probe (restore merge_epoch) made E2 green (20 -> 23).
#
# The suspicion (found by ROADMAP 1-5: the snapshot's r3 seq = merge_epoch went
# 10 -> 0 across a kill -9): r3_weights_restore_or_pretrain loads rw[] from
# mind.rw but not the header's merge_epoch, so a restarted node publishes from
# epoch 0 again, and a peer that folded it before refuses every epoch up to the
# old high-water as stale (mw_should_fold: folded && pe <= last -> 0).
#
# Two hosted nodes over a relay, A = id 1, B = id 2, both on durable dirs:
#   E1 (precondition) B teaches sky blue and fire warm, persists rw[]; A then FOLDs
#   E2 B is SIGKILLed and restarted on its dir: its first "published rw[]
#      epoch=" in life 2 is >= its last one in life 1 (the epoch survives)
#   E3 B teaches ONE fact (snow white) in life 2 and persists; within E3_WAIT s after that,
#      A prints a new "[onemind] FOLD: merged" (the only peer is B)
# Output: "[r3-epoch] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (1).
# Env: REP_KERNEL (binary, default boot/<host>/p-kernel), REP_PORT (7498),
#      REP_WAIT (s for a persist or a fold, default 240), REP_LOGDIR.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${REP_KERNEL:-$BOOT/p-kernel}"
if [ -z "${REP_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[r3-epoch] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[r3-epoch] FATAL: no kernel at $KERNEL"; exit 1; }
[ -x "$ROOT/relay/relay" ] || make -C "$ROOT/relay" >/dev/null || exit 1
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
PORT="${REP_PORT:-7498}"
WAIT="${REP_WAIT:-240}"
W="${REP_LOGDIR:-$(mktemp -d /tmp/rep.XXXXXX)}"
mkdir -p "$W"
REDS=""; RELAY=0; PA=0; PB=0
res() { echo "[r3-epoch] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
cleanup() {
    for p in "$PA" "$PB" "$RELAY"; do [ "$p" != 0 ] && kill -9 "$p" 2>/dev/null; done
    exec 7>&- 8>&- 2>/dev/null; wait 2>/dev/null
}
trap cleanup EXIT
wait_for() {  # <file> <ERE> <secs> [min count]
    local n=0 k="${4:-1}"
    while [ "$n" -lt "$(( $3 * 2 ))" ]; do
        [ "$(grep -acE "$2" "$1" 2>/dev/null)" -ge "$k" ] && return 0
        sleep 0.5; n=$((n + 1))
    done
    return 1
}
start_b() {  # <log>
    rm -f "$W/fb"; mkfifo "$W/fb"
    env PKERNEL_NODE_ID=2 PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$W/db" PKERNEL_RELAY="127.0.0.1:$PORT" \
        "$KERNEL" < "$W/fb" > "$1" 2>&1 &
    PB=$!; exec 8<>"$W/fb"
}
echo "[r3-epoch] kernel=$KERNEL logs=$W"
"$ROOT/relay/relay" -p "$PORT" > "$W/relay.log" 2>&1 &
RELAY=$!
sleep 1
A="$W/a.log"; B1="$W/b1.log"; B2="$W/b2.log"
rm -f "$W/fa"; mkfifo "$W/fa"; mkdir -p "$W/da" "$W/db"
env PKERNEL_NODE_ID=1 PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$W/da" PKERNEL_RELAY="127.0.0.1:$PORT" \
    "$KERNEL" < "$W/fa" > "$A" 2>&1 &
PA=$!; exec 7<>"$W/fa"
start_b "$B1"
wait_for "$A" 'mind_merge_task up' 120 || echo "[r3-epoch] note: A mind_merge_task not seen"
wait_for "$B1" 'mind_merge_task up' 120 || echo "[r3-epoch] note: B mind_merge_task not seen"

# life 1: B learns TWO facts (epoch ~20); life 2 learns one (~10 rounds), so
# with the epoch reset life 2 never passes life 1 and A never folds it again.
# (First run, one fact each: master folded again at epoch 13 > 10, so E3 did
# not tell the fix from master; only the delay showed.)
printf 'mind teach sky blue\n' >&8
wait_for "$B1" '\[dmn\] sleep: persisted rw\[\]' "$WAIT" || echo "[r3-epoch] note: B life 1 did not persist rw[] (1)"
printf 'mind teach fire warm\n' >&8
wait_for "$B1" '\[dmn\] sleep: persisted rw\[\]' "$WAIT" 2 || echo "[r3-epoch] note: B life 1 did not persist rw[] (2)"
F0="$(grep -acF '[onemind] FOLD: merged' "$A")"
if wait_for "$A" '\[onemind\] FOLD: merged' "$WAIT" $((F0 + 1)); then res e1-fold-before PASS
else res e1-fold-before FAIL "A folded nothing new in ${WAIT}s after B persisted"; fi
# let B publish its settled epoch once more, then kill it
N1="$(grep -acF '[onemind] published rw[] epoch=' "$B1")"
wait_for "$B1" '\[onemind\] published rw\[\] epoch=' 120 $((N1 + 1)) || true
E_LAST="$(grep -aoE '\[onemind\] published rw\[\] epoch=[0-9]+' "$B1" | tail -1 | grep -oE '[0-9]+$')"
kill -9 "$PB"; wait "$PB" 2>/dev/null; PB=0; exec 8>&-

# life 2: same dir
start_b "$B2"
wait_for "$B2" 'mind_merge_task up' 120 || echo "[r3-epoch] note: B life 2 mind_merge_task not seen"
wait_for "$B2" '\[onemind\] published rw\[\] epoch=' 120 || true
E_FIRST="$(grep -aoE '\[onemind\] published rw\[\] epoch=[0-9]+' "$B2" | head -1 | grep -oE '[0-9]+$')"
if [ -n "$E_LAST" ] && [ -n "$E_FIRST" ] && [ "$E_FIRST" -ge "$E_LAST" ]; then res e2-epoch-kept PASS "life1 last=$E_LAST life2 first=$E_FIRST"
else res e2-epoch-kept FAIL "life1 last=[$E_LAST] life2 first=[$E_FIRST]"; fi
F1="$(grep -acF '[onemind] FOLD: merged' "$A")"
printf 'mind teach snow white\n' >&8
wait_for "$B2" '\[dmn\] sleep: persisted rw\[\]' "$WAIT" || echo "[r3-epoch] note: B life 2 did not persist rw[]"
if wait_for "$A" '\[onemind\] FOLD: merged' "$WAIT" $((F1 + 1)); then res e3-fold-after PASS
else res e3-fold-after FAIL "A folded nothing new in ${WAIT}s after B's life-2 persist ($(grep -acF 'fold: no region peer with a newer epoch' "$A") stale-fold lines in A)"; fi
echo "[r3-epoch] B epochs life 1: $(grep -aoE 'published rw\[\] epoch=[0-9]+' "$B1" | grep -oE '[0-9]+$' | uniq | tr '\n' ' ')"
echo "[r3-epoch] B epochs life 2: $(grep -aoE 'published rw\[\] epoch=[0-9]+' "$B2" | grep -oE '[0-9]+$' | uniq | tr '\n' ' ')"
echo "[r3-epoch] logs: $W"
if [ -z "$REDS" ]; then echo "[r3-epoch] ALL PASS"; exit 0; fi
echo "[r3-epoch] RED:$REDS"; exit 1
