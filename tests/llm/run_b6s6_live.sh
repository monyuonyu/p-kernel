#!/bin/bash
# ---------------------------------------------------------------------------
# run_b6s6_live.sh - B6S6-LIVE (research/b6s6-live.md §2-3): on the product
# path (the live B5 round, st_region_round), do 4 nodes on the same 1.5 MB
# shelf score better than 1 node at the same number of DMN passes?
# Per shelf (a = text [0, 1.5 MB), b = [1.5 MB, 3 MB)) one session runs every
# arm at once (the box throttles: no A/B across time):
#   A1  1 node, no relay (no round)
#   A4  4 nodes on their own relay, PKERNEL_B5_ROUND_S = the round
#   NS  the same with -DB6S6_NC_NO_SHARD (every node from window 0)
#   NR  4 nodes on their own relay, no round
# Every node: tier M, -DST_DMN_INTERVAL=2 -DB6L_TEST_HOOK, the shelf placed as
# ns1_corpus.bin (b6l_mkshelf.py; the product's shelf_load reads it), and
# PKERNEL_B6L_PASSES=N: at its N-th DMN pass it scores b1_held (and gen_held
# when given). The session ends when every node said its b1_held line (or the
# timeout); b6l_check.py judges the logs.
# Env: B6L_TEXT (/build/b6c/full6/train.txt), B6L_GEN (gen_held.txt beside it,
#   optional), B6L_PASSES (20000), B6L_ROUND (600), B6L_SHELVES ("a b"),
#   B6L_ARMS ("A1 A4 NS NR"), B6L_TMO (21600 s per session), B6L_PORT (7631),
#   B6L_OUT (logs kept there; default a temp dir removed at the end),
#   B6L_SMOKE=1: N 600, round 60, arms A1 A4, shelf a, timeout 1800.
#   B6L_LIVE2=1 (research/b6s6-live2.md §2): round 900, arms A1 A1b A4 NS NR,
#   A1b = 1 node with PKERNEL_B6L_SEED=B6L_SEED1 (0x0B6E1), NR = 1 node, the
#   judge with --live2 (V2, NC, the seed and NR PREs). With B6L_SMOKE=1 the
#   arms are A1 A1b A4.
# Output "[b6l-live] ...", the judge's lines, and its verdict (exit = judge's).
# Rebuilds boot/linux* and cleans it afterwards.
# ---------------------------------------------------------------------------
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
TEXT="${B6L_TEXT:-/build/b6c/full6/train.txt}"
GEN="${B6L_GEN:-$(dirname "$TEXT")/gen_held.txt}"
L2="${B6L_LIVE2:-0}"
SEED1="${B6L_SEED1:-0x0B6E1}"
if [ "${B6L_SMOKE:-0}" = 1 ]; then
    N="${B6L_PASSES:-600}"; P="${B6L_ROUND:-60}"; SHELVES="${B6L_SHELVES:-a}"
    A="A1 A4"; [ "$L2" = 1 ] && A="A1 A1b A4"
    ARMS="${B6L_ARMS:-$A}"; TMO="${B6L_TMO:-1800}"
else
    R=600; A="A1 A4 NS NR"; [ "$L2" = 1 ] && { R=900; A="A1 A1b A4 NS NR"; }
    N="${B6L_PASSES:-20000}"; P="${B6L_ROUND:-$R}"; SHELVES="${B6L_SHELVES:-a b}"
    ARMS="${B6L_ARMS:-$A}"; TMO="${B6L_TMO:-21600}"
fi
NRN=4; [ "$L2" = 1 ] && NRN=1
PORT0="${B6L_PORT:-7631}"
HELD="$HERE/b1_held.txt"
[ -f "$GEN" ] && HELD="$HELD:$GEN"
[ -f "$TEXT" ] || { echo "[b6l-live] no text $TEXT"; exit 2; }
WORK="$(mktemp -d /tmp/b6l.XXXXXX)"
OUT="${B6L_OUT:-$WORK/out}"
mkdir -p "$OUT"
PIDS=""
cleanup() {
    for p in $PIDS; do kill -9 "$p" 2>/dev/null; done
    wait 2>/dev/null
    make -C "$BOOT" clean >/dev/null 2>&1
    rm -rf "$WORK/run" "$WORK/pk-"* "$WORK"/*.fifo
    [ -n "${B6L_OUT:-}" ] && rm -rf "$WORK"
}
trap cleanup EXIT

build() {  # <name> <cflags>
    make -C "$BOOT" clean >/dev/null 2>&1
    make -C "$BOOT" -j3 EXTRA_CFLAGS="$2" > "$WORK/build-$1.log" 2>&1 \
        || { echo "[b6l-live] build $1 FAIL"; tail -20 "$WORK/build-$1.log"; exit 2; }
    cp "$BOOT/p-kernel" "$WORK/pk-$1"
}
CF="-DB6L_TEST_HOOK -DST_DMN_INTERVAL=2"
build plain "$CF"
case " $ARMS " in *" NS "*) build ns "$CF -DB6S6_NC_NO_SHARD" ;; esac
make -C "$BOOT" clean >/dev/null 2>&1
[ -x "$ROOT/relay/relay" ] || make -C "$ROOT/relay" >/dev/null || exit 2
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN

node() {  # <arm> <shelf> <k> <bin> <port or -> <round or -> [seed]
    local d="$WORK/run/$1-$2-n$3"
    mkdir -p "$d/pfs"
    cp "$WORK/shelf-$2.bin" "$d/pfs/ns1_corpus.bin"
    mkfifo "$d/in.fifo"
    local relay="" round=""
    [ "$5" != - ] && relay="PKERNEL_RELAY=127.0.0.1:$5 PKERNEL_NODE_ID=$3 PKERNEL_AUTONET=1"
    [ "$6" != - ] && round="PKERNEL_B5_ROUND_S=$6"
    [ -n "${7:-}" ] && round="$round PKERNEL_B6L_SEED=$7"
    # shellcheck disable=SC2086
    env $relay $round PKERNEL_PFS_DIR="$d/pfs" PKERNEL_DEVICE_TIER=M \
        PKERNEL_B6L_PASSES="$N" PKERNEL_B6L_HELD="$HELD" \
        "$WORK/pk-$4" < "$d/in.fifo" > "$OUT/$1-$2-n$3.log" 2>&1 &
    PIDS="$PIDS $!"
    LOGS="$LOGS $OUT/$1-$2-n$3.log"
    exec {fd}<>"$d/in.fifo"        # keep stdin open (the node lives until killed)
}

for s in $SHELVES; do
    case "$s" in a) off=0 ;; b) off=1572864 ;; *) echo "[b6l-live] bad shelf $s"; exit 2 ;; esac
    python3 "$HERE/b6l_mkshelf.py" "$TEXT" "$off" "$WORK/shelf-$s.bin" | sed 's/^/[b6l-live] /'
    RELAYS=""; port=$PORT0; want=0; LOGS=""
    echo "[b6l-live] shelf $s: arms $ARMS, N $N passes, round $P s, start $(date -Is)"
    for arm in $ARMS; do
        case "$arm" in
            A1) node A1 "$s" 1 plain - -; want=$((want + 1)) ;;
            A1b) node A1b "$s" 1 plain - - "$SEED1"; want=$((want + 1)) ;;
            A4|NS|NR)
                "$ROOT/relay/relay" -p "$port" > "$OUT/relay-$arm-$s.log" 2>&1 &
                RELAYS="$RELAYS $!"; PIDS="$PIDS $!"; sleep 1
                bin=plain; [ "$arm" = NS ] && bin=ns
                rnd=$P; [ "$arm" = NR ] && rnd=-
                cnt=4; [ "$arm" = NR ] && cnt=$NRN
                for k in $(seq 1 "$cnt"); do node "$arm" "$s" "$k" "$bin" "$port" "$rnd"; done
                want=$((want + cnt)); port=$((port + 1)) ;;
            *) echo "[b6l-live] bad arm $arm"; exit 2 ;;
        esac
    done
    t0=$(date +%s); got=0
    while [ $(( $(date +%s) - t0 )) -lt "$TMO" ]; do
        # this run's logs only: a kept B6L_OUT holds scored logs of other arms
        # shellcheck disable=SC2086
        got=$(grep -al '^\(p-kernel> \)*\[b6l-held\] file=b1_held.txt' $LOGS 2>/dev/null | wc -l)
        [ "$got" -ge "$want" ] && break
        sleep 20
    done
    echo "[b6l-live] shelf $s: $got of $want nodes scored in $(( $(date +%s) - t0 )) s ($(date -Is)); load $(cut -d' ' -f1-3 /proc/loadavg)"
    for p in $PIDS; do kill -9 "$p" 2>/dev/null; done
    wait 2>/dev/null
    PIDS=""
    rm -rf "$WORK/run"
    for f in "$OUT"/*-"$s"-n*.log; do tr -d '\r' < "$f" > "$f.t" && mv "$f.t" "$f"; done
done
ja=$(echo $ARMS | tr ' ' ','); js=$(echo $SHELVES | tr ' ' ',')
J2=""; [ "$L2" = 1 ] && J2="--live2"
python3 "$HERE/b6l_check.py" "$OUT" --passes "$N" --arms "$ja" --shelves "$js" $J2
rc=$?
echo "[b6l-live] logs in $OUT"
exit $rc
