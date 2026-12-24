#!/bin/bash
# [sfs-rx], [net-unit] and [kload-rx]: sfs.c, netstack.c and kloader_task.c built into small host tests with
# ASan and UBSan (sfs_rx_test.c, netstack_unit_test.c, kload_rx_test.c). exit 0 = all PASS.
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
for t in sfs_rx_test netstack_unit_test kload_rx_test; do
    # shellcheck disable=SC2086
    if gcc -std=gnu11 -g -O1 -w -fsanitize=address,undefined -fno-sanitize=alignment \
           -D_APP_LINUX_ -D_TK_HOSTED_LIBC_ $D $INC -o "$W/$t" "$R/tests/host/$t.c"; then
        timeout 30 "$W/$t" || rc=1
    else echo "$t: build FAIL"; rc=1; fi
done
exit $rc
