#!/bin/bash
# tests/host/run_replica_marks.sh — [replica-marks]: a deleted topic stays deleted, one nobody deleted stays
# (inbox #64; docs/architecture/30-module/replica-marks.md). kdds.c, replica.c and x86's persist.c whole, four
# nodes in one process (replica_marks_test.c). The plain items with ASan and UBSan; every history of up to
# three (from nothing: four) operations and long random ones against a set that does not ask the product.
# The falsifiers must turn exactly these items red:
#   RP_NC_NO_SEEN          a number seen before and gone is taken again
#   RP_NC_NO_JOIN          the deletes of a peer are taken, not what he has seen: only he can tell the next one
#   RP_NC_PART_IS_ALL      a round with a lost part counts as whole
#   RP_NC_CLOSE_IS_DELETE  a topic goes from its node when the last handle is closed
#   RP_NC_LOST_IS_DELETE   a topic that had to go because the table is full still counts as seen
#   RP_NC_FULL_IS_SEEN     a topic there was no room for counts as seen
#   RP_NC_LATE_LIVES       a packet that comes after the delete makes the topic anew
#   RP_NC_DISK_NO_NUM      the disk keeps the topic, not its number
#   RP_NC_NO_TAB           the disk does not keep what was seen
#   RP_NC_HELD_TRUST       a topic whose record cannot be read after a start counts as deleted
#   RP_NC_BRIEF_LOST       a topic of a program that opens, publishes and closes gets no number here
#   RP_NC_READER_OWNS      who only heard of a topic gives it a number of his own when he closes it
#   RP_NC_NAMELESS         a delete by one who knew no number does not take a topic that has one
#   RP_NC_RECORD_TRUST     a record that is still on the disk after a start is not deleted, whatever the list says
#   RP_NC_FORGET8          the disk remembers eight deletes between two saves
# Output: "[replica-marks] <build> red: ...", then ALL PASS or RED. ~60 s.
set -u
export UBSAN_OPTIONS=halt_on_error=1 ASAN_OPTIONS=detect_leaks=0
R="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
K="$R/kernel/mtkernel3"
case "$(uname -m)" in aarch64|arm64) A=aarch64; D="-D_APP_AARCH64_ -D_LINUX_AARCH64_";;
                      *) A=x86_64; D="-D_APP_X86_64_ -D_LINUX_X86_64_";; esac
INC="-I$R/arch/linux/$A/include -I$R/arch/linux/include -I$R/arch/common/include/lp64 -I$R/arch/common/include
     -I$K/kernel/knlinc -I$K/kernel/tkernel -I$K/include -I$K/include/tm -I$K/include/compat -I$K/config
     -I$R/include -I$R/include/lib -I$R/arch/x86/include"
rc=0
build() {  # <out> <flags...>
    local o="$1"; shift
    # shellcheck disable=SC2086
    gcc -std=gnu11 -w -D_APP_LINUX_ -D_TK_HOSTED_LIBC_ $D $INC "$@" -o "$W/$o" "$R/tests/host/replica_marks_test.c" 2> "$W/$o.err" ||
        { echo "[replica-marks] $o build FAIL"; grep -m3 error "$W/$o.err"; return 1; }
}
items() {  # <build> <items that must be red, or nothing>
    local m="$1" f="-O2 -D$1" got
    [ "$m" = plain ] && f="-g -O1 -fsanitize=address,undefined -fno-sanitize=alignment"
    # shellcheck disable=SC2086
    build "$m" $f || return 1
    timeout 100 "$W/$m" items > "$W/$m.out" 2>&1
    grep -q '^\[replica-marks\] \(ALL PASS\|RED\)$' "$W/$m.out" || { echo "[replica-marks] $m did not finish"; tail -5 "$W/$m.out"; return 1; }
    [ "$m" = plain ] && cat "$W/$m.out"
    got="$(sed -n 's/^\[replica-marks\] FAIL \([mp][0-9]*\) .*/\1/p' "$W/$m.out" | tr '\n' ' ')"; got="${got% }"
    [ "$got" = "$2" ] && { echo "[replica-marks] $m red: ${got:-none} (as it must)"; return 0; }
    echo "[replica-marks] $m red: ${got:-none}, must be: ${2:-none}"; return 1
}
hist() {  # <binary> <0 = none may be wrong, 1 = some must> <arguments>
    local b="$1" want="$2" r; shift 2
    timeout 100 "$W/$b" "$@" > "$W/$b-$1$2.h" 2>&1; r=$?
    if ! grep -q '^\[replica-marks\] .* wrong [0-9]*' "$W/$b-$1$2.h" || [ "$r" != "$want" ]; then
        echo "[replica-marks] $b ($*): not as it must be"; tail -7 "$W/$b-$1$2.h"; return 1; fi
    [ "$want" = 1 ] && echo "[replica-marks] $b red:$(tail -1 "$W/$b-$1$2.h" | cut -d] -f2)" || tail -1 "$W/$b-$1$2.h"
}
# small tables, so that a history is short work
S="-O2 -DDREGION_MAX=2 -DKDDS_DKVA_PREOPEN_SCALE=2"
# shellcheck disable=SC2086
{ build small $S || rc=1; } & { build small-nojoin $S -DRP_NC_NO_JOIN || rc=1; } & wait
n=0; pids=""
run() { "$@" > "$W/r.$n" 2>&1 & pids="$pids $!"; n=$((n + 1)); [ $((n % 3)) = 0 ] && { for p in $pids; do wait "$p" || rc=1; done; pids=""; }; }
run items plain ""
run items RP_NC_NO_SEEN "m3 m11 m17 m19 p1 p2 p8"
run items RP_NC_NO_JOIN "m15"
run items RP_NC_PART_IS_ALL "m6"
run items RP_NC_CLOSE_IS_DELETE "m4 m24 m25 m26 m34 m35 p14"
run items RP_NC_LOST_IS_DELETE "m5 m18 m32 p12"
run items RP_NC_FULL_IS_SEEN "m12 m23"
run items RP_NC_LATE_LIVES "m8 m30"
run items RP_NC_DISK_NO_NUM "p1 p10 p11 p12 p15 p16"
run items RP_NC_NO_TAB "p2 p8 p10 p11 p16"
run items RP_NC_HELD_TRUST "p3 p4 p5 p11"
run items RP_NC_BRIEF_LOST "m24 m25 m26 m34 m35 p14"
run items RP_NC_READER_OWNS "m31 m34 m36"
run items RP_NC_NAMELESS "m27 m28 m29 m33 m34"
run items RP_NC_RECORD_TRUST "p10 p11 p16"
run items RP_NC_FORGET8 "p9"
run hist small 0 all 0 4
run hist small 0 short 0 4
run hist small 0 short 2 3
run hist small 0 all 1 3
run hist small 0 all 2 3
run hist small 0 rand 1 6000
run hist small 0 rand 2 6000
run hist small-nojoin 1 rand 1 2000
for p in $pids; do wait "$p" || rc=1; done
for ((i = 0; i < n; i++)); do cat "$W/r.$i"; done
if [ "$rc" = 0 ]; then echo "[replica-marks] every build as expected: ALL PASS"; else echo "[replica-marks] not as expected: RED"; fi
exit $rc
