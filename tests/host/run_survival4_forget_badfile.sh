#!/bin/bash
# tests/host/run_survival4_forget_badfile.sh — audit-253's hole test for the
# 1-7 forgetting slice (feat/1-7-forget, research/survival-4.md §5): mind.mf is
# a durable file read at boot; its magic, size and ring cursor are checked but
# not the records. A record whose value (or key) is outside the vocabulary
# made `mind explain` crash the node (SIGSEGV, every boot: the file stays).
#
# Makes a real mind.mf with run_survival4_forget.sh (sky evicted, record 0),
# then boots a copy of that store with record 0 broken and runs
# `mind explain sky`, `mind explain night`:
#   b1 badval  value byte 200 (vocabulary 64): the node lives (explain night
#              answers current: "night" -> "black") and prints no word for 200
#   b2 badkey  key byte 200 (vocabulary 16): the node lives, as b1
#   b3 badsrc  teacher kind 77: the node lives, as b1
#   b4 bndval  the boundary, value 64 (the first id out of range): as b1
#              (audit-254: with -DMREC_NC_NOQMARK an off-by-one range check
#              passed b1-b3 and crashed here)
# A fix may refuse the file or drop the bad record; either passes.
# On 2b25ed43 b1 is red (core dump at the forgotten line). b2 b3 green there.
# Output: "[surv4fb] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED.
# Env: SV4F_KERNEL (binary to test).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${SV4F_KERNEL:-$BOOT/p-kernel}"
if [ -z "${SV4F_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[surv4fb] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[surv4fb] FATAL: no kernel at $KERNEL"; exit 1; }
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET
WORK="$(mktemp -d /tmp/surv4fb.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
REDS=""
res() { echo "[surv4fb] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }

SV4F_KERNEL="$KERNEL" SV4F_LOGDIR="$WORK/make" bash "$HERE/run_survival4_forget.sh" > "$WORK/make.log" 2>&1
MF="$WORK/make/d/mind.mf"
if [ ! -s "$MF" ] || ! grep -aqF '[surv4f] f1-record PASS' "$WORK/make.log"; then
    echo "[surv4fb] VOID: no mind.mf with sky's record ($(grep -a '^\[surv4f\] \(f[0-9]\|ALL\|RED\)' "$WORK/make.log" | tr '\n' ' '))"
    echo "[surv4fb] RED: void"; exit 1
fi

# record 0 = sky: magic(4) rec_size(4) next(4) dropped(4), then used key val src
broken() {  # <name> <offset> <byte>
    rm -rf "$WORK/$1"; cp -r "$WORK/make/d" "$WORK/$1"
    python3 -c 'import sys
p, o, v = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
b = bytearray(open(p, "rb").read()); b[o] = v; open(p, "wb").write(bytes(b))' "$WORK/$1/mind.mf" "$2" "$3"
    { sleep 2; printf '%s\n' 'mind explain sky' 'mind explain night' 'exit'; } \
        | timeout 120 env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$WORK/$1" "$KERNEL" > "$WORK/$1.log" 2>&1
    echo "$?" > "$WORK/$1.rc"
}
check() {  # <check> <name>
    local rc; rc="$(cat "$WORK/$2.rc")"
    if grep -aqF 'current: "night" -> "black"' "$WORK/$2.log" && [ "$rc" != 139 ] && [ "$rc" != 134 ]; then res "$1" PASS
    else res "$1" FAIL "rc=$rc $(grep -a 'forgotten\|mind.mf' "$WORK/$2.log" | head -3 | tr '\r\n' '  ' | cut -c1-200)"; fi
}
broken badval 18 200; check b1-badval badval
broken badkey 17 200; check b2-badkey badkey
broken badsrc 19 77;  check b3-badsrc badsrc
broken bndval 18 64;  check b4-bndval bndval

if [ -z "$REDS" ]; then echo "[surv4fb] ALL PASS"; exit 0; fi
echo "[surv4fb] RED:$REDS"; exit 1
