#!/bin/bash
# tests/host/run_sfs_ver.sh — [sfs-ver]: which copy of a /shared file survives (inbox #64;
# docs/architecture/30-module/sfs-versions.md). sfs.c whole, three nodes in one process
# (sfs_ver_test.c), ASan and UBSan. The falsifiers must turn exactly these items red:
#   SFS_NC_PEER_WINS      what arrives wins, as before 2026-12-25
#   SFS_NC_NO_KEEP        the losing copy is not kept
#   SFS_NC_MARK_RAM       the table is not on the disk
#   SFS_NC_NO_GONE        a dropped mark is forgotten
#   SFS_NC_LOST_IS_KNOWN  a node that lost a file still thinks it knew it
#   SFS_NC_SEEN_AT_SYNC   a pushed version is not remembered, only what a whole sync brought
#   SFS_NC_ORDER_ONLY     only the numbers decide, not who has seen whose
#   SFS_NC_ONE_DEAD       when each has seen the other's, the receiver's is dropped, not both
#   SFS_NC_NO_PART        a mark is dropped though the versions before it were not all seen
#   SFS_NC_BACK_IS_KNOWN  an older copy taken for a lost file counts as the newest known
#   SFS_NC_LOST_OFFERS    a node that misses a file still tells what it has seen
#   SFS_NC_BEFORE_SAVE    a number is given away before it is on the disk
#   SFS_NC_SAME_ID        the table's id comes from the uptime alone
#   SFS_NC_NO_RETRY       a sync that was cut off waits for the next day
#   SFS_NC_NO_DROP        the numbers of a peer are taken, not its deletes
#   SFS_NC_COUNT_ONLY     an answer is whole when the count fits
#   SFS_NC_ANY_ANSWER     a late answer to an earlier request counts too
# Output: "[sfs-ver] <build> ...", then ALL PASS or RED. The builds run three at a time, ~1 min.
set -u
export UBSAN_OPTIONS=halt_on_error=1 ASAN_OPTIONS=detect_leaks=0
R="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
K="$R/kernel/mtkernel3"
case "$(uname -m)" in aarch64|arm64) A=aarch64; D="-D_APP_AARCH64_ -D_LINUX_AARCH64_";;
                      *) A=x86_64; D="-D_APP_X86_64_ -D_LINUX_X86_64_";; esac
INC="-I$R/arch/linux/$A/include -I$R/arch/linux/include -I$R/arch/common/include/lp64 -I$R/arch/common/include
     -I$K/kernel/knlinc -I$K/kernel/tkernel -I$K/include -I$K/include/tm -I$K/include/compat -I$K/config -I$R/include -I$R/include/lib"
rc=0
build() {  # <build>
    local m="$1" f=""
    [ "$m" = plain ] || f="-D$m"
    # shellcheck disable=SC2086
    if ! gcc -std=gnu11 -g -O1 -w -fsanitize=address,undefined -fno-sanitize=alignment \
             -D_APP_LINUX_ -D_TK_HOSTED_LIBC_ $D $INC $f -o "$W/$m" "$R/tests/host/sfs_ver_test.c" 2> "$W/$m.err"; then
        echo "[sfs-ver] $m build FAIL"; grep -m3 error "$W/$m.err"; return
    fi
    timeout 90 "$W/$m" 2>&1
}
judge() {  # <build> <items that must be red, or nothing>
    local m="$1" want="$2" got
    grep -q '^\[sfs-ver\] \(ALL PASS\|RED\)$' "$W/$m.out" || { echo "[sfs-ver] $m did not finish"; tail -5 "$W/$m.out"; rc=1; return; }
    [ "$m" = plain ] && cat "$W/$m.out"
    got="$(sed -n 's/^\[sfs-ver\] FAIL \([vx][a-z0-9]*\) .*/\1/p' "$W/$m.out" | tr '\n' ' ')"; got="${got% }"
    if [ "$got" = "$want" ]; then echo "[sfs-ver] $m red: ${got:-none} (as it must)"
    else echo "[sfs-ver] $m red: ${got:-none}, must be: ${want:-none}"; rc=1; fi
}
L="plain SFS_NC_PEER_WINS SFS_NC_NO_KEEP SFS_NC_MARK_RAM SFS_NC_NO_GONE SFS_NC_LOST_IS_KNOWN
   SFS_NC_SEEN_AT_SYNC SFS_NC_ORDER_ONLY SFS_NC_NO_PART SFS_NC_BACK_IS_KNOWN SFS_NC_LOST_OFFERS SFS_NC_BEFORE_SAVE
   SFS_NC_SAME_ID SFS_NC_NO_RETRY SFS_NC_COUNT_ONLY SFS_NC_ANY_ANSWER SFS_NC_NO_DROP
   SFS_NC_ONE_DEAD"
n=0
for m in $L; do
    build "$m" > "$W/$m.out" &
    n=$((n + 1)); [ $((n % 3)) = 0 ] && wait
done
wait
judge plain ""
judge SFS_NC_PEER_WINS     "v1 v3 v10 v16 xn xv xr"
judge SFS_NC_NO_KEEP       "v2 v5 v9 xu xr"
judge SFS_NC_MARK_RAM      "v1 v3 v5 v13 xa xb xc xj xl xq xt xu xr"
judge SFS_NC_NO_GONE       "v5 v7 xa xb xi xl xu xr"
judge SFS_NC_LOST_IS_KNOWN "v11 xn"
judge SFS_NC_SEEN_AT_SYNC  "xl"
judge SFS_NC_ORDER_ONLY    "xj xk"
judge SFS_NC_NO_PART       "xq"
judge SFS_NC_BACK_IS_KNOWN "xn"
judge SFS_NC_LOST_OFFERS   "xd xe xn"
judge SFS_NC_BEFORE_SAVE   "xf xp"
judge SFS_NC_SAME_ID       "xg"
judge SFS_NC_NO_RETRY      "xm"
judge SFS_NC_COUNT_ONLY    "xs"
judge SFS_NC_ANY_ANSWER    "xt"
judge SFS_NC_NO_DROP       "xu"
judge SFS_NC_ONE_DEAD      "xv"
if [ "$rc" = 0 ]; then echo "[sfs-ver] every build as expected: ALL PASS"; else echo "[sfs-ver] not as expected: RED"; fi
exit $rc
