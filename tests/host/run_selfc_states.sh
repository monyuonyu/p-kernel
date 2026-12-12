#!/bin/bash
# ---------------------------------------------------------------------------
# run_selfc_states.sh — [selfc-states] ROADMAP 2-3
# (docs/architecture/30-module/research/selfc-unit-states.md): a unit
# version is a candidate (saved), on trial (`selfc try`), active (adopted,
# one per name), bad (died in its probation) or retired.
#
#   s1 a version that dies on trial is bad: `adopt` refuses it
#   s2 active v2 -> adopt v4 (v3 a candidate in between) -> v4 dies in its
#      probation -> the supervisor goes back to v2, the version that was
#      active before (master: seq-1 = the candidate v3)
#   s3 `retire` stops the germ that is running (no ticks after the retire)
#   s4 a restart with the same PKERNEL_PFS_DIR keeps the active version
#      (run takes v2 without an adopt) and the bad ones (adopt 4 refused)
#   s5 self/lin has the state changes in order (kind 9, uv = ver | state<<10)
#   s6 two nodes over a relay: node 2 holds node 1's replicated record but
#      reads only its own records (node 1 adopted u, node 2 refuses to run it)
#   c1 (audit-280) after a second restart, `selfc run w` (retired in A) is
#      refused: a retire that is not saved lets w run again (auditor's mutant
#      m5, green on s1-s6)
#   c2 (audit-280) x: adopt 1, adopt 2, try 1 dies (bad) -> back to active 2,
#      2 dies -> prev 1 is bad -> DEAD, never 'rollback x 2->1' (mutant m3)
#
# Negative controls (build flags): -DSELFC_NC_SEQ_ROLLBACK (rollback to
# seq-1) turns s2 red, -DSELFC_NC_FORGET (ust/ is never written) turns s4 red,
# -DSELFC_NC_SHARED_UST (every node uses ust/01/) turns s6 red.
# s1-s5: one node (hosted Linux x86_64, needs libtcc), two sessions on one
# p-fs dir; s6: two more nodes and a relay (STATES_PORT, default 7671;
# STATES_NO_S6=1 skips it).
# `selfc save <name> crash` saves a unit that segfaults at once, `... long`
# one that ticks every 300 ms until killed; plain `save` the demo (exits 0).
# Env: STATES_KERNEL (binary to test), STATES_LOGDIR (keep the logs there).
# Without libtcc the kernel prints its stub and the test says SKIP (rc 0).
# ---------------------------------------------------------------------------
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BOOT="$ROOT/boot/linux_x86_64"
KERNEL="${STATES_KERNEL:-$BOOT/p-kernel}"
[ -x "$KERNEL" ] || make -C "$BOOT" >/dev/null || exit 1
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
LOGDIR="${STATES_LOGDIR:-$WORK}"
mkdir -p "$LOGDIR"
LA="$LOGDIR/states-a.log"
LB="$LOGDIR/states-b.log"

# session A: build the history
{ sleep 4
  echo "selfc save u crash";  sleep 2      # v1 dies at once
  echo "selfc try u";         sleep 5      # s1: on trial, dies -> bad
  echo "selfc adopt u 1";     sleep 2      # s1: refused
  echo "selfc save u";        sleep 2      # v2 demo
  echo "selfc adopt u";       sleep 2      # v2 active
  echo "selfc run u";         sleep 5      # v2 runs and exits 0
  echo "selfc save u";        sleep 2      # v3 candidate
  echo "selfc save u crash";  sleep 2      # v4 dies
  echo "selfc adopt u 4";     sleep 2
  echo "selfc run u";         sleep 8      # s2: v4 dies -> back to v2
  echo "selfc save w long";   sleep 2
  echo "selfc adopt w";       sleep 2
  echo "selfc run w";         sleep 4      # ticks
  echo "selfc retire w";      sleep 4      # s3: the germ stops
  echo "exit"; } |
  timeout 120 env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$WORK/pfs" "$KERNEL" > "$LA" 2>&1
tr -d '\r' < "$LA" | grep -aE '\[selfc|\[unit:' | sed 's/^/  A| /'

if grep -aq 'no libtcc' "$LA"; then
    echo "[selfc-states] SKIP (this build has no libtcc)"; exit 0
fi

# session B: the same p-fs dir after a restart
{ sleep 4
  echo "selfc run u";         sleep 5      # s4: v2, no adopt in this session
  echo "selfc adopt u 4";     sleep 2      # s4: still bad
  echo "selfc hist";          sleep 2      # s5
  echo "exit"; } |
  timeout 60 env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$WORK/pfs" "$KERNEL" > "$LB" 2>&1
tr -d '\r' < "$LB" | grep -aE '\[selfc|\[unit:' | sed 's/^/  B| /'

fail=0
res() { echo "[selfc-states] $1 $2 $3"; [ "$2" = PASS ] || fail=1; }
A() { tr -d '\r' < "$LA"; }
B() { tr -d '\r' < "$LB"; }

# s1
bad1=$(A | grep -ac "\[selfc\] unit 'u' version 1 is BAD")
ref1=$(A | grep -ac "\[selfc\] adopt 'u': version 1 is BAD")
[ "$bad1" -ge 1 ] && [ "$ref1" = 1 ] && res s1-trial-bad PASS "v1 died on trial, adopt 1 refused" \
    || res s1-trial-bad FAIL "bad lines $bad1, adopt-refused lines $ref1 (want >=1, 1)"

# s2: the rollback after v4 died must go to v2
rb=$(A | grep -aoE "rollback 'u' [0-9]+->[0-9]+" | tr '\n' ' ' | sed 's/ $//')
[ "$rb" = "rollback 'u' 4->2" ] && res s2-back-to-active PASS "[$rb]" \
    || res s2-back-to-active FAIL "rollbacks [$rb] (want [rollback 'u' 4->2])"

# s3: the germ is reaped as stopped, and no tick of w after that line. Ticks
# written before the SIGKILL may still be drained after the RETIRED line (2
# under load, audit-280); the stop line closes the wire, so none after it.
rl=$(A | grep -an "RETIRED 'w'" | head -1 | cut -d: -f1)
sl=$(A | grep -an "\[selfc-proc\] 'w'@1 stopped (retired)" | head -1 | cut -d: -f1)
before=$(A | grep -ac "\[unit:w\] tick")
after=0; afters=0
[ -n "$rl" ] && after=$(A | tail -n +"$((rl + 1))" | grep -ac "\[unit:w\] tick")
[ -n "$sl" ] && afters=$(A | tail -n +"$((sl + 1))" | grep -ac "\[unit:w\] tick")
stop=$(A | grep -ac "\[selfc-proc\] 'w'@1 stopped (retired)")
if [ -n "$rl" ] && [ -n "$sl" ] && [ "$sl" -gt "$rl" ] && [ "$before" -ge 2 ] && [ "$afters" = 0 ] && [ "$stop" = 1 ]; then
    res s3-retire-stops PASS "ticks $before, after the retire $after, after the stop $afters, stopped $stop"
else res s3-retire-stops FAIL "retire line [${rl:-none}], stop line [${sl:-none}], ticks $before, after the retire $after, after the stop $afters (want 0), stopped $stop"; fi

# s4: after the restart
run4=$(B | grep -aoE "REFUSING to run 'u'|\[selfc\] run 'u' version [0-9]+ \(adopted\)" | head -1)
ref4=$(B | grep -ac "\[selfc\] adopt 'u': version 4 is BAD")
[ "$run4" = "[selfc] run 'u' version 2 (adopted)" ] && [ "$ref4" = 1 ] \
    && res s4-restart-keeps PASS "run [$run4], adopt 4 refused" \
    || res s4-restart-keeps FAIL "run [$run4] (want version 2 adopted), adopt-4 refused $ref4 (want 1)"

# s5: the state history (oldest first)
hist=$(B | grep -aoE "\[selfc\] hist v[0-9]+ [a-z]+" | sed 's/.*hist //' | tr '\n' ' ' | sed 's/ $//')
want="v1 trial v1 bad v2 active v4 active v4 bad v2 active v1 active v1 retired"
[ "$hist" = "$want" ] && res s5-history PASS "[$hist]" \
    || res s5-history FAIL "[$hist] (want [$want])"

# s6 (audit-275 note 2): two nodes over a relay. ust/ blocks replicate like
# any block, so node 2 holds node 1's record (ust/00/u: PKERNEL_NODE_ID=1 is
# drpc node 0); it must read only its own (ust/01/u): node 1 adopted u, node
# 2 did not -> node 2 refuses to run u. Node 2 first waits until node 1's
# record and unit/u are both readable there (`pfs cat`).
if [ "${STATES_NO_S6:-0}" != 1 ]; then
    [ -x "$ROOT/relay/relay" ] || make -C "$ROOT/relay" >/dev/null || exit 1
    PORT="${STATES_PORT:-7671}"
    LC="$LOGDIR/states-c1.log"; LD="$LOGDIR/states-c2.log"
    export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
    unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
    "$ROOT/relay/relay" -p "$PORT" > "$LOGDIR/states-relay.log" 2>&1 & RP=$!
    sleep 1
    mkfifo "$WORK/fc" "$WORK/fd"; mkdir -p "$WORK/dc" "$WORK/dd"
    env PKERNEL_GALAXY_PORT=$((PORT + 300)) PKERNEL_NODE_ID=1 PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$WORK/dc" \
        PKERNEL_RELAY="127.0.0.1:$PORT" "$KERNEL" < "$WORK/fc" > "$LC" 2>&1 & CP=$!
    exec 7<>"$WORK/fc"
    env PKERNEL_GALAXY_PORT=$((PORT + 301)) PKERNEL_NODE_ID=2 PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$WORK/dd" \
        PKERNEL_RELAY="127.0.0.1:$PORT" "$KERNEL" < "$WORK/fd" > "$LD" 2>&1 & DP=$!
    exec 8<>"$WORK/fd"
    t=0
    while [ "$t" -lt 120 ] && ! grep -aq 'size=2' "$LC"; do printf 'region\n' >&7; sleep 2; t=$((t + 2)); done
    printf 'selfc save u\n' >&7; sleep 2
    printf 'selfc adopt u\n' >&7; sleep 2
    # node 1's record name (its node id as drpc_my_node: PKERNEL_NODE_ID=1 is 00)
    N1=$(tr -d '\r' < "$LC" | grep -aoE "saved 'ust/[0-9a-f]{2}/u'" | head -1 | cut -d"'" -f2)
    t=0; got=0
    while [ -n "$N1" ] && [ "$t" -lt 90 ]; do
        printf 'pfs cat %s\n' "$N1" >&8; sleep 1
        printf 'pfs cat unit/u\n' >&8; sleep 2; t=$((t + 3))
        if tr -d '\r' < "$LD" | grep -aqF "[pfs] cat '$N1' seq=1" \
           && tr -d '\r' < "$LD" | grep -aqF "[pfs] cat 'unit/u' seq=1"; then got=1; break; fi
    done
    printf 'selfc run u\n' >&8; sleep 5
    printf 'exit\n' >&7; printf 'exit\n' >&8; sleep 2
    kill -9 "$CP" "$DP" "$RP" 2>/dev/null; exec 7>&- 8>&-; wait 2>/dev/null
    tr -d '\r' < "$LD" | grep -aE '\[selfc|seq=' | sed 's/^/  D| /'
    run6=$(tr -d '\r' < "$LD" | grep -aoE "REFUSING to run 'u'|\[selfc\] run 'u' version [0-9]+ \([a-z]+\)" | head -1)
    adopted6=$(tr -d '\r' < "$LC" | grep -ac "ADOPTED 'u' version 1")
    if [ "$got" = 1 ] && [ "$adopted6" = 1 ] && [ "$run6" = "REFUSING to run 'u'" ]; then
        res s6-own-records PASS "node 2 holds node 1's $N1 and unit/u, run refused"
    else res s6-own-records FAIL "node 1 record [${N1:-none}] and unit/u on node 2: $got, node 1 adopted $adopted6, node 2 run [$run6] (want refused)"; fi
fi

# ---- audit-280 session C (c1, c2; the same p-fs dir, a second restart) ----
LCC="$LOGDIR/states-cc.log"
{ sleep 4
  echo "selfc run w";         sleep 4
  echo "selfc save x crash";  sleep 2
  echo "selfc save x crash";  sleep 2
  echo "selfc adopt x 1";     sleep 2
  echo "selfc adopt x 2";     sleep 2
  echo "selfc try x 1";       sleep 12
  echo "exit"; } |
  timeout 90 env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$WORK/pfs" "$KERNEL" > "$LCC" 2>&1
tr -d '\r' < "$LCC" | grep -aE '\[selfc|\[unit:' | sed 's/^/  C| /'
c1=$(tr -d '\r' < "$LCC" | grep -ac "REFUSING to run 'w' — retired")
c1t=$(tr -d '\r' < "$LCC" | grep -ac "\[unit:w\] tick")
[ "$c1" = 1 ] && [ "$c1t" = 0 ] && echo "[selfc-states] c1-retire-kept PASS" \
    || { echo "[selfc-states] c1-retire-kept FAIL refused $c1 ticks $c1t"; fail=1; }
rbx=$(tr -d '\r' < "$LCC" | grep -aoE "rollback 'x' [0-9]+->[0-9]+" | tr '\n' ' ' | sed 's/ $//')
dx=$(tr -d '\r' < "$LCC" | grep -ac "unit 'x' DEAD")
[ "$rbx" = "rollback 'x' 1->2" ] && [ "$dx" -ge 1 ] && echo "[selfc-states] c2-no-bad-prev PASS [$rbx] dead $dx" \
    || { echo "[selfc-states] c2-no-bad-prev FAIL [$rbx] dead $dx"; fail=1; }


if [ "$fail" = 0 ]; then echo "[selfc-states] ALL PASS"; else echo "[selfc-states] FAIL"; fi
exit "$fail"
