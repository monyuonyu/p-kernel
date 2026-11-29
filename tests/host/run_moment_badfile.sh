#!/bin/bash
# tests/host/run_moment_badfile.sh — MU-KEY (audit-245, the MO7 limit 3): a
# moments file whose key is out of the vocabulary must not take the node down.
# Written BEFORE the fix: on master mu_load checks only the magic and n, so
# r3_vocab_key_word(key >= R3_VOCAB_KEYS) is NULL and GET /ark/moments.json
# (mu_js_put) and `mind moments` (r_puts) read through it.
#
# One node, no relay. Its PKERNEL_PFS_DIR/moments is written by hand (the
# MU_FILE layout of r3_incontext.c: U4 magic "MOM1", U4 n, then R3_FQ_MAX=4
# records of { U4 seq; U4 t; U1 key; U1 rsv[3] }, little endian, 56 bytes)
# with n = 3: a bad record FIRST (key 16 = R3_VOCAB_KEYS, the first key out
# of the vocabulary, at 1700000001), the good one (key 0, at 1700000000), and
# another bad (key 200, at 1700000002). Bad-first and the boundary key are
# from audit-246: with only "good, then key 200" a check `key <= KEYS` and a
# drop that only lowers n (no compaction) both passed.
# Two lives on the same dir, so each reader is tried on its own:
#   life 1 (the shell's reader)
#   K1 list    `mind moments` lists the good entry once and nothing for the bad
#   K2 alive   the node still runs and answers `mind moments` again
#   life 2 (the page's reader)
#   K3 json    GET /ark/moments.json with the pass is 200 JSON with exactly
#              the good entry (at 1700000000), the bad one is not listed
#   K4 alive   the node still runs after the GET
# Output: "[mukey] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED (exit 1).
# Env: MUKEY_KERNEL (binary), MUKEY_GPORT (galaxy port, default 7877).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${MUKEY_KERNEL:-$BOOT/p-kernel}"
if [ -z "${MUKEY_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[mukey] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[mukey] FATAL: no kernel at $KERNEL"; exit 1; }
GP="${MUKEY_GPORT:-7877}"
WORK="$(mktemp -d /tmp/mukey.XXXXXX)"
REDS=""; N=0; GREEN=0
res() { echo "[mukey] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }
stop_node() {
    [ "$N" != 0 ] && kill -9 "$N" 2>/dev/null
    exec 3>&- 2>/dev/null; wait 2>/dev/null; N=0
}
cleanup() { stop_node; [ "$GREEN" = 1 ] && rm -rf "$WORK"; }
trap cleanup EXIT
wait_for() {  # <file> <ERE> <secs>
    local n=0
    while [ "$n" -lt "$(( $3 * 2 ))" ]; do
        grep -aqE "$2" "$1" 2>/dev/null && return 0
        sleep 0.5; n=$((n + 1))
    done
    return 1
}
alive() { [ "$N" != 0 ] && kill -0 "$N" 2>/dev/null; }
start_node() {  # <log> <fifo>: one node on $WORK/e, ready when galaxy listens
    mkfifo "$2"
    env PKERNEL_GALAXY_PORT=$GP PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$WORK/e" "$KERNEL" < "$2" > "$1" 2>&1 &
    N=$!; exec 3<>"$2"
    wait_for "$1" 'galaxy\] listening on [0-9.]+:[0-9]+' 60 || echo "[mukey] note: galaxy not listening"
}

mkdir -p "$WORK/e"
python3 -c '
import struct, sys
recs = [(6, 1700000001, 16), (5, 1700000000, 0), (7, 1700000002, 200), (0, 0, 0)]
b = struct.pack("<II", 0x4D4F4D31, 3) + b"".join(struct.pack("<IIB3x", s, t, k) for s, t, k in recs)
assert len(b) == 56
open(sys.argv[1], "wb").write(b)
' "$WORK/e/moments" || { echo "[mukey] FATAL: could not write the file"; exit 1; }
echo "[mukey] kernel=$KERNEL logs=$WORK"

# life 1: the shell's reader
L1="$WORK/n1.log"
start_node "$L1" "$WORK/in1"
if alive; then
    printf 'mind moments\n' >&3
    wait_for "$L1" 'first moments of facts taught here' 20
    sleep 2
fi
NG=$(grep -acE '\[moment\]   "[a-z]+" at unix 1700000000' "$L1")
NB=$(grep -acE 'at unix 170000000[12]' "$L1")
if [ "$NG" = 1 ] && [ "$NB" = 0 ]; then res k1-list PASS
else res k1-list FAIL "good lines $NG (want 1), bad lines $NB (want 0), alive=$(alive && echo yes || echo no): $(grep -a '\[moment\]' "$L1" | tr '\r\n' '  ' | head -c 200)"; fi
if alive; then printf 'mind moments\n' >&3; sleep 3; fi
NL=$(grep -acF 'first moments of facts taught here' "$L1")
if alive && [ "$NL" -ge 2 ]; then res k2-alive PASS
else res k2-alive FAIL "alive=$(alive && echo yes || echo no), list headers $NL (want 2)"; fi
grep -aE '\[moment\]' "$L1" | head -6
stop_node

# life 2: the page's reader
L2="$WORK/n2.log"
start_node "$L2" "$WORK/in2"
PORT=$(grep -aoE 'galaxy\] listening on [0-9.]+:[0-9]+' "$L2" | grep -aoE '[0-9]+$' | head -1)
TOK="$(cat "$WORK/e/galaxy.token" 2>/dev/null)"
if [ -z "$PORT" ] || [ -z "$TOK" ]; then
    res k3-json FAIL "VOID: no galaxy port or pass"
else
    K3=$(python3 -c '
import http.client, json, sys
port, tok = int(sys.argv[1]), sys.argv[2]
try:
    c = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
    c.request("GET", "/ark/moments.json", headers={"X-Galaxy-Token": tok})
    r = c.getresponse(); body = r.read()
except Exception as e:
    print("FAIL GET failed: %s" % e); sys.exit(0)
if r.status != 200:
    print("FAIL status %d" % r.status); sys.exit(0)
try:
    m = json.loads(body)["moments"]
except Exception as e:
    print("FAIL not JSON: %r" % body[:120]); sys.exit(0)
ok = len(m) == 1 and isinstance(m[0].get("key"), str) and m[0]["key"] != "" and m[0].get("at") == 1700000000
print(("PASS %r" if ok else "FAIL %r (want only the key-0 entry at 1700000000)") % m)
' "$PORT" "$TOK" 2>&1)
    case "$K3" in PASS*) res k3-json PASS "${K3#PASS }" ;; *) res k3-json FAIL "${K3#FAIL }" ;; esac
fi
sleep 1
if alive; then res k4-alive PASS; else res k4-alive FAIL "the node died after GET /ark/moments.json"; fi
stop_node

if [ -z "$REDS" ]; then echo "[mukey] ALL PASS"; GREEN=1; exit 0; fi
echo "[mukey] RED:$REDS (logs $WORK)"; exit 1
