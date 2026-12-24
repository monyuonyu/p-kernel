#!/bin/bash
# tests/host/run_mind_fq_survive.sh — the record of what was taught survives death
# (found by ROADMAP 1-5's s4-facts: after kill -9 the facts slot was empty while
# rw[] came back). Design: docs/architecture/30-module/research/mind-fq-persist.md
# (fixed 2026-11-29 BEFORE any implementation; on master every F check is red).
#
# rw[] (mind.rw) survives a kill; the fact queue r3_fq and its teacher tables
# (mq_lprov / mt_rprov) are RAM only, so after a restart `mind explain` says
# "none held" and `mind provenance` lists nothing although `mind ask` still
# answers from the weights. The whole-life rule (the record is the body, the
# weights are the librarian) wants the record back.
#
#   F1 explain   life 2 `mind explain sky`: current "sky" -> "blue"
#   F2 prov      life 2 `mind provenance`: "sky" -> "blue": taught here, 1 fact(s)
#   F3 early     killed right after [teach-arrival] (no sleep persist yet): life 2 still
#                explains "sky" -> "blue" (the record does not wait for the weights)
#   F4 pending   the early arm's fact is PENDING in life 2 and still consolidates:
#                after `mind wait 150` ("wait: drained") the explain says RETAINED
#   F6 answer    the early arm again: `mind ask sky` after that sleep -> "blue". The
#                old life saved no weights, and the first sleep trained all-zero ones:
#                RETAINED, but the answer was wrong (F4 alone was green)
#   F5 seq       life 2 then `mind teach sea green`: its local seq is the next one
#                (not 1 again, which would collide with the restored fact's seq)
#   C1 ask       life 2 `mind ask sky` -> "blue" (what 1-1 already shows; a control
#                that the weights path still works, not a new claim)
#
# Negative control (built by the implementation, memo §3): -DR3_NC_FQ_NOPERSIST
# must turn F1 F2 F3 red.
#
# Output: "[mind-fq] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
# Env: MFQ_KERNEL (binary), MFQ_WAIT (s to wait for the sleep persist, default 180),
#      MFQ_LOGDIR (default mktemp).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${MFQ_KERNEL:-$BOOT/p-kernel}"
if [ -z "${MFQ_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[mind-fq] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[mind-fq] FATAL: no kernel at $KERNEL"; exit 1; }
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET
WAIT="${MFQ_WAIT:-180}"
LOGDIR="${MFQ_LOGDIR:-$(mktemp -d /tmp/mfq.XXXXXX)}"
mkdir -p "$LOGDIR"
REDS=""
res() { echo "[mind-fq] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }

KPID=""
stop_kernel() {
    if [ -n "$KPID" ]; then kill -9 "$KPID" 2>/dev/null; wait "$KPID" 2>/dev/null; fi
    KPID=""; exec 7>&- 2>/dev/null
}
trap stop_kernel EXIT
start_kernel() {  # <dir> <log>
    local fifo="$LOGDIR/in.$$"
    rm -f "$fifo"; mkfifo "$fifo" || return 1
    PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$1" "$KERNEL" <"$fifo" >"$2" 2>&1 &
    KPID=$!; exec 7>"$fifo"; rm -f "$fifo"
}
life2() {  # <dir> <log> <commands...>
    local d="$1" l="$2"; shift 2
    { printf '%s\n' "$@"; printf 'exit\n'; } \
        | timeout 400 env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$d" "$KERNEL" >"$l" 2>&1
}
EXPL='current: "sky" -> "blue"'
PROV='"sky" -> "blue": .*taught here'

echo "[mind-fq] kernel=$KERNEL logs=$LOGDIR"

# arm 1: teach, wait for the sleep persist, kill -9, life 2
D="$LOGDIR/a.dir"; rm -rf "$D"; mkdir -p "$D"
L1="$LOGDIR/a-life1.log"
start_kernel "$D" "$L1"; sleep 2
printf 'mind teach sky blue\n' >&7
t=0
while ! grep -aqF '[dmn] sleep: persisted rw[]' "$L1" && [ "$t" -lt "$WAIT" ]; do sleep 1; t=$((t + 1)); done
grep -aqF '[dmn] sleep: persisted rw[]' "$L1" || echo "[mind-fq] note: no sleep persist in ${WAIT}s"
sleep 1; stop_kernel
L2="$LOGDIR/a-life2.log"
life2 "$D" "$L2" 'mind explain sky' 'mind provenance' 'mind ask sky' 'mind teach sea green' 'mind provenance'
if grep -aqF "$EXPL" "$L2"; then res f1-explain PASS; else res f1-explain FAIL "$(grep -a 'current:' "$L2" | head -1)"; fi
P1="$(grep -a -m1 '^\[mind\] provenance: ' "$L2")"
if grep -aqE "$PROV" "$L2" && echo "$P1" | grep -qE '^\[mind\] provenance: 1 fact'; then res f2-prov PASS
else res f2-prov FAIL "[$P1]"; fi
if grep -aqE 'ask "sky" -> "blue"' "$L2"; then res c1-ask PASS; else res c1-ask FAIL "the weights path did not answer blue"; fi
# F5: the restored fact keeps its local seq and sea gets a new one
SKY="$(grep -aE '"sky" -> "blue": ' "$L2" | tail -1 | grep -oE 'local seq [0-9]+' | grep -oE '[0-9]+$')"
SEA="$(grep -aE '"sea" -> "green": ' "$L2" | tail -1 | grep -oE 'local seq [0-9]+' | grep -oE '[0-9]+$')"
if [ -n "$SKY" ] && [ -n "$SEA" ] && [ "$SEA" -gt "$SKY" ]; then res f5-seq PASS
else res f5-seq FAIL "sky seq=[$SKY] sea seq=[$SEA]"; fi

# arm 2: killed 1 s after the teach, before any sleep persist
E="$LOGDIR/e.dir"; rm -rf "$E"; mkdir -p "$E"
E1="$LOGDIR/e-life1.log"
start_kernel "$E" "$E1"; sleep 2
printf 'mind teach sky blue\n' >&7
# kill as soon as the fact is in the queue. Not "1 s after the teach": on a
# fresh node the first teach runs the substrate pretrain first (12 s in the
# audit container), so a 1 s kill taught nothing at all (found 2026-11-29 by
# the first implementation run; the VOID check below did not see it).
t=0
while ! grep -aqF '[teach-arrival]' "$E1" && [ "$t" -lt 120 ]; do sleep 1; t=$((t + 1)); done
VOID=""
grep -aqF '[teach-arrival]' "$E1" || VOID="no [teach-arrival] in 120 s"
grep -aqF '[dmn] sleep: persisted rw[]' "$E1" && VOID="the weights were persisted before the kill"
stop_kernel
E2="$LOGDIR/e-life2.log"
life2 "$E" "$E2" 'mind explain sky' 'mind wait 150' 'mind explain sky' 'mind ask sky'
if [ -n "$VOID" ]; then res f3-early FAIL "VOID: $VOID"
elif grep -aqF "$EXPL" "$E2"; then res f3-early PASS
else res f3-early FAIL "$(grep -a 'current:' "$E2" | head -1)"; fi
# F4 reads the two explains around the wait, not [teach-live]: that gate counts
# >= 10 rounds since the last teach, and a fact restored with rounds already
# done needs fewer (the first green run had 0/10 at the kill, by timing only)
C1="$(grep -a 'consolidated:' "$E2" | sed -n 1p)"; C2="$(grep -a 'consolidated:' "$E2" | sed -n 2p)"
if echo "$C1" | grep -qF 'PENDING' && echo "$C2" | grep -qF 'RETAINED' && grep -aqF '[mind] wait: drained' "$E2"
then res f4-pending PASS "${C1#*consolidated: } -> ${C2#*consolidated: }"
else res f4-pending FAIL "[$C1] [$C2]"; fi
if grep -aqE 'ask "sky" -> "blue"' "$E2"; then res f6-answer PASS
else res f6-answer FAIL "$(grep -aoE 'ask "sky" -> .*' "$E2" | head -1)"; fi

echo "[mind-fq] logs: $LOGDIR"
if [ -z "$REDS" ]; then echo "[mind-fq] ALL PASS"; exit 0; fi
echo "[mind-fq] RED:$REDS"; exit 1
