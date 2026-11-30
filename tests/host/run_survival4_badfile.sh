#!/bin/bash
# tests/host/run_survival4_badfile.sh — the mind.mc half of MIND-REC-BADFILE
# (gap-ledger, audit-253): mind.mc (1-7 S2xS4, the conflict history) is a
# durable file read at boot; its magic and size are checked but not the
# records. A record whose superseded value, new value or key is outside the
# vocabulary made `mind conflicts` crash the node (SIGSEGV, every boot: the
# file stays). The same hole as mind.mf (run_survival4_forget_badfile.sh).
#
# Makes a real mind.mc with run_survival4.sh (record 0: sky blue superseded by
# green; record 1: green superseded by blue in life 3, so sky's current value
# is blue), then boots a copy of that store with record 0 broken and runs
# `mind conflicts`, `mind explain sky`:
#   c1 badlost  v_lost byte 200 (vocabulary 64): the node lives (explain sky
#               answers current: "sky" -> "blue")
#   c2 badnow   v_now byte 200: as c1
#   c3 badkey   key byte 200 (vocabulary 16): as c1
#   c4 badsrc   lost_src 77 (no such teacher kind): as c1
#   c5 c6 c7    the boundary: v_lost 64, v_now 64, key 16 (the first ids out of
#               range): as c1 (audit-254: with -DMREC_NC_NOQMARK, the range
#               check alone, an off-by-one check passed c1-c4 and crashed here)
# A fix may refuse the file or drop the bad record; either passes.
# On b28098d3 (master) c1 c2 c3 are red (rc 139 at mind conflicts, audit-253).
# Output: "[surv4b] <check> PASS|FAIL <why>", then ALL PASS (exit 0) or RED.
# Env: SV4_KERNEL (binary to test).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
KERNEL="${SV4_KERNEL:-$BOOT/p-kernel}"
if [ -z "${SV4_KERNEL:-}" ] && [ ! -x "$KERNEL" ]; then
    make -C "$BOOT" >/dev/null || { echo "[surv4b] FATAL: build failed"; exit 1; }
fi
[ -x "$KERNEL" ] || { echo "[surv4b] FATAL: no kernel at $KERNEL"; exit 1; }
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET
WORK="$(mktemp -d /tmp/surv4b.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT
REDS=""
res() { echo "[surv4b] $1 $2 ${3:-}"; [ "$2" = FAIL ] && REDS="$REDS $1"; return 0; }

SV4_KERNEL="$KERNEL" SV4_LOGDIR="$WORK/make" bash "$HERE/run_survival4.sh" > "$WORK/make.log" 2>&1
MC="$WORK/make/d/mind.mc"
if [ ! -s "$MC" ] || ! grep -aqF '[surv4] v1-before PASS' "$WORK/make.log"; then
    echo "[surv4b] VOID: no mind.mc with sky's record ($(grep -a '^\[surv4\] \(v[0-9]\|ALL\|RED\)' "$WORK/make.log" | tr '\n' ' '))"
    echo "[surv4b] RED: void"; exit 1
fi

# record 0 = sky: magic(4) rec_size(4) next(4) dropped(4), then
# used key v_lost v_now lost_src now_src ...
broken() {  # <name> <offset> <byte>
    rm -rf "$WORK/$1"; cp -r "$WORK/make/d" "$WORK/$1"
    python3 -c 'import sys
p, o, v = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
b = bytearray(open(p, "rb").read()); b[o] = v; open(p, "wb").write(bytes(b))' "$WORK/$1/mind.mc" "$2" "$3"
    { sleep 2; printf '%s\n' 'mind conflicts' 'mind explain sky' 'exit'; } \
        | timeout 120 env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$WORK/$1" "$KERNEL" > "$WORK/$1.log" 2>&1
    echo "$?" > "$WORK/$1.rc"
}
check() {  # <check> <name>
    local rc; rc="$(cat "$WORK/$2.rc")"
    if grep -aqF 'current: "sky" -> "blue"' "$WORK/$2.log" && [ "$rc" != 139 ] && [ "$rc" != 134 ]; then res "$1" PASS
    else res "$1" FAIL "rc=$rc $(grep -a 'conflicts\|mind.mc' "$WORK/$2.log" | head -3 | tr '\r\n' '  ' | cut -c1-200)"; fi
}
broken badlost 18 200; check c1-badlost badlost
broken badnow  19 200; check c2-badnow  badnow
broken badkey  17 200; check c3-badkey  badkey
broken badsrc  20 77;  check c4-badsrc  badsrc
broken bndlost 18 64;  check c5-bndlost bndlost
broken bndnow  19 64;  check c6-bndnow  bndnow
broken bndkey  17 16;  check c7-bndkey  bndkey

if [ -z "$REDS" ]; then echo "[surv4b] ALL PASS"; exit 0; fi
echo "[surv4b] RED:$REDS"; exit 1
