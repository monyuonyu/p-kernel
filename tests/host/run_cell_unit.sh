#!/bin/bash
# [cell-unit]: heal, interocept, tensor, kdds, chat + mem_store, ga and ed25519
# built into small host tests with ASan and UBSan (cell_unit_test.c). A few
# seconds, no network. exit 0 = all PASS.
set -u
export UBSAN_OPTIONS=halt_on_error=1      # else a report leaves the exit status 0
R="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
K="$R/kernel/mtkernel3"
case "$(uname -m)" in aarch64|arm64) A=aarch64; D="-D_APP_AARCH64_ -D_LINUX_AARCH64_";;
                      *) A=x86_64; D="-D_APP_X86_64_ -D_LINUX_X86_64_";; esac
INC="-I$R/arch/linux/$A/include -I$R/arch/linux/include -I$R/arch/common/include/lp64 -I$R/arch/common/include
     -I$K/kernel/knlinc -I$K/kernel/tkernel -I$K/include -I$K/include/tm -I$K/include/compat -I$K/config -I$R/include -I$R/include/lib"
rc=0
gcc -c -w -DHOOKS -o "$W/hooks.o" "$R/tests/host/cell_unit_test.c" || exit 1
# without _TK_HOSTED_LIBC_: the shared (bare) code of kdds.c, no wide ids
for t in HEAL INTERO TENSOR KDDS CHAT GA ED; do
    # shellcheck disable=SC2086
    if gcc -std=gnu11 -g -O1 -w -fsanitize=address,undefined -fno-sanitize=alignment \
           -D_APP_LINUX_ $D -DT_$t $INC -o "$W/$t" "$R/tests/host/cell_unit_test.c" "$W/hooks.o"; then
        timeout 60 "$W/$t" || { echo "[cell-unit] $t: FAIL"; rc=1; }
    else echo "[cell-unit] $t: build FAIL"; rc=1; fi
done
[ "$rc" = 0 ] && echo "[cell-unit] all PASS"
exit $rc
