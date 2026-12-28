#!/bin/bash
# ===========================================================================
# run_ark_post_live.sh - K1 of 30-module/research/ark-keys-recovery.md: the
# written-down key alone (64 hex) brings the records back. Before, `ark rec restore`
# also wanted the id of the newest sealed index, which changes with every version and
# was shown only on the broken device.
# Relay + A (node 0, the owner), B C D (1 2 3, devices A has pinned and that pinned A).
# The lines (fixed before the code, 2026-12-27):
#  S1  A writes three records and breaks. A2 has the 64 hex and nothing else: `ark key
#      import`, `ark key back`, `ark rec restore` (no id): three records, A's sums
#  S2  on the way there: B's signpost is damaged on its disk (skipped, said so), C was
#      off since the first record (its signpost is an older one: heard, not taken)
#  S3  A2 writes a fourth record and breaks; A3 does the same three commands: four
#      records (a signpost of the second device is found, though it counts anew)
#  S4  D, another person with its own ark key, says `ark key back` and is given none
# Build with -DARK_CUST_TEST_CLOCK (the custody task looks every 2 s, not every minute).
# Negatives (ARK_POST_EXPECT_RED): -DARK_POST_NC_NO_SEND, -DARK_POST_NC_FIRST (the first
# signpost heard is taken).
# Usage: tests/host/run_ark_post_live.sh (ARK_POST_BIN: default boot/linux_x86_64/p-kernel)
# Output: [ark-post-live] ALL PASS (0) / RED (1); with ARK_POST_EXPECT_RED: NC RED
# as expected (0) / NC FAIL (1). ~2 min.
# ===========================================================================
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BIN="${ARK_POST_BIN:-$ROOT/boot/linux_x86_64/p-kernel}"
[ -x "$BIN" ] || { echo "[ark-post-live] FAIL: no binary $BIN"; exit 1; }
d=$(mktemp -d)
PA=; PB=; PC=; PD=; RP=
trap 'if [ -n "${ARK_POST_KEEP:-}" ]; then cp -r "$d" "$ARK_POST_KEEP"; fi; kill $PA $PB $PC $PD $RP 2>/dev/null; rm -rf "$d"' EXIT
bad=""
say() { echo "[ark-post-live] $1"; }
clean() { tr -d '\r' < "$1" | sed 's/^\(p-kernel> \)*//'; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
count() { clean "$1" | grep -acE "$2"; }
wait_more() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do [ "$(count "$1" "$2")" -gt "$4" ] && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
red() { bad="$bad $1"; say "FAIL $1: $2"; }
ok()  { say "PASS $1: $2"; }
RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
PORT="${ARK_POST_PORT:-7775}"
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & RP=$!
sleep 1
node() {  # <id> <tag>
    exec env PKERNEL_NODE_ID="$1" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$d/d$2" \
        PKERNEL_RELAY="127.0.0.1:$PORT" timeout 700 "$BIN" < "$d/f$2" >> "$d/l$2.log" 2>&1
}
up() { local n; n=$(count "$d/l$1.log" 'P2 version DAG ready'); wait_more "$d/l$1.log" 'P2 version DAG ready' 90 "$(( ${2:-0} > n ? n : ${2:-0} ))"; }
stop() { kill "$1" 2>/dev/null; wait "$1" 2>/dev/null; }
for t in a b c d a2 a3; do mkdir -p "$d/d$t"; mkfifo "$d/f$t"; : > "$d/l$t.log"; done
node 1 a & PA=$!; exec 7<>"$d/fa"
node 2 b & PB=$!; exec 8<>"$d/fb"
node 3 c & PC=$!; exec 9<>"$d/fc"
node 4 d & PD=$!; exec 6<>"$d/fd"
for t in a b c d; do up $t; done
sleep 8
for f in 8 9 6; do echo "ark rec new 1 mine" >&$f; done
wrote() { echo "$2" >&"$1"; wait_more "$3" '\[ark-rec\] (new|set) no=' 20 "$4"; }
sums() {  # <fd> <log> <n>: the sums of records 0..n-1, "no len sha" a line
    local i; for i in $(seq 0 $(($3 - 1))); do echo "ark rec sum $i" >&"$1"; done
    wait_for "$2" "\\[ark-rec\\] sum no=$(($3 - 1)) " 20
    clean "$2" | grep -aoE '\[ark-rec\] sum no=[0-9]+ seq=[0-9]+ len=[0-9]+ sha256=[0-9a-f]{64}' | sed 's/seq=[0-9]* //' | sort -u; }
synced() { local n; n=$(count "$2" '\[ark-rec\] sync (done|:)'); echo "ark rec sync" >&"$1"; wait_more "$2" '\[ark-rec\] sync (done|:)' 90 "$n"; }

wrote 7 "ark rec new 1 the first day kq2v" "$d/la.log" 0
for p in 1 2 3; do echo "ark peer ask $p" >&7; wait_for "$d/la.log" "\\[ark-peer\\] ask $p: " 30; done
for f in 8 9 6; do echo "ark peer ask 0" >&$f; done
for t in b c d; do wait_for "$d/l$t.log" '\[ark-peer\] ask 0: ' 30; done
wait_for "$d/lc.log" '\[ark-post\] kept node=0 ' 20
stop "$PC"; PC=                                            # C knows the first record only
wrote 7 "ark rec new 1 the second day" "$d/la.log" 1
wrote 7 "ark rec new 1 the third day, a little longer than the others" "$d/la.log" 2
synced 7 "$d/la.log"
SA=$(sums 7 "$d/la.log" 3)
sleep 5                                                    # two looks of the custody task
KEY=$(od -An -v -tx1 "$d/da/ark.key" | tr -d ' \n')
stop "$PA"; PA=
stop "$PB"; PB=
# one byte of the sealed part of every signpost B holds
hurt=$(python3 - "$d/db/ark.posts" <<'PY'
import sys
b = bytearray(open(sys.argv[1], 'rb').read())
HEAD, MAX = 12, 64                     # ark_post.c: post_file {magic, n, stamp, e[POST_MAX]}; an entry ends with the blob's tag
ENT, rest = divmod(len(b) - HEAD, MAX)
n = int.from_bytes(b[4:8], 'little')
assert rest == 0 and 0 < n <= MAX
for i in range(n): b[HEAD + (i + 1) * ENT - 1] ^= 1
open(sys.argv[1], 'wb').write(b)
print(n)
PY
)
[ -n "$hurt" ] || say "the damage was not done: ark.posts has another shape"
nb=$(count "$d/lb.log" 'P2 version DAG ready'); nc=$(count "$d/lc.log" 'P2 version DAG ready')
node 2 b & PB=$!; node 3 c & PC=$!
wait_more "$d/lb.log" 'P2 version DAG ready' 60 "$nb"; wait_more "$d/lc.log" 'P2 version DAG ready' 60 "$nc"

revive() {  # <tag>: a new device under A's number with the 64 hex: the three commands
    local l="$d/l$1.log" p i n
    node 1 "$1" & PA=$!; exec 7<>"$d/f$1"
    wait_for "$l" 'P2 version DAG ready' 90
    echo "ark key import $KEY" >&7; wait_for "$l" '\[ark-key\] import ' 20
    for p in 1 2 3; do                                     # until each has answered (just started)
        for i in 1 2 3 4 5 6; do
            grep -aq "\[ark-back\] node $p: knows" "$l" && break
            n=$(count "$l" '\[ark-back\] done '); echo "ark key back $p" >&7
            wait_more "$l" '\[ark-back\] (done |no )|usage' 12 "$n" || break 2
        done
    done
    echo "ark rec restore" >&7
    wait_for "$l" '\[ark-rec\] (restore (done|error|cannot)|error)' 60
    clean "$l" | grep -aE '^\[ark-(post|rec)\]' | sed "s/^/    $1: /" | cut -c1-150; }

# S1, S2
revive a2
S2=$(sums 7 "$d/la2.log" 3)
if [ "$(echo "$SA" | grep -c sha256)" = 3 ] && [ "$SA" = "$S2" ]; then ok S1 "the 64 hex alone brought the three records back"
else red S1 "a='$(echo "$SA" | cut -c1-60 | tr '\n' '|')' a2='$(echo "$S2" | cut -c1-60 | tr '\n' '|')'"; fi
if [ -n "$hurt" ] && [ "$(count "$d/la2.log" '\[ark-post\] node 1: .*does not open')" -ge 1 ] && [ "$(count "$d/la2.log" '\[ark-post\] node 2: .*nrec=1 ')" -ge 1 ]; then
    ok S2 "a damaged signpost was skipped, an older one heard"
else red S2 "$(clean "$d/la2.log" | grep -a '\[ark-post\]' | tr '\n' '|')"; fi

# S4
n=$(count "$d/ld.log" '\[ark-back\] done '); echo "ark key back 1" >&6; wait_more "$d/ld.log" '\[ark-back\] done ' 20 "$n"
if [ "$(count "$d/ld.log" '\[ark-back\] node 1: does not know')" -ge 1 ] && [ "$(count "$d/ld.log" '\[ark-post\] node ')" = 0 ]; then ok S4 "D was given no signpost"
else red S4 "$(clean "$d/ld.log" | grep -aE '\[ark-(back|post)\]' | tail -2 | tr '\n' '|')"; fi

# S3
wrote 7 "ark rec new 1 the fourth day, on the second device" "$d/la2.log" 0
synced 7 "$d/la2.log"
echo "ark rec sum 3" >&7; wait_for "$d/la2.log" '\[ark-rec\] sum no=3 ' 20
SB=$(clean "$d/la2.log" | grep -aoE '\[ark-rec\] sum no=[0-9]+ seq=[0-9]+ len=[0-9]+ sha256=[0-9a-f]{64}' | sed 's/seq=[0-9]* //' | sort -u)
sleep 5
stop "$PA"; PA=
revive a3
S3=$(sums 7 "$d/la3.log" 4)
if [ "$(echo "$SB" | grep -c sha256)" = 4 ] && [ "$SB" = "$S3" ]; then ok S3 "the third device has all four, the second one's too"
else red S3 "a2='$(echo "$SB" | cut -c1-60 | tr '\n' '|')' a3='$(echo "$S3" | cut -c1-60 | tr '\n' '|')'"; fi

for f in 7 8 9 6; do echo "quit" >&$f 2>/dev/null; done
reds="$(echo $bad)"
if [ -n "${ARK_POST_EXPECT_RED:-}" ]; then
    if [ "$reds" = "$ARK_POST_EXPECT_RED" ]; then say "NC RED as expected ($reds)"; exit 0; fi
    say "NC FAIL: red on '$reds', want '$ARK_POST_EXPECT_RED'"; exit 1
fi
if [ -z "$reds" ]; then say "ALL PASS"; exit 0; fi
say "RED ($reds)"; exit 1
