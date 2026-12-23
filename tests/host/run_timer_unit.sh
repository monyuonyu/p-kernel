#!/bin/bash
# [timer-unit]: timer.c, task.c and wait.c of the μT-Kernel core built into a
# small host test (timer_unit_test.c). Seconds. exit 0 = ALL PASS.
set -u
R="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
K="$R/kernel/mtkernel3"
case "$(uname -m)" in aarch64|arm64) A=aarch64; D="-D_APP_AARCH64_ -D_LINUX_AARCH64_";;
                      *) A=x86_64; D="-D_APP_X86_64_ -D_LINUX_X86_64_";; esac
INC="-I$K/kernel/sysdepend/linux_$A -I$R/arch/linux/$A/include -I$R/arch/linux/include -I$R/arch/common/include/lp64
     -I$R/arch/common/include -I$K/kernel/knlinc -I$K/kernel/tkernel -I$K/include -I$K/include/tm -I$K/include/compat
     -I$K/config -I$R/include -I$R/include/lib"
# shellcheck disable=SC2086
gcc -std=gnu11 -g -O1 -w -D_APP_LINUX_ -D_TK_HOSTED_LIBC_ $D $INC -o "$W/t" "$R/tests/host/timer_unit_test.c" \
    "$K/kernel/tkernel/"{timer,task,wait}.c "$K/kernel/tstdlib/string.c" \
    || { echo "[timer-unit] FAIL (build)"; exit 1; }
timeout 60 "$W/t"
