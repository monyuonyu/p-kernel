#!/bin/bash
# ---------------------------------------------------------------------------
# run_selfc_proc.sh — [selfc-proc]: the supervisor of the self-built units and
# the names their records live under (arch/linux/selfc_proc.c, selfc.c;
# docs/architecture/50-evolution/selfc-ring3.md §1.4). One hosted Linux node
# per part, all parts at the same time, needs libtcc.
#
#   p1 deaths after the probation are counted over the respawns of a version,
#      the back-off doubles, and a second death soon after a respawn is not a
#      death in probation (it was BAD at once, and the count never passed 1)
#   p2 `selfc retire` in the back-off: the unit does not come back
#   p3 a unit's kdds_sub works on a BEST_EFFORT and on a LATEST_ONLY topic
#      (the first always gave E_ID -18)
#   p4 ... and goes on after the supervisor was away for 6 s (a long shell command,
#      here SIGSTOP): the late reply was then read as the answer to the next request
#   p5 `selfc test` leaves no topic handle, no germ, no BAD mark by its own
#      SIGKILL, and `gate` (its unit) is not runnable without an adopt
#   p6 a node that is killed takes its germs with it
#   n1 the 66th save is version 66 and can be adopted (the head was looked for
#      from version 1, at most 64 back)
#   n2 a name longer than 11 characters is refused (it was cut: two units with
#      the same first 11 characters shared one source)
#   n4 two units whose names begin with the same 8 characters have a signature each
#   n3 a line longer than the shell's buffer is not run, nor is its rest
#   u1 a version marked BAD before `net` is still BAD after a restart with `net`
#
# Env: PROC_KERNEL (binary to test), PROC_LOGDIR (keep the logs), PROC_PORT
# (default 31100: a relay address where nothing listens).
# Without libtcc the test says SKIP (rc 0).
# ---------------------------------------------------------------------------
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BOOT="$ROOT/boot/linux_x86_64"
KERNEL="${PROC_KERNEL:-$BOOT/p-kernel}"
[ -x "$KERNEL" ] || make -C "$BOOT" >/dev/null || exit 1
PORT="${PROC_PORT:-31100}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
LOGDIR="${PROC_LOGDIR:-$WORK}"
mkdir -p "$LOGDIR"
export PKERNEL_GALAXY=0
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_SEED \
      PKERNEL_NODE_ID PKERNEL_NODE_WIDE PKERNEL_PFS_DIR PKERNEL_AUTONET

# --- one node, driven by a fifo (each part runs in its own subshell) --------
start() {    # start <tag> [VAR=value...]
    LOG="$LOGDIR/proc-$1.log"; mkfifo "$WORK/f-$1"; : > "$LOG"
    env "${@:2}" "$KERNEL" < "$WORK/f-$1" > "$LOG" 2>&1 & KP=$!
    exec 7<>"$WORK/f-$1"
    waitre 'Type .help. for commands' 20
}
say()  { printf '%s\n' "$1" >&7; }
out()  { tr -d '\r' < "$LOG"; }
waitre() {   # waitre <ERE> <seconds> [<count>]
    local t=0
    while [ "$t" -lt $(($2 * 10)) ]; do
        [ "$(out | grep -acE -- "$1")" -ge "${3:-1}" ] && return 0
        sleep 0.1; t=$((t + 1))
    done
    echo "  (${LOG##*/}: no line matching [$1] in $2 s)"; return 1
}
stop() {
    pkill -9 -P "$KP"      # also with a kernel from before p6
    say exit
    for _ in $(seq 30); do kill -0 "$KP" 2>/dev/null || break; sleep 0.1; done
    kill -9 "$KP" 2>/dev/null; exec 7>&-; wait "$KP" 2>/dev/null
}
germs() { pgrep -P "$KP" | wc -l; }
res()  { echo "[selfc-proc] $1 $2 $3"; }
verdict() { if [ "$2" = 1 ]; then res "$1" PASS "$3"; else res "$1" FAIL "$3"; fi; }

part_deaths() {
    start deaths
    say 'selfc save u long'; say 'selfc adopt u 1'; say 'selfc run u'
    waitre "germinated 'u'@1" 15; sleep 11           # past the 10 s probation
    local d ok=1
    pkill -SEGV -P "$KP"; waitre 'transient death 1/5 .* after 200ms' 5 || ok=0
    waitre '\[unit:u\] tick 1$' 5 2                  # it is up again
    pkill -SEGV -P "$KP"; waitre 'transient death 2/5 .* after 400ms' 5 || ok=0
    waitre '\[unit:u\] tick 1$' 5 3
    d=$(out | grep -aoE "transient death [0-9]/5|version 1 is BAD|unit 'u' DEAD" | tr '\n' ',')
    verdict p1-deaths "$ok" "[$d]"
    stop
}

part_retire() {
    start retire
    say 'selfc save u long'; say 'selfc adopt u 1'; say 'selfc run u'
    waitre "germinated 'u'@1" 15; sleep 11
    local g ok=0
    pkill -SEGV -P "$KP"
    # at once: the first back-off is 200 ms
    for _ in $(seq 500); do grep -aq 'transient death' "$LOG" && break; sleep 0.01; done
    say 'selfc retire u'; waitre "RETIRED 'u'" 5; sleep 2
    g=$(germs)
    out | grep -aq 'transient death' && [ "$g" = 0 ] && ok=1
    verdict p2-retire-backoff "$ok" "germs 2 s after a retire in the back-off: $g (want 0)"
    stop
}

part_orphan() {
    start orphan
    say 'selfc save u long'; say 'selfc adopt u 1'; say 'selfc run u'
    waitre "germinated 'u'@1" 15
    local g ok=0 left=0 p
    g=$(pgrep -P "$KP" | tr '\n' ' ')
    kill -9 "$KP"; wait "$KP" 2>/dev/null; sleep 1
    # a zombie (Z, init has not reaped it yet) is dead
    for p in $g; do case "$(ps -o stat= -p "$p")" in ""|Z*) ;; *) left=$((left + 1)); kill -9 "$p" ;; esac; done
    [ -n "$g" ] && [ "$left" = 0 ] && ok=1
    verdict p6-orphan "$ok" "germs of the killed node [$g] still alive: $left (want 0)"
    exec 7>&-
}

part_echo() {
    start echo
    say 'selfc save e echo'; say 'selfc adopt e 1'; say 'selfc run e'
    local ok=0 n m last
    waitre '\[unit:e\] echo [0-9]+ ok' 20 3 && ok=1
    verdict p3-sub "$ok" "[$(out | grep -aoE 'echo [0-9]+ (ok|bad.*)' | head -3 | tr '\n' ',')]"
    # the whole node stands still for 6 s, the germ goes on: a round (4 requests) times out
    ok=0; n=$(out | wc -l)
    kill -STOP "$KP"; sleep 6; kill -CONT "$KP"; sleep 5
    m=$(out | tail -n +"$n" | grep -ac 'echo [0-9]* bad')
    last=$(out | grep -aoE '\[unit:e\] echo [0-9]+ (ok|bad.*)' | tail -3)
    [ "$m" -ge 1 ] && [ "$(echo "$last" | grep -c ' ok$')" = 3 ] && ok=1
    verdict p4-late-reply "$ok" "rounds that timed out: $m, the last three [$(echo "$last" | tr '\n' ',')]"
    stop
}

part_selftest() {
    start selftest PKERNEL_PFS_DIR="$WORK/pt"
    say 'selfc test'; waitre '\[sign-fleet\] (PASS|FAIL)' 90; sleep 1
    local g h b r ok=0
    g=$(germs)
    say kdds; waitre 'pfs/ref  ' 10
    h=$(out | grep -acE '^ +[0-9]+ +unit/')
    # v2 of gate dies by design; v1 is only ever killed by the test itself
    b=$(out | grep -ac "unit 'gate' version 1 is BAD")
    say 'selfc run gate'; waitre "run 'gate'" 10
    r=$(out | grep -ac "REFUSING to run 'gate'")
    [ "$g" = 0 ] && [ "$h" = 0 ] && [ "$b" = 0 ] && [ "$r" = 1 ] && out | grep -aq '\[selfc-rollback\] PASS' && ok=1
    verdict p5-selftest-clean "$ok" "germs left $g, unit/ topics open $h, gate v1 BAD $b, run gate refused $r"
    stop
}

part_names() {
    start names PKERNEL_PFS_DIR="$WORK/pm"
    local i ok=0 v
    for i in $(seq 66); do say 'selfc save h long'; done
    waitre "object 'unit/h'" 40 66
    say 'selfc adopt h'; waitre "ADOPTED 'h'|not adopted" 10
    v=$(out | grep -aoE "ADOPTED 'h' version [0-9]+|no version [0-9]+" | tail -1)
    out | grep -aq "object 'unit/h' (version 66)" && [ "$v" = "ADOPTED 'h' version 66" ] && ok=1
    verdict n1-head "$ok" "[$(out | grep -aoE "object 'unit/h' \(version [0-9]+\)" | tail -1)] [$v]"
    say 'selfc save abcdefghijkX long'; say 'selfc save abcdefghijk'; say 'selfc adopt abcdefghijkX'
    say 'selfc adopt abcdefghijk'; waitre "ADOPTED 'abcdefghijk'" 10
    i=$(out | grep -ac 'unit name too long')
    v=$(out | grep -ac "ADOPTED 'abcdefghijkX'")
    ok=0; [ "$i" = 2 ] && [ "$v" = 0 ] && out | grep -aq "ADOPTED 'abcdefghijk' version 1 " && ok=1
    verdict n2-long-name "$ok" "refused $i of 2, adopted under the long name $v"
    for i in 1 2; do
        say "selfc save abcdefgh$i long"; say "selfc adopt abcdefgh$i"; say "selfc sign abcdefgh$i"
    done
    waitre 'signed unit manifest .* published' 15 2
    v=$(out | grep -aoE "signed unit manifest '[^']*' published" | sort -u | wc -l)
    ok=0; [ "$v" = 2 ] && ok=1
    verdict n4-sign-names "$ok" "names of the signature records of two units: $v (want 2)"
    # 8 + 119 characters fill the buffer; the rest was the next command
    say "pfs put $(printf 'x%.0s' $(seq 119))exit"; sleep 1
    say "pfs put $(printf 'y%.0s' $(seq 119))"; sleep 1
    ok=0; i=$(out | grep -ac 'line longer than 127 bytes: not run'); v=$(out | grep -ac '^\[pfs\] put len=')
    kill -0 "$KP" 2>/dev/null && [ "$i" = 1 ] && [ "$v" = 1 ] && ok=1
    verdict n3-long-line "$ok" "not run $i (want 1), stored $v (want the 119 of the second line only)"
    stop
}

part_node() {
    start node1 PKERNEL_NODE_ID=5 PKERNEL_PFS_DIR="$WORK/pn"
    say 'selfc save u crash'; say 'selfc try u'; waitre "'u' version 1 is BAD" 20; sleep 1; stop
    rm -f "$WORK/f-node2"
    start node2 PKERNEL_NODE_ID=5 PKERNEL_PFS_DIR="$WORK/pn" PKERNEL_AUTONET=1 \
        PKERNEL_RELAY="127.0.0.1:$PORT" PKERNEL_RELAY_AUTOFALLBACK=0
    waitre '\[net\] DRPC initialised' 20; say 'selfc adopt u'
    waitre "ADOPTED 'u'|adopt 'u': version 1 is BAD" 20
    local l ok=0; l=$(out | grep -aoE "ADOPTED 'u' version 1|adopt 'u': version 1 is BAD" | head -1)
    [ "$l" = "adopt 'u': version 1 is BAD" ] && ok=1
    verdict u1-same-node "$ok" "before net: BAD; with net: [$l]"
    stop
}

for p in deaths retire orphan echo selftest names node; do "part_$p" > "$WORK/r-$p" 2>&1 & done
wait
cat "$WORK"/r-*
if grep -aq 'no libtcc' "$LOGDIR/proc-deaths.log"; then
    echo "[selfc-proc] SKIP (this build has no libtcc)"; exit 0
fi
n=$(cat "$WORK"/r-* | grep -ac '^\[selfc-proc\] .* PASS')
if [ "$n" = 11 ]; then echo "[selfc-proc] ALL PASS"; exit 0; fi
echo "[selfc-proc] FAIL ($n of 11)"; exit 1
