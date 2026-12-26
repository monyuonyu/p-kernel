#!/bin/bash
# tests/host/run_sfs_ver.sh — [sfs-ver]: which copy of a /shared file survives (inbox #64;
# docs/architecture/30-module/sfs-versions.md). sfs.c whole, three nodes in one process
# (sfs_ver_test.c), the plain build with ASan and UBSan. [sfs-par] (sfs_par_test.c): the same three
# with their tasks side by side on a clock: what happens while a sender waits or a file is written. [sfs-all] (sfs_all_test.c): every history of up to three
# operations on one file, and random long ones; nothing a user did not replace or delete may be
# lost, nothing he did may come back. The falsifiers must turn exactly these items red:
#   SFS_NC_PEER_WINS      what arrives wins, as before 2026-12-25
#   SFS_NC_FORGET_LOSER   a version that loses by the numbers is forgotten (what audit-312 broke)
#   SFS_NC_NO_KEEP        the losing copy is not kept
#   SFS_NC_MARK_RAM       the table is not on the disk
#   SFS_NC_NO_GONE        a version seen before and gone is taken again
#   SFS_NC_NO_COVER       the number of the version that was replaced is not remembered
#   SFS_NC_NO_HIS         the sender's list of seen numbers is not looked at
#   SFS_NC_NO_DROP        the numbers of a peer are taken, not its deletes
#   SFS_NC_LOST_IS_KNOWN  a node that lost a file still says it has it
#   SFS_NC_NO_STAND_IN    an older copy is refused while the newest is lost
#   SFS_NC_LOST_OFFERS    a node that misses a file still tells what it has seen
#   SFS_NC_BEFORE_SAVE    a number is given away before it is on the disk
#   SFS_NC_FOUND_REPLACES a file found after a stop replaces the version in the table
#   SFS_NC_SAME_ID        the table's id comes from the uptime alone
#   SFS_NC_NO_RETRY       a sync that was cut off waits for the next day
#   SFS_NC_COUNT_ONLY     an answer is whole when the count fits
#   SFS_NC_ANY_ANSWER     a late answer to an earlier request counts too
#   SFS_NC_SIBLING_FOUND  a version it holds, found shown after a stop, is taken for a new file
#   SFS_NC_REUSE          a number used twice (a disk put back) is not noticed
#   SFS_NC_NO_WAIT        new numbers are given away before a peer was heard
#   SFS_NC_NO_JOIN        a whole sync deletes, but its numbers are not learned
#   SFS_NC_NO_SOON        a lost push is noticed, and nothing is asked
#   SFS_NC_NO_ASK         a started node waits until its syncs, one by one, come to a peer that answers
#   SFS_NC_LIST_AHEAD     a list that leaves names numbers that were not given yet
#   SFS_NC_GONE_RENEWS    what a peer says is gone gets a new number, also when it was given before the start
#   SFS_NC_SIBLING_ALWAYS a version put back by the user is taken for the trace of a stop
#   SFS_NC_NO_PARENT      the folder of a file that comes is not made
#   SFS_NC_LOWEST_FIRST   the next sync is always the one with the lowest node number that is due
#   SFS_NC_BIG_IN_RX      a big file is written where it arrives, in net_task
#   SFS_NC_NO_WINDOW      the answer to a sync does not wait until what it sent is dealt with
# and in [sfs-par] only:
#   SFS_NC_DEAD_WAITS     the answer to a peer that is dead or asked anew goes on to its end
#   SFS_NC_IDLE_WAIT      a sender that waits does not save its table nor deal with what it got
#   SFS_NC_CUT_IS_END     an answer that was given up ends as if it were whole
#   SFS_NC_JUDGE_EARLY    a big file is judged before it is written, not after
#   SFS_NC_LATE_VIEW      one who is taken for DEAD is given up at once
#   SFS_NC_SEEN_ONLY      only one who was seen ALIVE since the answer began is given up
#   SFS_NC_TWICE_IS_NEW   a question that comes twice ends the answer to it
# The w items (how long a started node waits) are a build of their own with 12 nodes, for plain, NO_ASK
# and LOWEST_FIRST.
# SAME_ID and BEFORE_SAVE are built with REUSE too: what they break is noticed and repaired by the
# code that REUSE takes out. BEFORE_SAVE also with IDLE_WAIT: a sender that waits saves the table before the end leaves.
# Output: "[sfs-ver] <build> ...", "[sfs-par] <build> ...", "[sfs-all] <build> ...", then ALL PASS or RED. ~4 min.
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
    local m="$1" f="-g -O1 -fsanitize=address,undefined -fno-sanitize=alignment"
    [ "$m" = plain ] || f="-O2 -D$m"
    case "$m" in SFS_NC_SAME_ID) f="$f -DSFS_NC_REUSE";; SFS_NC_BEFORE_SAVE) f="$f -DSFS_NC_REUSE -DSFS_NC_IDLE_WAIT";; esac
    # shellcheck disable=SC2086
    if ! gcc -std=gnu11 -w -D_APP_LINUX_ -D_TK_HOSTED_LIBC_ $D $INC $f -o "$W/$m" "$R/tests/host/sfs_ver_test.c" 2> "$W/$m.err"; then
        echo "[sfs-ver] $m build FAIL"; grep -m3 error "$W/$m.err"; return
    fi
    timeout 90 "$W/$m" 2>&1
    case "$m" in plain|SFS_NC_NO_ASK|SFS_NC_LOWEST_FIRST) ;; *) return;; esac
    # shellcheck disable=SC2086
    gcc -std=gnu11 -w -D_APP_LINUX_ -D_TK_HOSTED_LIBC_ $D $INC $f -DSFS_SILENT -DNN=12 -DNF=40 -o "$W/$m-w" "$R/tests/host/sfs_ver_test.c" 2>&1 && timeout 90 "$W/$m-w" 2>&1
}
judge() {  # <build> <items that must be red, or nothing>
    local m="$1" want="$2" got ends=1
    case "$m" in plain|SFS_NC_NO_ASK|SFS_NC_LOWEST_FIRST) ends=2;; esac
    [ "$(grep -c '^\[sfs-ver\] \(ALL PASS\|RED\)$' "$W/$m.out")" = $ends ] || { echo "[sfs-ver] $m did not finish"; tail -5 "$W/$m.out"; rc=1; return; }
    [ "$m" = plain ] && cat "$W/$m.out"
    got="$(sed -n 's/^\[sfs-ver\] FAIL \([bdesvwxy][a-z0-9]*\) .*/\1/p' "$W/$m.out" | tr '\n' ' ')"; got="${got% }"
    if [ "$got" = "$want" ]; then echo "[sfs-ver] $m red: ${got:-none} (as it must)"
    else echo "[sfs-ver] $m red: ${got:-none}, must be: ${want:-none}"; rc=1; fi
}
L="plain SFS_NC_PEER_WINS SFS_NC_FORGET_LOSER SFS_NC_NO_KEEP SFS_NC_MARK_RAM SFS_NC_NO_GONE SFS_NC_NO_COVER
   SFS_NC_NO_HIS SFS_NC_NO_DROP SFS_NC_LOST_IS_KNOWN SFS_NC_NO_STAND_IN SFS_NC_LOST_OFFERS SFS_NC_BEFORE_SAVE
   SFS_NC_SAME_ID SFS_NC_NO_RETRY SFS_NC_COUNT_ONLY SFS_NC_ANY_ANSWER SFS_NC_FOUND_REPLACES
   SFS_NC_SIBLING_FOUND SFS_NC_REUSE SFS_NC_NO_WAIT SFS_NC_NO_JOIN SFS_NC_NO_SOON
   SFS_NC_NO_ASK SFS_NC_LIST_AHEAD SFS_NC_GONE_RENEWS SFS_NC_SIBLING_ALWAYS
   SFS_NC_NO_PARENT SFS_NC_LOWEST_FIRST
   SFS_NC_BIG_IN_RX SFS_NC_NO_WINDOW"
n=0
for m in $L; do
    build "$m" > "$W/$m.out" &
    n=$((n + 1)); [ $((n % 3)) = 0 ] && wait
done
wait
judge plain ""
# what each must break
judge SFS_NC_PEER_WINS     "xn yh yk yd yl yn yp yq yr yt d1c d1 d7 dh e1 e3 e3c e3m e3r e9 ea b1 s2"
judge SFS_NC_FORGET_LOSER  "yh yk yd yl yp yr yt d1c d1 d7 dh s2"
judge SFS_NC_NO_KEEP       "v2 v5 v9 xu yl yo yp yr ys yu d7 dh s2 xr"
judge SFS_NC_MARK_RAM      "v1 v3 v5 v13 xa xb xc xj xl xq xt xu xv ya yh yk yd yp ys yu dc df dg dh e2 e5 e7 e8 e9 ea xr"
judge SFS_NC_NO_GONE       "v3 v16 xv yd ys yu d1c d1 dd dh e2 e3m ea xr"
judge SFS_NC_NO_COVER      "xq b5"
judge SFS_NC_NO_HIS        "yo dh e3 e3m e3r"
judge SFS_NC_NO_DROP       "xu"
judge SFS_NC_LOST_IS_KNOWN "v11 xn yl s2"
judge SFS_NC_NO_STAND_IN   "xn"
judge SFS_NC_LOST_OFFERS   "xn yl"
judge SFS_NC_BEFORE_SAVE   "xf xp d2 d7 d8 d9 da db dc dd de df dg e1 e5 e6 e7 e8 e9"
judge SFS_NC_FOUND_REPLACES "yp"
judge SFS_NC_SAME_ID       "xg d2 d7 d8 d9 da db dd de df dg e1 e5 e6 e7 e8 e9"
judge SFS_NC_NO_RETRY      "xm"
judge SFS_NC_COUNT_ONLY    "xs"
judge SFS_NC_ANY_ANSWER    "xt"
judge SFS_NC_SIBLING_FOUND "d1 dh"
judge SFS_NC_REUSE         "d2 d7 d8 d9 da db dd de df dg e1 e5 e6 e7 e8 e9"
judge SFS_NC_NO_WAIT       "d8 db dc e1 ea"
judge SFS_NC_NO_JOIN       "yu"
judge SFS_NC_NO_SOON       "yv"
judge SFS_NC_NO_ASK        "w1 w2 w5 w10 wl"
judge SFS_NC_LIST_AHEAD    "e1 e9"
judge SFS_NC_GONE_RENEWS   "e2"
judge SFS_NC_SIBLING_ALWAYS "e3 e3m e3r ea"
judge SFS_NC_NO_PARENT     "s1 s2"
judge SFS_NC_LOWEST_FIRST  "w5 w10"
judge SFS_NC_BIG_IN_RX     "b1 b2 b5"
judge SFS_NC_NO_WINDOW     "b3 b4"
# [sfs-par]: a coroutine per node, so no ASan
par() {  # <build> <items that must be red, or nothing>
    local m="$1" f="" got
    [ "$m" = plain ] || f="-D$m"
    # shellcheck disable=SC2086
    gcc -std=gnu11 -O2 -w -D_APP_LINUX_ -D_TK_HOSTED_LIBC_ $D $INC $f -o "$W/par-$m" "$R/tests/host/sfs_par_test.c" || { echo "[sfs-par] $m build FAIL"; return 1; }
    timeout 90 "$W/par-$m" > "$W/par-$m.out" 2>&1
    [ "$m" = plain ] && cat "$W/par-$m.out"
    grep -q '^\[sfs-par\] \(ALL PASS\|RED\)$' "$W/par-$m.out" || { echo "[sfs-par] $m did not finish"; tail -3 "$W/par-$m.out"; return 1; }
    got="$(sed -n 's/^\[sfs-par\] FAIL \(c[0-9]*\) .*/\1/p' "$W/par-$m.out" | tr '\n' ' ')"; got="${got% }"
    [ "$got" = "$2" ] && { echo "[sfs-par] $m red: ${got:-none} (as it must)"; return 0; }
    echo "[sfs-par] $m red: ${got:-none}, must be: ${2:-none}"; return 1
}
pids=""; n=0
while IFS='|' read -r m want; do
    par "$m" "$want" > "$W/par.$n" & pids="$pids $!"; n=$((n + 1)); [ $((n % 3)) = 0 ] && for p in $pids; do wait "$p" || rc=1; done && pids=""
done <<'E'
plain|
SFS_NC_DEAD_WAITS|c2 c6 c11
SFS_NC_IDLE_WAIT|c1 c2
SFS_NC_CUT_IS_END|c12
SFS_NC_JUDGE_EARLY|c3
SFS_NC_LATE_VIEW|c5 c9
SFS_NC_SEEN_ONLY|c11
SFS_NC_TWICE_IS_NEW|c10
SFS_NC_BIG_IN_RX|c1 c2 c4 c5 c6 c8 c9 c10 c11 c12
SFS_NC_NO_WINDOW|c1 c2 c4 c5 c6 c7 c8 c9 c10 c11 c12
E
for p in $pids; do wait "$p" || rc=1; done
for ((i = 0; i < n; i++)); do cat "$W/par.$i"; done
# [sfs-all]: small tables, so that a history takes microseconds
every() {  # <build> <0 = none may be wrong, 1 = some must>
    local m="$1" f="" a r=0
    [ "$m" = plain ] || f="-D$m"
    # shellcheck disable=SC2086
    gcc -std=gnu11 -O2 -w -D_APP_LINUX_ -D_TK_HOSTED_LIBC_ $D $INC $f -DSFS_ENT_MAX=6 -DSFS_MAX_FILE_SIZE=600 -DNF=20 -DFSZ=1700 \
        -o "$W/all-$m" "$R/tests/host/sfs_all_test.c" || { echo "[sfs-all] $m build FAIL"; return 1; }
    for a in "all 0 3" "all 1 3" "all 2 3" "all 2 3 same" "rand 1 4 0 0 0" "rand 2 4 1 0 0" "rand 3 4 0 1 1" "rand 4 4 0 0 2" "fault 1 8"; do
        timeout 120 "$W/all-$m" $a > "$W/one-$m" 2>&1; r=$?
        [ "$2" = 0 ] && cat "$W/one-$m"
        grep -q '^\[sfs-all\] .* wrong [0-9]*$' "$W/one-$m" || { echo "[sfs-all] $m ($a) did not finish"; return 1; }
        [ "$r" = "$2" ] || { echo "[sfs-all] $m ($a): $(tail -1 "$W/one-$m"), not as it must be"; return 1; }
        [ "$2" = 1 ] && { echo "[sfs-all] $m red: $(tail -1 "$W/one-$m" | cut -c11-)"; return 0; }
    done
    return 0
}
every plain 0 > "$W/all.0" & p0=$!; every SFS_NC_FORGET_LOSER 1 > "$W/all.1" & p1=$!; every SFS_NC_NO_GONE 1 > "$W/all.2" & p2=$!
wait $p0 || rc=1; wait $p1 || rc=1; wait $p2 || rc=1
cat "$W/all.0" "$W/all.1" "$W/all.2"
if [ "$rc" = 0 ]; then echo "[sfs-ver] every build as expected: ALL PASS"; else echo "[sfs-ver] not as expected: RED"; fi
exit $rc
