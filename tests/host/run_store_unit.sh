#!/bin/bash
# [store-unit] host unit tests of p-fs (pfs_dag, pfs_repl), protect, moe, the
# self lineage, dtr, drpc, dproc, kloader and dmn: store_unit_test.c, one
# section per file, each with ASan and UBSan. exit 0 = all PASS.
# With DPROC also [dproc-net] (dproc_net_test.c: the same file on 2 to 5 nodes that hear only a
# part of each other) and its falsifiers DPROC_NC_NO_BACK, DPROC_NC_NO_STEP (n1 must turn red)
# and, in the DPROC section, DPROC_NC_YIELD_TO_DEAD (d1 must turn red). With BOOTLIST its
# falsifiers PFSR_NC_LIST_ANY_ANSWER, _NO_TURN, _NO_FALL_BACK and _USES_NUMBER (pfs_repl.c).
set -u
export UBSAN_OPTIONS=halt_on_error=1      # else a report leaves the exit status 0
R="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
K="$R/kernel/mtkernel3"
case "$(uname -m)" in aarch64|arm64) A=aarch64; D="-D_APP_AARCH64_ -D_LINUX_AARCH64_";;
                      *) A=x86_64; D="-D_APP_X86_64_ -D_LINUX_X86_64_";; esac
INC="-I$R/arch/linux/$A/include -I$R/arch/linux/include -I$R/arch/common/include/lp64 -I$R/arch/common/include
     -I$K/kernel/knlinc -I$K/kernel/tkernel -I$K/include -I$K/include/tm -I$K/include/compat -I$K/config -I$R/include -I$R/include/lib -I$R/arch/common/llm"
rc=0
build() {   # <source> <out> <flags...>
    local s=$1 o=$2; shift 2
    # shellcheck disable=SC2086
    gcc -std=gnu11 -g -O1 -w -fno-pie -no-pie -fsanitize=address,undefined -fno-sanitize=alignment \
        -D_APP_LINUX_ -D_TK_HOSTED_LIBC_ $D "$@" $INC -Wl,--unresolved-symbols=ignore-all -o "$W/$o" "$R/tests/host/$s" -lm
}
red() {     # <falsifier> <source> <the item that must fail> <flags...>
    local n=$1 s=$2 want=$3; shift 3
    if build "$s" nc "-D$n" "$@" && ! timeout 60 "$W/nc" > "$W/nc.out" 2>&1 && grep -q "$want" "$W/nc.out"; then
        echo "[store-unit] $n: RED as expected"
    else echo "[store-unit] $n: not red"; rc=1; fi
}
BL="-DPFSR_LIST_SNAP=64"                    # BOOTLIST: the snapshot is read many times over
for t in ${*:-DAG REPL BOOTLIST PROTECT MOE LINEAGE DTR DRPC DPROC KLOADER DMN}; do
    [ "$t" = DURLIST ] && continue               # below
    # shellcheck disable=SC2086
    if gcc -std=gnu11 -g -O1 -w -fno-pie -no-pie -fsanitize=address,undefined -fno-sanitize=alignment \
           -D_APP_LINUX_ -D_TK_HOSTED_LIBC_ $D -DT_$t ${BL:-} $INC -Wl,--unresolved-symbols=ignore-all \
           -o "$W/$t" "$R/tests/host/store_unit_test.c" -lm; then
        timeout 30 "$W/$t" || { echo "[store-unit] $t RED"; rc=1; }
    else echo "[store-unit] $t: build FAIL"; rc=1; fi
done
case " ${*:-BOOTLIST} " in *" BOOTLIST "*)
    red PFSR_NC_LIST_ANY_ANSWER store_unit_test.c "FAIL boot list: an answer without the question's number" -DT_BOOTLIST $BL
    red PFSR_NC_LIST_NO_TURN store_unit_test.c "FAIL boot list: a peer without an end" -DT_BOOTLIST $BL
    red PFSR_NC_LIST_NO_FALL_BACK store_unit_test.c "FAIL boot list: every list empty" -DT_BOOTLIST $BL
    red PFSR_NC_LIST_USES_NUMBER store_unit_test.c "FAIL boot list: a SYNC that says so does not use up its number" -DT_BOOTLIST $BL
esac
# the real pfs_dur_list on a real directory (pfs_durable.c takes no kernel header)
case " ${*:-DURLIST} " in *" DURLIST "*)
    if gcc -std=gnu11 -g -O1 -Wall -fsanitize=address,undefined -o "$W/durlist" "$R/tests/host/pfs_durlist_test.c"; then
        mkdir "$W/pfs"; PKERNEL_PFS_DIR="$W/pfs" timeout 30 "$W/durlist" || { echo "[store-unit] DURLIST RED"; rc=1; }
    else echo "[store-unit] DURLIST: build FAIL"; rc=1; fi ;;
esac
case " ${*:-DPROC} " in *" DPROC "*)
    if build dproc_net_test.c net; then timeout 60 "$W/net" || { echo "[dproc-net] RED"; rc=1; }
    else echo "[dproc-net] build FAIL"; rc=1; fi
    red DPROC_NC_NO_BACK dproc_net_test.c "FAIL n1 2 nodes .*first: 2 runs$"
    red DPROC_NC_NO_STEP dproc_net_test.c "FAIL n1 .*(early)"
    red DPROC_NC_YIELD_TO_DEAD store_unit_test.c "FAIL dproc: d1 " -DT_DPROC
esac
[ $rc = 0 ] && echo "[store-unit] ALL PASS"
exit $rc
