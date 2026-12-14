#!/bin/bash
# ===========================================================================
# run_ark_rotate.sh - 30-module/ark-handover.md §8 4d-1: `ark heir rotate` takes a
# NEW heir key (H5) and starts a new AKSH chain that links the newest heir/public
# version of every record again (the owner opens it with ark.key). The heir with the
# new key reads the old heir records and the new ones; the old key does not open
# the new chain (it still reads the old one).
#
# The lines (fixed before the code, 2026-12-15, ark-handover.md "4d-1"):
#  T1  relay + A(1) + B(2), ARK backend. A writes record 0 (self, marker S) and
#      record 1 (marker H, then `vis 1 heir`), keeps a copy of ark.heir.key (K0) and
#      the head (H0), runs `ark heir rotate`: "[ark-heir] rotated ... relinked=1",
#      `ark heir key` differs from before and ark.heir.key differs from K0.
#      Then record 2 (marker N, `vis 2 heir`) and the head H2.
#  T2  A is killed -9. C(3), with only the new ark.heir.key, restores from H2: records
#      1 and 2 at seq 2 with A's sums, not record 0, versions=2.
#  T3  D(4), with only K0: from H2 the first link cannot be opened (no record 2);
#      from H0 it reads record 1 (seq 2, A's sum).
# Negative controls (ARK_ROT_EXPECT_RED = the lines that must be red, no others):
#   -DARK_HEIR_NC_KEEP_KEY   T1 T3  rotate keeps the old key
#   -DARK_HEIR_NC_NO_REWRAP  T1 T2  rotate starts the new chain empty (T1: relinked=0;
#                            measured 12-15, the first guess said T2 only)
# Usage: tests/host/run_ark_rotate.sh  (ARK_ROT_BIN: default boot/linux_x86_64/p-kernel)
# Output: [ark-rot] ALL PASS (0) / RED (1); with ARK_ROT_EXPECT_RED: NC RED as expected
# (0) / NC FAIL (1). ~2 min.
# ===========================================================================
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BIN="${ARK_ROT_BIN:-$ROOT/boot/linux_x86_64/p-kernel}"
[ -x "$BIN" ] || { echo "[ark-rot] FAIL: no binary $BIN"; exit 1; }
d=$(mktemp -d)
PA=; PB=; PC=; PD=; RP=
trap 'if [ -n "${ARK_ROT_KEEP:-}" ]; then cp -r "$d" "$ARK_ROT_KEEP"; fi; kill $PA $PB $PC $PD $RP 2>/dev/null; rm -rf "$d"' EXIT
bad=""
say() { echo "[ark-rot] $1"; }
red() { bad="$bad $1"; say "FAIL $1: $2"; }
ok()  { say "PASS $1: $2"; }
clean() { tr -d '\r' < "$1" | sed 's/^\(p-kernel> \)*//'; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
count() { clean "$1" | grep -acE "$2"; }
wait_more() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do [ "$(count "$1" "$2")" -gt "$4" ] && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
MS=ROTSELF-q7Zp2Lx9Vw4Kc8Rt
MH=ROTHEIR-m3Np8Qw2Zx6Ty1Ua
MN=ROTNEWH-b5Vc9Rt4Ew7Yu2Io

RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
PORT="${ARK_ROT_PORT:-7757}"
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & RP=$!
sleep 1
node() {  # <id> <tag>: reads d/f<tag>, logs d/l<tag>.log
    local id=$1 t=$2
    exec env PKERNEL_NODE_ID="$id" PKERNEL_AUTONET=1 PKERNEL_PFS_BACKEND=ark PKERNEL_ARK_IMG="$d/l$t.img" \
        PKERNEL_ARK_SECTORS=65536 PKERNEL_PFS_DIR="$d/l$t.dir" PKERNEL_RELAY="127.0.0.1:$PORT" \
        PKERNEL_ARK_REC_FANOUT=4 timeout 300 "$BIN" < "$d/f$t" > "$d/l$t.log" 2>&1
}
mkdir -p "$d/la.dir" "$d/lb.dir" "$d/lc.dir" "$d/ld.dir"
mkfifo "$d/fa" "$d/fb" "$d/fc" "$d/fd"
node 1 a & PA=$!; exec 7<>"$d/fa"
node 2 b & PB=$!; exec 8<>"$d/fb"
wait_for "$d/la.log" 'P2 version DAG ready' 60; wait_for "$d/lb.log" 'P2 version DAG ready' 60
sleep 12
send() { while IFS= read -r l; do printf '%s\n' "$l" >&7; sleep 0.3; done; }
printf '%s\n' "ark rec new 1 the self one $MS stays with me" "ark rec new 1 for my heir $MH here" \
    "ark rec vis 1 heir" "ark rec sum 1" "ark heir key" "ark heir head" | send
wait_for "$d/la.log" '\[ark-heir\] head [0-9a-f]{64}' 30
wait_for "$d/la.log" '\[ark-rec\] sum no=1 seq=2 ' 20
cp "$d/la.dir/ark.heir.key" "$d/k0" 2>/dev/null
nk=$(count "$d/la.log" '^\[ark-heir\] key [0-9a-f]{64}')
printf '%s\n' "ark heir rotate" | send
wait_for "$d/la.log" '\[ark-heir\] rotate' 60
printf '%s\n' "ark heir key" | send
wait_more "$d/la.log" '^\[ark-heir\] key [0-9a-f]{64}' 20 "$nk"
printf '%s\n' "ark rec new 1 a new one $MN for my heir" "ark rec vis 2 heir" "ark rec sum 2" "ark heir head" | send
wait_for "$d/la.log" '\[ark-rec\] sum no=2 seq=2 ' 30
nh=$(count "$d/la.log" '^\[ark-heir\] head [0-9a-f]{64}')
printf 'ark heir head\n' >&7
wait_more "$d/la.log" '^\[ark-heir\] head [0-9a-f]{64}' 20 "$nh"
printf 'ark rec sync\n' >&7
wait_for "$d/la.log" '\[ark-rec\] sync (done|:)' 120
sleep 6
clean "$d/la.log" > "$d/la.t"
H0=$(grep -aoE '^\[ark-heir\] head [0-9a-f]{64}' "$d/la.t" | grep -oE '[0-9a-f]{64}$' | head -1)
H2=$(grep -aoE '^\[ark-heir\] head [0-9a-f]{64}' "$d/la.t" | grep -oE '[0-9a-f]{64}$' | tail -1)
K0=$(grep -aoE '^\[ark-heir\] key [0-9a-f]{64}' "$d/la.t" | grep -oE '[0-9a-f]{64}$' | head -1)
K1=$(grep -aoE '^\[ark-heir\] key [0-9a-f]{64}' "$d/la.t" | grep -oE '[0-9a-f]{64}$' | tail -1)
S1=$(grep -aoE '^\[ark-rec\] sum no=1 seq=2 len=[0-9]+ sha256=[0-9a-f]{64}' "$d/la.t" | grep -oE '[0-9a-f]{64}$' | tail -1)
S2=$(grep -aoE '^\[ark-rec\] sum no=2 seq=2 len=[0-9]+ sha256=[0-9a-f]{64}' "$d/la.t" | grep -oE '[0-9a-f]{64}$' | tail -1)
RT=$(grep -a '^\[ark-heir\] rotate' "$d/la.t" | tail -1)

# T1
FD=same; cmp -s "$d/k0" "$d/la.dir/ark.heir.key" || FD=differs
if echo "$RT" | grep -q 'rotated .*relinked=1' && [ -n "$K0" ] && [ -n "$K1" ] && [ "$K0" != "$K1" ] && [ "$FD" = differs ] \
   && [ -n "$H2" ] && [ "$H0" != "$H2" ]; then
    ok T1 "rotated, relinked=1, the key and ark.heir.key changed"
else red T1 "rotate='$RT' key ${K0:0:16} -> ${K1:0:16} file $FD head ${H0:0:16} -> ${H2:0:16}"; fi

ka=$(ps -o pid= --ppid "$PA" 2>/dev/null); kill -9 $ka "$PA" 2>/dev/null; exec 7>&-; wait "$PA" 2>/dev/null; PA=
cp "$d/la.dir/ark.heir.key" "$d/lc.dir/ark.heir.key" 2>/dev/null
cp "$d/k0" "$d/ld.dir/ark.heir.key" 2>/dev/null
node 3 c & PC=$!; exec 9<>"$d/fc"
node 4 d & PD=$!; exec 6<>"$d/fd"
wait_for "$d/lc.log" 'P2 version DAG ready' 60; wait_for "$d/ld.log" 'P2 version DAG ready' 60
sleep 12
printf 'ark heir restore %s\n' "${H2:-0}" >&9
printf 'ark heir restore %s\n' "${H2:-0}" >&6
wait_for "$d/lc.log" '\[ark-heir\] restore (done|error)' 90
wait_for "$d/ld.log" '\[ark-heir\] restore (done|error)' 90
nr=$(count "$d/ld.log" '^\[ark-heir\] restore (done|error)')
clean "$d/ld.log" > "$d/ld1.t"
printf 'ark heir restore %s\n' "${H0:-0}" >&6
wait_more "$d/ld.log" '^\[ark-heir\] restore (done|error)' 90 "$nr"
sleep 1
clean "$d/lc.log" > "$d/lc.t"; clean "$d/ld.log" > "$d/ld.t"

# T2
C1=$(grep -ac "^\[ark-heir\] got no=1 seq=2 len=[0-9]* sha256=$S1" "$d/lc.t")
C2=$(grep -ac "^\[ark-heir\] got no=2 seq=2 len=[0-9]* sha256=$S2" "$d/lc.t")
C0=$(grep -ac '^\[ark-heir\] got no=0 ' "$d/lc.t")
CD=$(grep -a '^\[ark-heir\] restore ' "$d/lc.t" | tail -1)
if [ -n "$S1" ] && [ -n "$S2" ] && [ "$C1" = 1 ] && [ "$C2" = 1 ] && [ "$C0" = 0 ] && echo "$CD" | grep -q 'done versions=2'; then
    ok T2 "the new key reads records 1 and 2 (A's sums), not 0"
else red T2 "no=1 $C1 no=2 $C2 no=0 $C0 last='$CD' sums '${S1:0:8}' '${S2:0:8}'"; fi

# T3
D2=$(grep -ac '^\[ark-heir\] got no=2 ' "$d/ld.t")
DE=$(grep -a '^\[ark-heir\] restore ' "$d/ld1.t" | tail -1)
D1=$(grep -ac "^\[ark-heir\] got no=1 seq=2 len=[0-9]* sha256=$S1" "$d/ld.t")
if [ "$D2" = 0 ] && echo "$DE" | grep -q 'cannot open' && [ -n "$S1" ] && [ "$D1" -ge 1 ]; then
    ok T3 "the old key does not open the new chain; it still reads record 1 from the old head"
else red T3 "no=2 $D2 new-chain='$DE' old no=1 $D1"; fi

for f in 8 9 6; do echo "quit" >&$f 2>/dev/null; done
bad="${bad# }"
if [ -n "${ARK_ROT_EXPECT_RED:-}" ]; then
    if [ "$bad" = "$ARK_ROT_EXPECT_RED" ]; then say "NC RED as expected ($bad)"; exit 0; fi
    say "NC FAIL: red on '$bad', want '$ARK_ROT_EXPECT_RED'"; exit 1
fi
if [ -z "$bad" ]; then say "ALL PASS"; exit 0; fi
say "RED ($bad)"; exit 1
