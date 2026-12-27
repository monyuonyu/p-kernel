#!/bin/bash
# tests/host/run_swim_indirect.sh — [swim-indirect]: a peer that only a helper
# can reach is not declared SUSPECT (inbox #62-1, 2026-12-24).
#
# SWIM asks K helpers to PING a peer whose own answer did not come. The peer
# answers the HELPER, so the helper must pass that ACK on to the asker; until
# 2026-12-24 nothing did, and the indirect probe could never succeed.
#
# Live: relay + four nodes (ids 1..4 = SWIM nodes 0..3) behind
# swim_cut_relay.py. When the mesh is up, every frame between A (id 1) and B
# (id 2) is lost, both ways; C and D still reach both. (Losing only A's PINGs
# shows nothing: B's own beacon reaches A each second and keeps it ALIVE. The
# arm SWIMI_CUT=ping measures that.)
#   U   `nodes ackrelay` (one node, crafted packets): "[swim-ackr] PASS"
#   L0  the cut is real: frames lost both ways, and A's direct probes time out
#   L1  A never says B is SUSPECT or DEAD while the cut lasts (HOLD s)
#   L2  B never says A is
#   L3  A's `nodes` shows B ALIVE at the end of the hold
#   L4  a dead node is still found: B is killed -9 and A says SUSPECT or DEAD
#       within 40 s (the passing-on must not keep a dead peer alive)
# Live, the `far` arm (SWIM-HELPER-PICK, 2026-12-25): five nodes, A loses B, C and D
# and only E still reaches everybody. E starts last, so it has the last slot, and the
# two helpers asked first cannot reach A. (Who asks always the same two never asks E.)
#   F0  the cut is real, as L0
#   F1  A says DEAD of none of B C D, SUSPECT at most once of each, all ALIVE at the end
#   F2  B, C and D say the same of A
# Falsifiers: -DSWIM_NC_NO_ACK_RELAY (the helper keeps the ACK, as before) must
# turn U, L1, L2 red; the -DSWIM_NC_ACKR_* ones each their item of U. UNIT7 is
# one build with those four, SWIM_NC_SAME_START (h3), SWIM_NC_ASK_DEAD (h4) and
# SWIM_NC_ASK_TARGET (h5) together (they touch different items); each has a mode of
# its own too. -DSWIM_NC_SAME_HELPERS (always the same two, as before) must turn U
# (h1 h3) and F2 red; it skips L0..L4.
# Output: "[swim-indirect] <build> <check> PASS|FAIL", then ALL PASS or RED.
# SWIMI_MODES picks the builds, SWIMI_LIVE=0 skips L0..L4 and F0..F2, SWIMI_LIVE=far
# skips L0..L4 only (use it with plain and SWIM_NC_SAME_HELPERS), SWIMI_KERNEL=<binary>
# tests that binary alone, SWIMI_WORK=<dir> keeps the logs, SWIMI_HOLD the hold.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET \
      PKERNEL_NODE_ID PKERNEL_NODE_SEED PKERNEL_PFS_DIR
PIDS=""
cleanup() {
    for p in $PIDS; do kill -9 "$p" 2>/dev/null; done
    [ -z "${SWIMI_KERNEL:-}" ] && make -C "$BOOT" clean >/dev/null 2>&1
}
if [ -n "${SWIMI_WORK:-}" ]; then
    WORK="$SWIMI_WORK"; mkdir -p "$WORK"
    trap 'cleanup' EXIT
else
    WORK="$(mktemp -d /tmp/swimi.XXXXXX)"
    trap 'cleanup; rm -rf "$WORK"' EXIT
fi
PORT="${SWIMI_PORT:-7641}"          # the nodes' port; the relay is on PORT+1
HOLD="${SWIMI_HOLD:-40}"
CUT="${SWIMI_CUT:-both}"
LIVE="${SWIMI_LIVE:-1}"
MODES="${SWIMI_MODES:-plain SWIM_NC_NO_ACK_RELAY SWIM_NC_SAME_HELPERS UNIT7}"
[ -n "${SWIMI_KERNEL:-}" ] && MODES="plain"
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
export PKERNEL_GALAXY=0 PKERNEL_RELAY_AUTOFALLBACK=0

make -C "$ROOT/relay" > "$WORK/relay-build.log" 2>&1 || { echo "[swim-indirect] relay build FAIL"; tail -20 "$WORK/relay-build.log"; exit 1; }
cp "$ROOT/relay/relay" "$WORK/relay"

build() {  # <tag> <cflags>
    mkdir -p "$WORK/$1"
    if [ -n "${SWIMI_KERNEL:-}" ]; then cp "$SWIMI_KERNEL" "$WORK/$1/p-kernel"; return; fi
    make -C "$BOOT" clean >/dev/null 2>&1
    make -C "$BOOT" -j"${SWIMI_J:-4}" EXTRA_CFLAGS="$2" > "$WORK/$1/build.log" 2>&1 || return 1
    cp "$BOOT/p-kernel" "$WORK/$1/p-kernel"
}
waitfor() {  # <file> <ERE> <secs>: prints the seconds it took or TIMEOUT
    local n=0
    while [ "$n" -lt "$(( $3 * 10 ))" ]; do
        if grep -aqE "$2" "$1" 2>/dev/null; then echo "$(( n / 10 )).$(( n % 10 ))"; return 0; fi
        sleep 0.1; n=$((n + 1))
    done
    echo TIMEOUT; return 1
}
REDS=""
r() {  # <tag> <check> <0|1 passed> <why>
    if [ "$3" = 1 ]; then echo "[swim-indirect] $1 $2 PASS ${4:-}"; else echo "[swim-indirect] $1 $2 FAIL ${4:-}"; REDS="$REDS $2"; fi
}
after() { tail -n +"$(( $(cat "$1.mark") + 1 ))" "$1" | tr -d '\r'; }   # what a log says since the cut
tmo() { grep -a '^\[swim\] probes direct_tmo' "$1" | tail -1 | tr -d '\r' | awk '{print $4}'; }

unit() {  # <tag>
    local log="$WORK/$1/unit.log"
    mkdir -p "$WORK/$1/u"
    printf 'nodes ackrelay\nexit\n' | timeout 60 env PKERNEL_PFS_DIR="$WORK/$1/u" "$WORK/$1/p-kernel" > "$log" 2>&1
    grep -a '^\[swim-ackr\] RED' "$log" | tr -d '\r' | sed "s/^/[swim-indirect] $1 U detail: /"
    if grep -aq '^\[swim-ackr\] PASS' "$log"; then r "$1" U 1; else r "$1" U 0; fi
}

said() {  # <text> <node>: "<DEAD lines> <SUSPECT lines> <state at the end>" about the node
    echo "$(grep -acE "node $2 -> DEAD" "$1") $(grep -acE "node $2 -> SUSPECT" "$1")" \
         "$(grep -aE "^ +$2 +(ALIVE|SUSPECT|DEAD)" "$1" | tail -1 | awk '{print $2}')"
}
start_node() {  # <dir> <binary> <id>, stdin = fd 4 + id
    mkdir -p "$1/d$3"; mkfifo "$1/f$3"
    env PKERNEL_NODE_ID="$3" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$1/d$3" PKERNEL_RELAY="127.0.0.1:$PORT" \
        "$2" > "$1/n$3.log" 2>&1 < "$1/f$3" &
    P[$3]=$!; PIDS="$PIDS $!"
    case $3 in 1) exec 5<>"$1/f1";; 2) exec 6<>"$1/f2";; 3) exec 7<>"$1/f3";; 4) exec 8<>"$1/f4";; 5) exec 9<>"$1/f5";; esac
}

far() {  # <tag>
    local T="$WORK/$1/far" bin="$WORK/$1/p-kernel" k j t0 t1 lost up=1 bad why ab ba P=()
    rm -rf "$T"; mkdir -p "$T"
    "$WORK/relay" -p "$((PORT + 1))" > "$T/relay.log" 2>&1 & PIDS="$PIDS $!"; local RL=$!
    python3 "$HERE/swim_cut_relay.py" "$PORT" "$((PORT + 1))" 1 2,3,4 "$T/cut" > "$T/hop.log" 2>&1 & PIDS="$PIDS $!"; local HP=$!
    sleep 1
    for k in 1 2 3 4; do start_node "$T" "$bin" "$k"; done
    for k in 1 2 3 4; do for j in 0 1 2 3; do
        [ "$j" = "$((k - 1))" ] || waitfor "$T/n$k.log" "\[swim\] (gossip: )?node $j (discovered|recovered|-> ALIVE)" 120 >/dev/null || up=0
    done; done
    start_node "$T" "$bin" 5
    for k in 1 2 3 4; do
        waitfor "$T/n$k.log" "\[swim\] (gossip: )?node 4 (discovered|recovered|-> ALIVE)" 120 >/dev/null || up=0
    done
    sleep 12
    printf 'nodes\n' >&5; sleep 2; t0=$(tmo "$T/n1.log")
    for k in 1 2 3 4; do wc -l < "$T/n$k.log" > "$T/n$k.log.mark"; done
    echo both > "$T/cut"
    sleep "$HOLD"
    for k in 5 6 7 8; do printf 'nodes\n' >&"$k"; done; sleep 2; t1=$(tmo "$T/n1.log")
    for k in 1 2 3 4; do after "$T/n$k.log" > "$T/s$k.txt"; done
    lost=$(cat "$T/cut.count" 2>/dev/null)
    read -r _ ab _ ba <<< "${lost:-x 0 x 0}"
    [ "$up" = 1 ] && [ "$ab" -ge 60 ] && [ "$ba" -ge 60 ] && [ "$(( ${t1:-0} - ${t0:-0} ))" -ge 4 ] && k=1 || k=0
    r "$1" F0 "$k" "(met $up; lost $lost; A's direct probes timed out ${t0:-?} -> ${t1:-?})"
    bad=1; why=""
    for j in 1 2 3; do read -r t0 t1 k <<< "$(said "$T/s1.txt" "$j")"
        why="$why $j: DEAD $t0 SUSPECT $t1 end ${k:-?};"; [ "$t0" = 0 ] && [ "$t1" -le 1 ] && [ "$k" = ALIVE ] || bad=0; done
    r "$1" F1 "$bad" "(A on$why)"
    bad=1; why=""
    for j in 2 3 4; do read -r t0 t1 k <<< "$(said "$T/s$j.txt" 0)"
        why="$why $((j - 1)): DEAD $t0 SUSPECT $t1 end ${k:-?};"; [ "$t0" = 0 ] && [ "$t1" -le 1 ] && [ "$k" = ALIVE ] || bad=0; done
    r "$1" F2 "$bad" "(on A, by$why)"
    exec 5>&- 6>&- 7>&- 8>&- 9>&-
    kill -9 "${P[@]}" "$HP" "$RL" 2>/dev/null
    wait 2>/dev/null
}

live() {  # <tag>
    local T="$WORK/$1/live" bin="$WORK/$1/p-kernel" k j t0 t1 lost n up
    rm -rf "$T"; mkdir -p "$T"
    "$WORK/relay" -p "$((PORT + 1))" > "$T/relay.log" 2>&1 & PIDS="$PIDS $!"; local RL=$!
    python3 "$HERE/swim_cut_relay.py" "$PORT" "$((PORT + 1))" 1 2 "$T/cut" > "$T/hop.log" 2>&1 & PIDS="$PIDS $!"; local HP=$!
    sleep 1
    local P=()
    for k in 1 2 3 4; do start_node "$T" "$bin" "$k"; done
    up=1
    for k in 1 2 3 4; do for j in 0 1 2 3; do
        [ "$j" = "$((k - 1))" ] && continue
        waitfor "$T/n$k.log" "\[swim\] (gossip: )?node $j (discovered|recovered|-> ALIVE)" 120 >/dev/null || { up=0; echo "[swim-indirect] $1 note: node $((k - 1)) never saw node $j"; }
    done; done
    sleep 12                                  # let the startup race settle
    printf 'nodes\n' >&5; sleep 2; t0=$(tmo "$T/n1.log")
    for k in 1 2 3 4; do wc -l < "$T/n$k.log" > "$T/n$k.log.mark"; done
    echo "$CUT" > "$T/cut"
    sleep "$HOLD"
    printf 'nodes\n' >&5; sleep 2; t1=$(tmo "$T/n1.log")
    after "$T/n1.log" > "$T/a.txt"; after "$T/n2.log" > "$T/b.txt"
    lost=$(cat "$T/cut.count" 2>/dev/null)
    read -r _ ab _ ba <<< "${lost:-x 0 x 0}"
    if [ "$CUT" = both ]; then
        [ "$up" = 1 ] && [ "$ab" -ge 20 ] && [ "$ba" -ge 20 ] && [ "$(( ${t1:-0} - ${t0:-0} ))" -ge 4 ]
    else
        [ "$up" = 1 ] && [ "$ab" -ge 4 ] && [ "$(( ${t1:-0} - ${t0:-0} ))" -ge 4 ]
    fi && k=1 || k=0
    r "$1" L0 "$k" "(lost $lost; A's direct probes timed out ${t0:-?} -> ${t1:-?})"
    n=$(grep -acE 'node 1 -> (SUSPECT|DEAD)' "$T/a.txt")
    [ "$n" = 0 ] && k=1 || k=0
    r "$1" L1 "$k" "(A on B: $n lines, first: $(grep -aE -m1 'node 1 -> (SUSPECT|DEAD)' "$T/a.txt"))"
    n=$(grep -acE 'node 0 -> (SUSPECT|DEAD)' "$T/b.txt")
    [ "$n" = 0 ] && k=1 || k=0
    r "$1" L2 "$k" "(B on A: $n lines)"
    grep -aqE '^ +1 +ALIVE' "$T/a.txt" && k=1 || k=0
    r "$1" L3 "$k" "($(grep -aE '^ +1 +(ALIVE|SUSPECT|DEAD)' "$T/a.txt" | tail -1 | tr -s ' '))"
    wc -l < "$T/n1.log" > "$T/n1.log.mark"
    kill -9 "${P[2]}"
    n=0
    while [ "$n" -lt 80 ]; do
        after "$T/n1.log" | grep -aqE 'node 1 -> (SUSPECT|DEAD)' && break
        sleep 0.5; n=$((n + 1))
    done
    [ "$n" -lt 80 ] && k=1 || k=0
    r "$1" L4 "$k" "(B killed: $((n / 2)) s)"
    exec 5>&- 6>&- 7>&- 8>&-
    kill -9 "${P[1]}" "${P[3]}" "${P[4]}" "$HP" "$RL" 2>/dev/null
    wait 2>/dev/null
}

FAIL=0
for m in $MODES; do
    REDS=""; do_live=0; do_far=0
    case "$m" in   # want: the checks that must be red; items: the lines of U that must be
        plain)                  cf="";     want="";        items=""; do_live="$LIVE"; do_far="$LIVE" ;;
        SWIM_NC_SAME_HELPERS)   cf="-D$m"; want="U F2";    items="h1 h3"; do_far="$LIVE" ;;
        SWIM_NC_SAME_START)     cf="-D$m"; want="U";       items="h3" ;;
        SWIM_NC_ASK_DEAD)       cf="-D$m"; want="U";       items="h4" ;;
        SWIM_NC_ASK_TARGET)     cf="-D$m"; want="U";       items="h5" ;;
        SWIM_NC_NO_ACK_RELAY)   cf="-D$m"; want="U L1 L2"; items="r1 r2"; do_live="$LIVE" ;;
        SWIM_NC_ACKR_ONE)       cf="-D$m"; want="U";       items="r2" ;;
        SWIM_NC_ACKR_NO_EXPIRE) cf="-D$m"; want="U";       items="x1" ;;
        SWIM_NC_ACKR_ANY_SRC)   cf="-D$m"; want="U";       items="s1" ;;
        SWIM_NC_ACKR_NO_DRAIN)  cf="-D$m"; want="U";       items="d1" ;;
        UNIT7)                  cf="-DSWIM_NC_ACKR_ONE -DSWIM_NC_ACKR_NO_EXPIRE -DSWIM_NC_ACKR_ANY_SRC -DSWIM_NC_ACKR_NO_DRAIN -DSWIM_NC_SAME_START -DSWIM_NC_ASK_DEAD -DSWIM_NC_ASK_TARGET"
                                want="U"; items="r2 x1 s1 d1 h3 h4 h5" ;;
        *) echo "[swim-indirect] unknown mode $m"; FAIL=1; continue ;;
    esac
    [ "$do_live$do_far" = 00 ] && want="${want%% *}"
    if ! build "$m" "$cf"; then echo "[swim-indirect] $m build FAIL"; tail -20 "$WORK/$m/build.log"; FAIL=1; continue; fi
    unit "$m"
    [ "$do_live" = 1 ] && live "$m"
    [ "$do_far" != 0 ] && far "$m"
    if [ "$m" = plain ]; then
        [ -z "$REDS" ] || { echo "[swim-indirect] plain red:$REDS"; FAIL=1; }
        continue
    fi
    for w in $want; do
        case " $REDS " in
            *" $w "*) echo "[swim-indirect] $m turns $w red (as it must)" ;;
            *) echo "[swim-indirect] $m does NOT turn $w red"; FAIL=1 ;;
        esac
    done
    for it in $items; do
        if grep -aq "^\[swim-ackr\] RED  $it " "$WORK/$m/unit.log"; then
            echo "[swim-indirect] $m turns U $it red (as it must)"
        else
            echo "[swim-indirect] $m does NOT turn U $it red"; FAIL=1
        fi
    done
done
if [ "$FAIL" = 0 ]; then echo "[swim-indirect] ALL PASS"; exit 0; fi
echo "[swim-indirect] RED"; exit 1
