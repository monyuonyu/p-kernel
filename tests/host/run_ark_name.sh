#!/bin/bash
# ===========================================================================
# tests/host/run_ark_name.sh - ark-handover.md 4e: a name the person gives to a
# device they know by its key ("Mom's phone"), kept on this node only (relay + 3
# nodes). Fixed before the code.
#  A (node 0, the page), B and C (nodes 1 2), each with an ark key.
#  N1  POST /ark/peer/name for a device whose key is not pinned: 409, nothing kept
#      (a name on a bare number would move to whoever takes the number)
#  N2  B and C pinned; "1 <name>" from the page: 200, GET /ark/heir/peers has the name
#      on 1 and none on 2, `ark peer list` says it on B's line, the number stays
#  N3  refused 400 and the old name stays: a newline inside, a broken UTF-8 byte, a
#      right-to-left override (U+202E), 49 bytes; `"` and `\` are taken and the JSON
#      still reads back the same name
#  N4  the heir = C's ark key, C named from the shell: GET /ark/heir says the name
#  N5  A restarted on its directory: both names are still there
#  N6  the names are nowhere on B or C (directories, logs), and on A only in ark.names
#  N7  B is reinstalled (a new directory = a new key), A forgets 1 and asks 1 again:
#      NEW, and the name is gone; C keeps its own; an empty name takes C's away
# Negatives (ARK_NAME_EXPECT_RED), predicted before the code:
#  -DARKP_NC_NAME_RAW    (any bytes are taken as a name)             -> N3
#  -DARK_NAME_NC_BY_NODE (the name belongs to the number, not the key,
#                         and forgetting the pin keeps it)            -> N7
#  -DARK_NAME_NC_NO_SAVE (ark.names is not written; N7 looks for C's name
#                         after the restart too)                      -> N5 N6 N7
# Usage: tests/host/run_ark_name.sh (ARK_NAME_BIN: default boot/linux_x86_64/p-kernel)
# Output: [ark-name] ALL PASS (0) / RED (1); NC RED as expected (0) / NC FAIL (1). ~1 min.
# ===========================================================================
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BIN="${ARK_NAME_BIN:-$ROOT/boot/linux_x86_64/p-kernel}"
[ -x "$BIN" ] || { echo "[ark-name] FAIL: no binary $BIN"; exit 1; }
d=$(mktemp -d)
PA=; PB=; PC=; RP=
trap 'if [ -n "${ARK_NAME_KEEP:-}" ]; then cp -r "$d" "$ARK_NAME_KEEP"; fi; kill $PA $PB $PC $RP 2>/dev/null; rm -rf "$d"' EXIT
bad=""
say() { echo "[ark-name] $1"; }
clean() { tr -d '\r' < "$1" | sed 's/^\(p-kernel> \)*//'; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
red() { bad="$bad $1"; say "FAIL $1: $2"; }
ok()  { say "PASS $1: $2"; }

RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
PORT="${ARK_NAME_PORT:-7797}"; GP=$((PORT + 1))
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & RP=$!
sleep 1
node() {  # <id> <dir and fifo tag> <log tag>
    exec env PKERNEL_NODE_ID="$1" PKERNEL_AUTONET=1 PKERNEL_PFS_DIR="$d/d$2" \
        PKERNEL_RELAY="127.0.0.1:$PORT" timeout 400 "$BIN" < "$d/f$2" >> "$d/l$3.log" 2>&1
}
stop() {  # <pid of the timeout>: the node first, else it outlives it
    local k; k=$(ps -o pid= --ppid "$1" 2>/dev/null)
    # shellcheck disable=SC2086
    kill -9 $k "$1" 2>/dev/null; wait "$1" 2>/dev/null
}
up() { wait_for "$d/l$1.log" 'P2 version DAG ready' 90; }
for t in a b c n; do mkdir -p "$d/d$t"; mkfifo "$d/f$t"; done
PKERNEL_GALAXY_PORT=$GP node 1 a a & PA=$!; exec 3<>"$d/fa"
node 2 b b & PB=$!; exec 4<>"$d/fb"
node 3 c c & PC=$!; exec 5<>"$d/fc"
for t in a b c; do up $t; done
for f in 3 4 5; do echo "ark rec new 1 hello" >&$f; done
for t in a b c; do wait_for "$d/l$t.log" '\[ark-rec\] .*no=0' 30; done

TK=$(cat "$d/da/galaxy.token" 2>/dev/null); U="http://127.0.0.1:$GP"
pg() { curl -s -m 10 -H "X-Galaxy-Token: $TK" "$@"; }
MID=$(curl -s -m 10 -D - -o /dev/null "$U/manifesto" | tr -d '\r' | sed -n 's/^[Xx]-[Mm]anifesto-[Ii]d: //p')
pg -d "ack=1&handle=owner&mid=$MID" "$U/profile" > /dev/null
for _ in $(seq 20); do
    pg -d "" "$U/ark/key/backup" > /dev/null; pg -d "" "$U/ark/key/backup/done" | grep -q "^ok" && break; sleep 1
done
name() { printf '%b' "$1" | pg -o /dev/null -w '%{http_code}' --data-binary @- "$U/ark/peer/name"; }
# the name of a row / of the heir as a JSON reader gets it; "-" = the row has none, "?" = no row, "!" = not JSON
row() { pg "$U/ark/heir/peers" | python3 -c '
import json, sys
try: j = json.loads(sys.stdin.buffer.read().decode("utf-8"))
except Exception: print("!"); sys.exit()
r = [p for p in j["peers"] if p["node"] == int(sys.argv[1])]
print(r[0].get("name", "-") if r else "?")' "$1"; }
heir() { pg "$U/ark/heir" | python3 -c '
import json, sys
try: print(json.loads(sys.stdin.buffer.read().decode("utf-8")).get("name", "-"))
except Exception: print("!")'; }
ask() {  # <node> <log tag of A> <what the last answer must be>: asked until it is
    local i=0
    while [ "$i" -lt 6 ]; do
        echo "ark peer ask $1" >&3; sleep 2
        clean "$d/l$2.log" | grep -a "\[ark-peer\] ask $1: " | tail -1 | grep -q "$3" && return 0
        i=$((i + 1))
    done; return 1
}
M="母のスマホ"; Q='a "b" \ c'

# N1
i=0; while [ "$i" -lt 60 ] && [ "$(row 1)" = "?" ]; do sleep 1; i=$((i + 1)); done
c1=$(name "1 $M"); r1=$(row 1)
if [ "$c1" = 409 ] && [ "$r1" = "-" ]; then ok N1 "a device known by number only takes no name"
else red N1 "code $c1 name '$r1'"; fi

# N2
ask 1 a ': NEW\|: STALE'; ask 2 a ': NEW\|: STALE'
c2=$(name "1 $M"); r1=$(row 1); r2=$(row 2)
echo "ark peer list" >&3; sleep 2
L=$(clean "$d/la.log" | grep -a '^\[ark-peer\] pin 1 ' | tail -1); L2=$(clean "$d/la.log" | grep -a '^\[ark-peer\] pin 2 ' | tail -1)
if [ "$c2" = 200 ] && [ "$r1" = "$M" ] && [ "$r2" = "-" ] && echo "$L" | grep -q " name \"$M\"\$" && [ -n "$L2" ] && ! echo "$L2" | grep -q ' name '; then
    ok N2 "named on the page and in the list, next to its number; the other has none"
else red N2 "code $c2 names '$r1' '$r2' list '$L' / '$L2'"; fi

# N3
B49=$(printf 'x%.0s' $(seq 49)); B48=${B49#x}
e1=$(name '1 a\nb'); e2=$(name '1 a\0343\0201'); e3=$(name '1 a\0342\0200\0256b'); e4=$(name "1 $B49"); r3=$(row 1)
g1=$(name "1 $B48"); r4=$(row 1)
g2=$(name '1 a "b" \\ c'); r5=$(row 1); g3=$(name "1 $M"); r6=$(row 1)
if [ "$e1 $e2 $e3 $e4" = "400 400 400 400" ] && [ "$r3" = "$M" ] && [ "$g1 $g2 $g3" = "200 200 200" ] \
   && [ "$r4" = "$B48" ] && [ "$r5" = "$Q" ] && [ "$r6" = "$M" ]; then
    ok N3 "a newline, broken UTF-8, U+202E, 49 bytes refused; 48 bytes, quotes and a backslash read back"
else red N3 "refused $e1 $e2 $e3 $e4 kept '$r3'; taken $g1 $g2 $g3 '$r4' '$r5' '$r6'"; fi

# N4
KC=$(clean "$d/la.log" | grep -a '^\[ark-peer\] pin 2 ' | tail -1 | sed -n 's/.* ark \([0-9a-f]\{64\}\).*/\1/p')
h0=$(heir)
pg -d "$KC" "$U/ark/heir" > /dev/null
echo "ark peer name 2 Aoi's phone" >&3; sleep 2; h1=$(heir); r2=$(row 2)
if [ -n "$KC" ] && [ "$h0" = "-" ] && [ "$h1" = "Aoi's phone" ] && [ "$r2" = "Aoi's phone" ]; then
    ok N4 "named from the shell; the heir line has the name of the device with that key"
else red N4 "key '$KC' heir name '$h0' -> '$h1' row '$r2'"; fi

# N5
stop "$PA"; PKERNEL_GALAXY_PORT=$GP node 1 a a2 & PA=$!; up a2
wait_for "$d/la2.log" '\[galaxy\] listening' 30; TK=$(cat "$d/da/galaxy.token" 2>/dev/null)   # new each boot
i=0; while [ "$i" -lt 60 ]; do r1=$(row 1); r2=$(row 2); case "$r1$r2" in *"?"*|*"!"*) ;; *) break ;; esac; sleep 1; i=$((i + 1)); done
if [ "$r1" = "$M" ] && [ "$r2" = "Aoi's phone" ]; then ok N5 "the names survive a restart"
else red N5 "names '$r1' '$r2'"; fi

# N6
f=$(grep -rlaF -e "$M" -e "Aoi's phone" "$d/db" "$d/dc" "$d/lb.log" "$d/lc.log" 2>/dev/null | tr '\n' ' ')
g=$(cd "$d/da" && grep -rlaF -e "$M" -e "Aoi's phone" . | tr '\n' ' ')
if [ -z "$f" ] && [ "$g" = "./ark.names " ]; then ok N6 "the names are in A's ark.names and nowhere else"
else red N6 "on B or C: '$f'; on A: '$g'"; fi

# N7
stop "$PB"; node 2 n n & PB=$!; exec 6<>"$d/fn"; up n
echo "ark rec new 1 hello" >&6; wait_for "$d/ln.log" '\[ark-rec\] .*no=0' 30
k7=$(grep -ac "$M" "$d/da/ark.names"); echo "ark peer forget 1" >&3; sleep 1; g7=$(grep -ac "$M" "$d/da/ark.names")
ask 1 a2 ': NEW'; a=$?; r1=$(row 1); r2=$(row 2); c7=$(name "2"); r3=$(row 2)
if [ "$a" = 0 ] && [ "$k7" = 1 ] && [ "$g7" = 0 ] && [ "$r1" = "-" ] && [ "$r2" = "Aoi's phone" ] && [ "$c7" = 200 ] && [ "$r3" = "-" ]; then
    ok N7 "another device under the number 1 does not get the name, forget takes it out of ark.names; an empty name takes one away"
else red N7 "asked again $a, in ark.names before $k7 after the forget $g7, name of the new one '$r1' of C '$r2' cleared $c7 '$r3'"; fi

for f in 3 5 6; do { echo "quit" >&$f; } 2>/dev/null; done
bad="${bad# }"
if [ -n "${ARK_NAME_EXPECT_RED:-}" ]; then
    if [ "$bad" = "$ARK_NAME_EXPECT_RED" ]; then say "NC RED as expected ($bad)"; exit 0; fi
    say "NC FAIL: red='$bad' want='$ARK_NAME_EXPECT_RED'"; exit 1
fi
if [ -z "$bad" ]; then say "ALL PASS"; exit 0; fi
say "RED ($bad)"; exit 1
