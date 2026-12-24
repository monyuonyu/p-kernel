#!/bin/bash
# tests/host/run_teach_fanout.sh — [teach-fanout]: `mind teach` says it when the
# fact reached nobody (inbox #62-3, 2026-12-24).
#
# The line "[mind] published mind/teach ... (fanout N)" read as if the fact had
# been delivered also when N was 0 (no relay, or no peer in the region yet).
#   F1  one node whose relay does not exist teaches: the line says fanout 0 and
#       that nobody has it yet
#   F2  relay + two nodes, taught once the region has formed: the line says
#       fanout 1 and does not say that
# Falsifier -DMT_NC_FANOUT_PLAIN (the line as before) must turn F1 red, F2 green.
# Output: "[teach-fanout] <build> <check> PASS|FAIL", then ALL PASS or RED.
# TFO_MODES picks the builds, TFO_KERNEL=<binary> tests that binary alone.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET \
      PKERNEL_NODE_ID PKERNEL_NODE_SEED PKERNEL_PFS_DIR
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
export PKERNEL_GALAXY=0 PKERNEL_RELAY_AUTOFALLBACK=0 PKERNEL_REGION_TAU_MS=1000
WORK="$(mktemp -d /tmp/tfo.XXXXXX)"; PIDS=""
cleanup() { for p in $PIDS; do kill -9 "$p" 2>/dev/null; done; wait 2>/dev/null; rm -rf "$WORK"; }
trap cleanup EXIT
PORT="${TFO_PORT:-7661}"        # PORT: nobody listens; PORT+1: the relay
MODES="${TFO_MODES:-plain MT_NC_FANOUT_PLAIN}"
[ -n "${TFO_KERNEL:-}" ] && MODES="plain"
make -C "$ROOT/relay" >/dev/null 2>&1 || { echo "[teach-fanout] relay build FAIL"; exit 1; }
SAYS='nobody has it yet'
LINE='\[mind\] published mind/teach k=[0-9]+ v=[0-9]+ seq=[0-9]+ -> region [0-9]+ \(fanout [0-9]+\)'

waitn() {  # <file> <ERE> <n> <secs>: until n lines match
    local i=0
    while [ "$i" -lt "$(( $4 * 5 ))" ]; do
        [ "$(grep -acE "$2" "$1" 2>/dev/null)" -ge "$3" ] && return 0
        sleep 0.2; i=$((i + 1))
    done
    return 1
}
node() {  # <name> <id> <port>: starts it on $WORK/<name>.in, sets PID
    mkfifo "$WORK/$1.in"; mkdir -p "$WORK/$1.d"
    env PKERNEL_NODE_ID="$2" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$WORK/$1.d" PKERNEL_RELAY="127.0.0.1:$3" \
        "$BIN" < "$WORK/$1.in" > "$WORK/$1.log" 2>&1 &
    PID=$!; PIDS="$PIDS $PID"
}
r() { if [ "$3" = 1 ]; then echo "[teach-fanout] $1 $2 PASS $4"; else echo "[teach-fanout] $1 $2 FAIL $4"; REDS="$REDS $2"; fi; }

FAIL=0
for m in $MODES; do
    REDS=""; BIN="$WORK/$m.k"
    if [ -n "${TFO_KERNEL:-}" ]; then cp "$TFO_KERNEL" "$BIN"; else
        cf=""; [ "$m" = plain ] || cf="-D$m"
        make -C "$BOOT" clean >/dev/null 2>&1
        make -C "$BOOT" -j"${TFO_J:-4}" EXTRA_CFLAGS="$cf" > "$WORK/build.log" 2>&1 || { echo "[teach-fanout] $m build FAIL"; tail -20 "$WORK/build.log"; FAIL=1; continue; }
        cp "$BOOT/p-kernel" "$BIN"
    fi
    "$ROOT/relay/relay" -p "$((PORT + 1))" > /dev/null 2>&1 & RL=$!; PIDS="$PIDS $RL"
    sleep 0.5
    node "$m-s" 1 "$PORT";        S=$PID; exec 5<>"$WORK/$m-s.in"
    node "$m-a" 1 "$((PORT + 1))"; A=$PID; exec 6<>"$WORK/$m-a.in"
    node "$m-b" 2 "$((PORT + 1))"; B=$PID; exec 7<>"$WORK/$m-b.in"
    waitn "$WORK/$m-s.log" 'mind_net_task up' 1 60 || echo "[teach-fanout] $m note: the lone node is slow to come up"
    printf 'mind teach sky blue\n' >&5
    # the region forms after a probe round: teach until one line has fanout 1 (at most 6 facts)
    waitn "$WORK/$m-a.log" 'node 1 (discovered|recovered|-> ALIVE)' 1 60
    n=0
    for f in "sky blue" "fire warm" "sea deep" "snow white" "ink fresh" "sky green"; do
        n=$((n + 1)); sleep 3
        printf 'mind teach %s\n' "$f" >&6
        waitn "$WORK/$m-a.log" "$LINE" "$n" 40
        grep -aqE '\(fanout 1\)' "$WORK/$m-a.log" && break
    done
    waitn "$WORK/$m-s.log" "$LINE" 1 60
    l="$(grep -aE "$LINE" "$WORK/$m-s.log" | head -1 | tr -d '\r')"
    case "$l" in *"(fanout 0)"*"$SAYS"*) k=1 ;; *) k=0 ;; esac
    r "$m" F1 "$k" "($l)"
    l="$(grep -aE "$LINE" "$WORK/$m-a.log" | grep -a '(fanout 1)' | head -1 | tr -d '\r')"
    case "$l" in *"$SAYS"*) k=0 ;; *"(fanout 1)"*) k=1 ;; *) k=0 ;; esac
    r "$m" F2 "$k" "($l)"
    exec 5>&- 6>&- 7>&-
    kill -9 "$S" "$A" "$B" "$RL" 2>/dev/null; wait 2>/dev/null
    want=""; [ "$m" = plain ] || want=" F1"
    if [ "$REDS" = "$want" ]; then [ -z "$want" ] || echo "[teach-fanout] $m turns F1 red (as it must)"
    else echo "[teach-fanout] $m red:${REDS:- none}, wanted:${want:- none}"; FAIL=1; fi
done
if [ "$FAIL" = 0 ]; then echo "[teach-fanout] ALL PASS"; exit 0; fi
echo "[teach-fanout] RED"; exit 1
