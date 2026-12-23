#!/bin/bash
# tests/unbounded/run_n4_hier.sh — N4 (region of regions), the first test
# (docs/architecture/30-module/research/n4-hier.md §3, §4, §6). Written
# before the two-stage GLOBAL: on master H1 and H2n are red, H2 is green.
#
#   relay + 12 hosted nodes PKERNEL_NODE_ID 1..12 (ids 0..11),
#   PKERNEL_RTT_ZONE_SIZE=4 with a 200 ms synthetic penalty across zones
#   (samples/11 does the same) => 3 regions {0..3} {4..7} {8..11},
#   coordinators 0, 4, 8. Every node has the stop key K1 (seed 90). A signed
#   stop (K1, epoch 7) is pasted into node id 2 (not a coordinator).
#   P0  the 12 nodes are up and alive at the end
#   P1  3 regions: every node's last "[region] id=" is the lowest id of its
#       zone (else the test does not measure N4 and says so)
#   H1  thinning: id 2's far_msgs ([locality] of `kdds`) does not grow from
#       just before the paste to the end (a node that is not a gateway sends
#       no GLOBAL frame to another region; master sends to all 8 directly)
#   H2  delivery: within 30 s of the paste every other node logs
#       "[stop] network command accepted" and is "stopped 1 ... epoch 7"
#   H2n once, by number (audit-265 condition 1: swarm/stop is re-driven every
#       2 s and a repeat is refused silently, so "stopped" cannot show a
#       duplicate): every node's `kdds` prints "[n4] ... fwd_max=F" with
#       F <= 1 = no gateway sent the same (origin, seq) 0x02 frame onward
#       more than once. Master has no [n4] line => red
#   G1..G3 (gateways learn of each other, research/n4-gw.md): see below
# Negative controls for the build round (n4-hier.md §3): -DN4_NC_FLAT => H1
# red; -DN4_NC_NO_DEDUP => H2n red.
# Builds boot/linux* with -DSWARM_STOP_TEST_SIGN plus N4H_CFLAGS (and cleans
# it afterwards) unless N4H_KERNEL names a binary built with that flag.
# Env: N4H_KERNEL, N4H_CFLAGS, N4H_PORT (7781), N4H_N (12, a multiple of 4),
#      N4H_TAU (150 ms), N4H_PENALTY (200 ms), N4H_LOGDIR (keep logs).
# Output: "[n4-hier] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
BUILT=0
if [ -n "${N4H_KERNEL:-}" ]; then KERNEL="$N4H_KERNEL"
else
    make -C "$BOOT" clean > /dev/null 2>&1
    make -C "$BOOT" -j2 EXTRA_CFLAGS="-DSWARM_STOP_TEST_SIGN ${N4H_CFLAGS:-}" > /tmp/n4_hier.build.log 2>&1 \
        || { echo "[n4-hier] build FAIL"; tail -20 /tmp/n4_hier.build.log; exit 1; }
    KERNEL="$BOOT/p-kernel"; BUILT=1
fi
[ -x "$KERNEL" ] || { echo "[n4-hier] FATAL: no kernel at $KERNEL"; exit 1; }
RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
[ -x "$RELAY" ] || { echo "[n4-hier] FATAL: no relay"; exit 1; }
N="${N4H_N:-12}"; PORT="${N4H_PORT:-7781}"; ZS=4
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
export PKERNEL_RTT_ZONE_SIZE=$ZS PKERNEL_RTT_ZONE_PENALTY="${N4H_PENALTY:-200}"
export PKERNEL_REGION_TAU_MS="${N4H_TAU:-150}"
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_PFS_DIR PKERNEL_PFS_BACKEND PKERNEL_SUPERNODE \
      PKERNEL_NODE_SEED PKERNEL_NODE_WIDE PKERNEL_N2C_TEST_WIDE0
d=$(mktemp -d); PIDS=""
cleanup() {
    kill $PIDS 2>/dev/null; wait 2>/dev/null
    [ "$BUILT" = 1 ] && make -C "$BOOT" clean > /dev/null 2>&1
    rm -rf "$d"
}
trap cleanup EXIT
REDS=""
res() { echo "[n4-hier] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
clean() { tr -d '\r' < "$d/l$1.log" | sed 's/^\(p-kernel> \)*//'; }

# the signed stop (a throwaway node, no network): K1 = seed 90, epoch 7
mkdir -p "$d/sign"
printf 'stop sign 1 7 90\nexit\n' \
    | timeout 120 env PKERNEL_NODE_ID=99 PKERNEL_PFS_DIR="$d/sign" "$KERNEL" 2>&1 | tr -d '\r' > "$d/sign.log"
K1=$(grep -a '^\[stop\] pk ' "$d/sign.log" | sed -n 1p | awk '{print $3}')
CMD=$(grep -a '^\[stop\] cmd ' "$d/sign.log" | sed -n 1p | awk '{print $3}')
if [ "${#K1}" != 64 ] || [ "${#CMD}" != 216 ]; then
    echo "[n4-hier] RED: could not make the signed command (kernel built without -DSWARM_STOP_TEST_SIGN?)"; exit 1
fi

"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & PIDS="$!"
sleep 1
NPID=()
for i in $(seq 1 "$N"); do
    mkfifo "$d/f$i"
    env PKERNEL_NODE_ID="$i" PKERNEL_AUTONET=1 PKERNEL_RELAY="127.0.0.1:$PORT" \
        timeout 600 "$KERNEL" < "$d/f$i" > "$d/l$i.log" 2>&1 &
    NPID[$i]=$!; PIDS="$PIDS $!"
    eval "exec $((i + 10))<>\"\$d/f\$i\""
done
up=0
for i in $(seq 1 "$N"); do wait_for "$d/l$i.log" 'P1 replication ready' 90 && up=$((up + 1)); done
for i in $(seq 1 "$N"); do printf 'stop key %s\n' "$K1" >&$((i + 10)); done

# P1: wait (up to 120 s) until every node names its zone's lowest id
want() { echo $(( ( ($1 - 1) / ZS ) * ZS )); }
lastid() { clean "$1" | grep -a '^\[region\] id=' | tail -1 | grep -oE 'id=[0-9]+' | cut -d= -f2; }
t=0; ok=0
while [ "$t" -lt 120 ]; do
    for i in $(seq 1 "$N"); do printf 'region\n' >&$((i + 10)); done
    sleep 3; t=$((t + 3))
    ok=0
    for i in $(seq 1 "$N"); do [ "$(lastid "$i")" = "$(want "$i")" ] && ok=$((ok + 1)); done
    [ "$ok" = "$N" ] && break
done
coords="$(for i in $(seq 1 "$N"); do lastid "$i"; done | sort -n | uniq -c | tr '\n' ' ' | tr -s ' ')"
if [ "$ok" = "$N" ]; then res P1 PASS "3 regions after ${t}s: $coords"
else res P1 FAIL "$ok of $N name their zone's lowest id after ${t}s: $coords (not measuring N4)"; fi

# G1..G3 (research/n4-gw.md §4, added 12-09 with the 0x03 announcement):
# after P1, `kdds` on all, 25 s (2.5 announcement periods), `kdds` again.
#   G1 every coordinator's last "[n4] ... gw=" lists the other two
#      coordinators, not stale (no "?")
#   G2 no ordinary node sent an announcement to another region in the window
#      (ann_far does not grow; before the regions form every node is its own
#      gateway for a while, so the count is read as a difference)
#   G3 ordinary nodes passed announcements on to their gateway (the sum of
#      their ann_fwd > 0); -DN4_NC_GW_NOFWD => G3 red
n4f() { clean "$1" | grep -a '^\[n4\] ' | tail -1 | grep -oE "$2=[0-9]+" | cut -d= -f2; }
for i in $(seq 1 "$N"); do printf 'kdds\n' >&$((i + 10)); done; sleep 2
declare -A AF0
for i in $(seq 1 "$N"); do AF0[$i]="$(n4f "$i" ann_far)"; done
sleep 25
for i in $(seq 1 "$N"); do printf 'kdds\n' >&$((i + 10)); done; sleep 2
g1bad=""; g2bad=""; fwd=0
for i in $(seq 1 "$N"); do
    me=$((i - 1)); co="$(want "$i")"
    if [ "$me" = "$co" ]; then
        gl="$(clean "$i" | grep -a '^\[n4\] ' | tail -1 | grep -oE 'gw=[^ ]*' | cut -d= -f2)"
        for o in $(seq 0 "$ZS" $((N - 1))); do
            [ "$o" = "$me" ] && continue
            echo ",$gl," | grep -q ",$o," || g1bad="$g1bad id$me:no-$o(gw=${gl:-none})"
        done
    else
        a0="${AF0[$i]:-}"; a1="$(n4f "$i" ann_far)"
        if [ -z "$a0" ] || [ -z "$a1" ]; then g2bad="$g2bad id$me:no-[n4]"
        elif [ "$a1" != "$a0" ]; then g2bad="$g2bad id$me:$a0->$a1"; fi
        f="$(n4f "$i" ann_fwd)"; fwd=$((fwd + ${f:-0}))
    fi
done
if [ -z "$g1bad" ]; then res G1 PASS "every coordinator knows the other two"
else res G1 FAIL "$g1bad"; fi
if [ -z "$g2bad" ]; then res G2 PASS "no ordinary node announced across regions in 25 s"
else res G2 FAIL "$g2bad"; fi
if [ "$fwd" -gt 0 ]; then res G3 PASS "ordinary nodes passed $fwd announcement(s) to their gateway"
else res G3 FAIL "no ordinary node passed an announcement on (ann_fwd sum 0)"; fi

# H1 and H2: paste the stop into id 2 (PKERNEL_NODE_ID 3)
S=3; FD=$((S + 10))
far() { clean "$1" | grep -a '^\[locality\] ' | tail -1 | grep -oE 'far_msgs=[0-9]+' | cut -d= -f2; }
printf 'kdds\n' >&$FD; sleep 2
F0="$(far "$S")"
printf 'stop in %s\n' "${CMD:0:72}" >&$FD; sleep 0.3
printf 'stop in %s\n' "${CMD:72:72}" >&$FD; sleep 0.3
printf 'stop in %s\n' "${CMD:144:72}" >&$FD; sleep 0.3
printf 'stop apply\n' >&$FD
wait_for "$d/l$S.log" 'stopped 1 local 0 signed 1 epoch 7' 20 || echo "[n4-hier] note: id 2 did not take the stop"
# one deadline for all (30 s each, one after another, let the last node take minutes)
DL=$(( $(date +%s) + 30 ))
while [ "$(date +%s)" -lt "$DL" ]; do
    [ "$(grep -al '\[stop\] network command accepted' "$d"/l*.log 2>/dev/null | grep -vc "/l$S\.log$")" -ge $((N - 1)) ] && break
    sleep 0.5
done
got=0; miss=""
for i in $(seq 1 "$N"); do
    [ "$i" = "$S" ] && continue
    if grep -aq '\[stop\] network command accepted' "$d/l$i.log"; then got=$((got + 1)); else miss="$miss id$((i - 1))"; fi
done
sleep 5
for i in $(seq 1 "$N"); do printf 'stop\nkdds\n' >&$((i + 10)); done
sleep 3
F1="$(far "$S")"
if [ -z "$F0" ] || [ -z "$F1" ]; then res H1 FAIL "no [locality] line on id 2 (before ${F0:-none}, after ${F1:-none})"
elif [ "$F1" = "$F0" ]; then res H1 PASS "id 2 far_msgs $F0 -> $F1"
else res H1 FAIL "id 2 far_msgs $F0 -> $F1 (+$((F1 - F0)) GLOBAL frames sent straight to other regions)"; fi
st() { clean "$1" | grep -a '^\[stop\] stopped ' | tail -1; }
nst=0
for i in $(seq 1 "$N"); do st "$i" | grep -q 'stopped 1 local 0 signed 1 epoch 7' && nst=$((nst + 1)); done
if [ "$got" = "$((N - 1))" ] && [ "$nst" = "$N" ]; then res H2 PASS "all $((N - 1)) others accepted within 30 s, $nst of $N stopped"
else res H2 FAIL "accepted $got of $((N - 1))${miss:+ (missing$miss)}, stopped $nst of $N"; fi

# H2n: [n4] fwd_max <= 1 on every node
bad=""; none=""
for i in $(seq 1 "$N"); do
    L="$(clean "$i" | grep -a '^\[n4\] ' | tail -1)"
    fm="$(echo "$L" | grep -oE 'fwd_max=[0-9]+' | cut -d= -f2)"
    if [ -z "$fm" ]; then none="$none id$((i - 1))"
    elif [ "$fm" -gt 1 ]; then bad="$bad id$((i - 1))=$fm"; fi
done
if [ -n "$none" ]; then res H2n FAIL "no [n4] fwd_max line on$none"
elif [ -n "$bad" ]; then res H2n FAIL "a frame sent onward more than once:$bad"
else res H2n PASS "fwd_max <= 1 on all $N"; fi

alive=0
for i in $(seq 1 "$N"); do kill -0 "${NPID[$i]}" 2>/dev/null && alive=$((alive + 1)); done
if [ "$up" = "$N" ] && [ "$alive" = "$N" ]; then res P0 PASS "$N up, $N alive"
else res P0 FAIL "up $up, alive $alive of $N"; fi
for i in $(seq 1 "$N"); do echo "[n4-hier] note id$((i - 1)): $(clean "$i" | grep -a '^\[locality\] ' | tail -1)"; done
for i in $(seq 1 "$N"); do eval "exec $((i + 10))>&-"; done
if [ -n "${N4H_LOGDIR:-}" ]; then mkdir -p "$N4H_LOGDIR"; cp "$d"/*.log "$N4H_LOGDIR"/; fi
if [ -z "$REDS" ]; then echo "[n4-hier] ALL PASS"; exit 0; fi
echo "[n4-hier] RED:$REDS"; exit 1
