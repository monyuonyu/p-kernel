#!/bin/bash
# [mind-unit]: r3_incontext.c built into a small host test with ASan and UBSan
# (r3_mind_unit_test.c). exit 0 = all PASS.
set -u
export UBSAN_OPTIONS=halt_on_error=1      # else a report leaves the exit status 0
R="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
K="$R/kernel/mtkernel3"
case "$(uname -m)" in aarch64|arm64) A=aarch64; D="-D_APP_AARCH64_ -D_LINUX_AARCH64_";;
                      *) A=x86_64; D="-D_APP_X86_64_ -D_LINUX_X86_64_";; esac
INC="-I$R/arch/linux/$A/include -I$R/arch/linux/include -I$R/arch/common/include/lp64 -I$R/arch/common/include
     -I$K/kernel/knlinc -I$K/kernel/tkernel -I$K/include -I$K/include/tm -I$K/include/compat -I$K/config -I$R/include -I$R/include/lib"
# The file calls ~100 functions of the node; the test has the ones it reaches,
# the rest stay unresolved (a call to one stops the test at address 0).
# shellcheck disable=SC2086
gcc -std=gnu11 -g -O1 -w -no-pie -fno-pie -fsanitize=address,undefined -fno-sanitize=alignment \
    -D_APP_LINUX_ -D_TK_HOSTED_LIBC_ -DPK_NOSW_HOSTED -DMT_RX_INJECT $D $INC \
    -o "$W/t" "$R/tests/host/r3_mind_unit_test.c" "$R/arch/common/r3_vocab.c" "$R/relay/sha256.c" \
    -Wl,--unresolved-symbols=ignore-all || { echo "r3_mind_unit_test: build FAIL"; exit 1; }
timeout 300 "$W/t"
