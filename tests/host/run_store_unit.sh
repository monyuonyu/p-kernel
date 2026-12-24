#!/bin/bash
# [store-unit] host unit tests of p-fs (pfs_dag, pfs_repl), protect, moe, the
# self lineage, dtr, drpc, dproc, kloader and dmn: store_unit_test.c, one
# section per file, each with ASan and UBSan. exit 0 = all PASS.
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
for t in ${*:-DAG REPL PROTECT MOE LINEAGE DTR DRPC DPROC KLOADER DMN}; do
    # shellcheck disable=SC2086
    if gcc -std=gnu11 -g -O1 -w -fno-pie -no-pie -fsanitize=address,undefined -fno-sanitize=alignment \
           -D_APP_LINUX_ -D_TK_HOSTED_LIBC_ $D -DT_$t $INC -Wl,--unresolved-symbols=ignore-all \
           -o "$W/$t" "$R/tests/host/store_unit_test.c" -lm; then
        timeout 30 "$W/$t" || { echo "[store-unit] $t RED"; rc=1; }
    else echo "[store-unit] $t: build FAIL"; rc=1; fi
done
[ $rc = 0 ] && echo "[store-unit] ALL PASS"
exit $rc
