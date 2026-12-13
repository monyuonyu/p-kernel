#!/bin/bash
# ===========================================================================
# run_ark_heirkey.sh — 30-module/ark-handover.md §8 4b-1: the heir key (ark.heir.key,
# apart from ark.key) and the AKSH chain: an heir with only the heir key reads the
# heir and public versions and nothing else.
#
# The lines (fixed before the code, 2026-12-14, ark-handover.md §8 "4b の切り方と合否"):
#  K1  relay + A(1) + B(2), ARK backend. A writes record 0 (vis self, a text with
#      marker S), record 1 (a text with marker H, then `vis 1 heir`), record 2 (a text
#      with marker P, then `vis 2 public`). A's log has an AKSH link for record 1 and
#      record 2 and none for record 0; `ark heir head` prints a 64-hex head.
#  K2  A is killed -9. C(3), a fresh node with only a copy of A's ark.heir.key (no
#      ark.key), runs `ark heir restore <head>`: it gets exactly the versions of
#      records 1 and 2 that link, with the sha256 A's `ark rec sum` printed for them,
#      and none of record 0 nor record 1's first (self) version; C has no ark.key after;
#      `ark heir tryself <A's sealed desc>` says "cannot open" (the heir key does not
#      open what is sealed to ark.key).
#  K3  B's ARK image (B holds the region's copies) has the AKSH magic and no 16-byte
#      window of marker S, H or P (an AKSH carries no plaintext); A's own image (the
#      positive control of the scan) has marker S.
# Negative controls (ARK_HK_EXPECT_RED = the lines that must be red, no others):
#   -DARK_HEIR_NC_SELF_TOO   K1 K2   a self version gets an AKSH too
#   -DARK_HEIR_NC_ARK_KEY    K2      the heir key is ark.key (tryself opens)
# Usage: tests/host/run_ark_heirkey.sh  (ARK_HK_BIN: default boot/linux_x86_64/p-kernel)
# Output: [ark-hk] ALL PASS (0) / RED (1); with ARK_HK_EXPECT_RED: NC RED as expected (0)
# / NC FAIL (1). ~2 min.
# ===========================================================================
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BIN="${ARK_HK_BIN:-$ROOT/boot/linux_x86_64/p-kernel}"
[ -x "$BIN" ] || { echo "[ark-hk] FAIL: no binary $BIN"; exit 1; }
d=$(mktemp -d); trap 'if [ -n "${ARK_HK_KEEP:-}" ]; then cp -r "$d" "$ARK_HK_KEEP"; fi; kill $PA $PB $PC $RP 2>/dev/null; rm -rf "$d"' EXIT
PA=; PB=; PC=; RP=
bad=""
say() { echo "[ark-hk] $1"; }
red() { bad="$bad $1"; say "FAIL $1: $2"; }
ok()  { say "PASS $1: $2"; }
clean() { tr -d '\r' < "$1" | sed 's/^\(p-kernel> \)*//'; }
wait_for() { local n=0; while [ "$n" -lt "$(( $3 * 2 ))" ]; do grep -aqE "$2" "$1" 2>/dev/null && return 0; sleep 0.5; n=$((n + 1)); done; return 1; }
MS=HKSELF-q7Zp2Lx9Vw4Kc8Rt
MH=HKHEIR-m3Np8Qw2Zx6Ty1Ua
MP=HKPUBL-b5Vc9Rt4Ew7Yu2Io

RELAY="$ROOT/relay/relay"
[ -x "$RELAY" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
PORT="${ARK_HK_PORT:-7747}"
export PKERNEL_RELAY_KEY=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
unset PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN
"$RELAY" -p "$PORT" > "$d/relay.log" 2>&1 & RP=$!
sleep 1
node() {  # <id> <tag>: reads d/f<tag>, logs d/l<tag>.log
    local id=$1 t=$2
    exec env PKERNEL_NODE_ID="$id" PKERNEL_AUTONET=1 PKERNEL_PFS_BACKEND=ark PKERNEL_ARK_IMG="$d/l$t.img" \
        PKERNEL_ARK_SECTORS=65536 PKERNEL_PFS_DIR="$d/l$t.dir" PKERNEL_RELAY="127.0.0.1:$PORT" \
        PKERNEL_ARK_REC_FANOUT=4 timeout 240 "$BIN" < "$d/f$t" > "$d/l$t.log" 2>&1
}
mkdir -p "$d/la.dir" "$d/lb.dir" "$d/lc.dir"
mkfifo "$d/fa" "$d/fb" "$d/fc"
node 1 a & PA=$!; exec 7<>"$d/fa"
node 2 b & PB=$!; exec 8<>"$d/fb"
wait_for "$d/la.log" 'P2 version DAG ready' 60; wait_for "$d/lb.log" 'P2 version DAG ready' 60
sleep 12
{
  echo "ark rec new 1 the self one $MS stays with me"
  echo "ark rec new 1 for my heir $MH here"; echo "ark rec vis 1 heir"
  echo "ark rec new 1 for everyone $MP here"; echo "ark rec vis 2 public"
  echo "ark rec sum 1"; echo "ark rec sum 2"; echo "ark rec ls"
  echo "ark heir head"
} > "$d/a1.cmd"
while IFS= read -r l; do printf '%s\n' "$l" >&7; sleep 0.3; done < "$d/a1.cmd"
wait_for "$d/la.log" 'index nrec=3 .*sealed=' 30
wait_for "$d/la.log" '\[ark-heir\] head ' 20
printf 'ark rec sync\n' >&7
wait_for "$d/la.log" '\[ark-rec\] sync (done|:)' 120
sleep 6
clean "$d/la.log" > "$d/la.t"
sealed=$(grep -aoE '^\[ark-rec\] index nrec=3 .*sealed=[0-9a-f]{64}' "$d/la.t" | grep -oE '[0-9a-f]{64}$' | tail -1)
head=$(grep -aoE '^\[ark-heir\] head [0-9a-f]{64}' "$d/la.t" | grep -oE '[0-9a-f]{64}$' | tail -1)
S1=$(grep -aoE '^\[ark-rec\] sum no=1 seq=2 len=[0-9]+ sha256=[0-9a-f]{64}' "$d/la.t" | grep -oE '[0-9a-f]{64}$' | tail -1)
S2=$(grep -aoE '^\[ark-rec\] sum no=2 seq=2 len=[0-9]+ sha256=[0-9a-f]{64}' "$d/la.t" | grep -oE '[0-9a-f]{64}$' | tail -1)

# K1
L1=$(grep -ac '^\[ark-heir\] link no=1 ' "$d/la.t"); L2=$(grep -ac '^\[ark-heir\] link no=2 ' "$d/la.t"); L0=$(grep -ac '^\[ark-heir\] link no=0 ' "$d/la.t")
if [ "$L1" -ge 1 ] && [ "$L2" -ge 1 ] && [ "$L0" = 0 ] && [ -n "$head" ]; then ok K1 "links: no=1 $L1, no=2 $L2, no=0 none; head ${head:0:16}"
else red K1 "links no=0 $L0 no=1 $L1 no=2 $L2 head='${head:0:16}'"; fi

ka=$(ps -o pid= --ppid "$PA" 2>/dev/null); kill -9 $ka "$PA" 2>/dev/null; exec 7>&-; wait "$PA" 2>/dev/null; PA=
cp "$d/la.dir/ark.heir.key" "$d/lc.dir/ark.heir.key" 2>/dev/null
node 3 c & PC=$!; exec 9<>"$d/fc"
wait_for "$d/lc.log" 'P2 version DAG ready' 60
sleep 12
printf 'ark heir restore %s\n' "${head:-0}" >&9
wait_for "$d/lc.log" '\[ark-heir\] restore (done|error)' 90
printf 'ark heir tryself %s\n' "${sealed:-0}" >&9
wait_for "$d/lc.log" '\[ark-heir\] tryself' 60
sleep 1
clean "$d/lc.log" > "$d/lc.t"

# K2
G1=$(grep -ac "^\[ark-heir\] got no=1 seq=2 len=[0-9]* sha256=$S1" "$d/lc.t")
G2=$(grep -ac "^\[ark-heir\] got no=2 seq=2 len=[0-9]* sha256=$S2" "$d/lc.t")
G0=$(grep -ac '^\[ark-heir\] got no=0 ' "$d/lc.t")
G11=$(grep -ac '^\[ark-heir\] got no=1 seq=1 ' "$d/lc.t")
TS=$(grep -a '^\[ark-heir\] tryself' "$d/lc.t" | tail -1)
CK=no; [ -e "$d/lc.dir/ark.key" ] && CK=yes
if [ -n "$S1" ] && [ -n "$S2" ] && [ "$G1" = 1 ] && [ "$G2" = 1 ] && [ "$G0" = 0 ] && [ "$G11" = 0 ] && [ "$CK" = no ] \
   && echo "$TS" | grep -q 'cannot open'; then
    ok K2 "the heir key reads records 1 and 2 (sums = A's), not 0 nor 1@1; tryself cannot open"
else red K2 "got no=1 $G1 no=2 $G2 no=0 $G0 1@1 $G11 sums '${S1:0:8}' '${S2:0:8}' C-ark.key=$CK tryself='$TS'"; fi

kill "$PB" "$PC" "$RP" 2>/dev/null; exec 8>&- 9>&-; wait "$PB" "$PC" "$RP" 2>/dev/null; PB=; PC=; RP=

# K3
scan=$(python3 -c '
import sys
b = open(sys.argv[1], "rb").read(); a = open(sys.argv[2], "rb").read()
ms = [m.encode() for m in sys.argv[3:6]]
hit = sum(1 for m in ms for o in range(0, len(m) - 15) if m[o:o+16] in b)
print("aksh=%d plainB=%d selfA=%d" % (b"AKSH" in b, hit, ms[0] in a))
' "$d/lb.img" "$d/la.img" "$MS" "$MH" "$MP" 2>&1)
if [ "$scan" = "aksh=1 plainB=0 selfA=1" ]; then ok K3 "$scan"; else red K3 "$scan"; fi

bad="${bad# }"
if [ -n "${ARK_HK_EXPECT_RED:-}" ]; then
    if [ "$bad" = "$ARK_HK_EXPECT_RED" ]; then say "NC RED as expected ($bad)"; exit 0; fi
    say "NC FAIL: red on '$bad', want '$ARK_HK_EXPECT_RED'"; exit 1
fi
if [ -z "$bad" ]; then say "ALL PASS"; exit 0; fi
say "RED ($bad)"; exit 1
